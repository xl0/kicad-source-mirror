#!/usr/bin/env python3
"""Routing while two clients and a person work on one board in an open editor: nobody's items may be lost or damaged, undo
brings back what was, and KiCad lives on.

    KICAD_AGENT_PREFIX=<install> PYTHONPATH=<kipy with this tree's protocol>:<agent-loop, for bed.py> commit_check.py OUT_DIR
"""
import pathlib
import sys
import time

from bed import Bed, stop
from kipy import KiCad
from kipy.board_types import Net, Track
from kipy.errors import ApiError
from kipy.geometry import Vector2
from kipy.proto.board import board_routing_pb2 as pb

import routing

out = pathlib.Path(sys.argv[1]).resolve()
MM = Vector2.from_xy_mm


def pad(name, net, x, y):
    return f'''(footprint "{name}" (layer "F.Cu") (at {x} {y}) (attr smd) (property "Reference" "{name}" (at 0 -2) (layer "F.Fab"))
  (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net "{net}")))'''


# 40 x 30 mm, the middle of it at (20, 15).  Net W crosses the way of net A from edge to edge; T lies in the very middle.
scene = out / 'scene'
scene.mkdir(parents=True, exist_ok=True)
(scene / 'scene.kicad_pro').write_text('{}')
(scene / 'scene.kicad_pcb').write_text(f'''(kicad_pcb (version 20260206) (generator "pcbnew") (generator_version "10.0")
(general (thickness 1.6)) (paper "A4")
(layers (0 "F.Cu" signal) (2 "B.Cu" signal) (5 "F.SilkS" user) (1 "F.Mask" user) (25 "Edge.Cuts" user) (35 "F.Fab" user))
{pad("A1", "A", 5, 10)} {pad("A2", "A", 35, 10)} {pad("W1", "W", 25, 1)} {pad("W2", "W", 25, 29)}
{pad("T1", "T", 5, 15)} {pad("T2", "T", 35, 15)}
(gr_rect (start 0 0) (end 40 30) (stroke (width 0.05) (type solid)) (fill no) (layer "Edge.Cuts")))''')

bed = Bed.up(scene / 'scene.kicad_pro', 'route')
try:
    a, b = (KiCad(socket_path=f'ipc://{bed.dir}/tmp/kicad/api.sock', client_name=name, timeout_ms=60000).get_board()
            for name in ('client-a', 'client-b'))
    pads = {f.reference_field.text.value: f.definition.pads[0] for f in a.get_footprints()}

    wrong = []

    def tracks():
        time.sleep(0.5)
        found = a.get_tracks()
        by_id = {t.id.value: (t.net.name, t.start.x, t.start.y, t.end.x, t.end.y, t.width) for t in found}
        if len(by_id) < len(found):
            wrong.append(f'{len(found) - len(by_id)} tracks are on the board twice')
            print(wrong[-1])
        return by_id

    def undo():
        bed.key('ctrl+z', 'PCB Editor')

    def attempt(name, what):
        """The answer of a request that may be refused as a whole"""
        try:
            answer = what()
        except ApiError as e:
            print(f'{name}: {e}')
            return None
        if answer is not None:
            print(f'{name}: {pb.RouteStatus.Name(answer.status)} {answer.message}')
        return answer

    def route_a(**options):
        return routing.route(a, pads['A1'], pads['A2'], layers=[routing.F], vias=False, **options)

    def lay(net, start, end):
        track = Track()
        track.net, track.layer, track.width = Net(name=net), routing.F, 250000
        track.start, track.end = MM(*start), MM(*end)
        return track

    # 1. What another client has not pushed yet is in the way, but not to be ripped up
    before = tracks()
    commit = b.begin_commit()
    b.create_items(lay('W', (25, 1), (25, 29)))
    answer = attempt('rip up what another client added', lambda: route_a(rip_up=True))
    assert not answer.ripped_up, 'ripped up what is not on the board'
    b.drop_commit(commit)
    undo()
    undo()
    assert tracks() == before, 'something was left'

    # 2. A track that a client has moved in its open commit goes: by the person's hand, or another client's
    for who in ('the person', 'another client'):
        t = a.create_items(lay('T', (5, 15), (35, 15)))[0]
        before = tracks()
        commit = a.begin_commit()
        first = attempt('the first route of a commit', route_a)
        assert first.status == pb.RTS_OK
        moved = attempt('a drag in it', lambda: routing.drag(a, [t], MM(0, 0.5)))
        assert moved.status == pb.RTS_OK

        if who == 'the person':
            bed.key('Escape', 'PCB Editor')
            bed.key('Home')
            time.sleep(0.5)
            bed.click(997, 552, 'PCB Editor')   # the middle of the board in a new window of 1920 x 1080
            time.sleep(0.5)
            bed.shot(out / 'selected.png', 'PCB Editor')
            bed.key('Delete', 'PCB Editor')
        else:
            attempt('deleting it', lambda: b.remove_items([i for i in b.get_tracks() if i.net.name == 'T']))

        deleted = tracks()
        assert not deleted, f'{who} did not delete it'
        attempt('the next route', lambda: routing.route(a, pads['W1'], pads['W2']))
        attempt('the end of the commit', lambda: a.push_commit(commit, 'several'))
        ended = tracks()
        print('the board has', sorted(v[0] for v in ended.values()))

        # Back through the steps: the commit, if it was pushed, the deletion, the track laid at first
        wanted = [deleted, before, {}] if ended != deleted else [before, {}]
        for step, state in enumerate(wanted, 1):
            undo()
            now = tracks()
            if now != state:
                wrong.append(f'{who} deleted it, undo {step} of {len(wanted)}: {sorted(v[0] for v in now.values())} '
                             f'instead of {sorted(v[0] for v in state.values())}')
                print(wrong[-1])
        a.remove_items(a.get_tracks())
        print()

    print('alive:', KiCad(socket_path=f'ipc://{bed.dir}/tmp/kicad/api.sock').get_version())
    sys.exit(len(wrong))
finally:
    if '--keep' not in sys.argv:
        stop(bed.dir)
