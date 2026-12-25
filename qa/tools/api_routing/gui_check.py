#!/usr/bin/env python3
"""RouteConnection and DragItems in an open editor: one undo step each, and the editor's own router works on afterwards.
For KiCad's demo pic_programmer, as the clicks are where its parts are in a new window of 1920 x 1080.

    KICAD_AGENT_PREFIX=<install> PYTHONPATH=<kipy with this tree's protocol>:<agent-loop, for bed.py> \\
        gui_check.py demos/pic_programmer/pic_programmer.kicad_pro OUT_DIR
"""
import difflib
import os
import sys
import time

from bed import Bed, stop
from kipy import KiCad
from kipy.errors import ApiError
from kipy.geometry import Vector2
from kipy.proto.board import board_routing_pb2 as pb

import routing

project, out = sys.argv[1:]
os.makedirs(out, exist_ok=True)
bed = Bed.up(project, 'route')
try:
    kicad = KiCad(socket_path=f'ipc://{bed.dir}/tmp/kicad/api.sock', client_name='gui-check', timeout_ms=60000)
    board = kicad.get_board()

    def patient(what):
        for _ in range(50):
            try:
                return what()
            except ApiError as e:
                if 'busy' not in str(e).lower():
                    raise
                time.sleep(0.1)
        raise SystemExit('busy for 5 s')

    def state():
        """Everything that could have changed, by id; sorted, as undo changes the order inside a footprint"""
        time.sleep(0.5)
        return patient(lambda: {i.id.value: '\n'.join(sorted(str(i.proto).splitlines()))
                                for i in [*board.get_tracks(), *board.get_vias(), *board.get_footprints()]})

    def same(name, now, wanted):
        for k in now.keys() | wanted.keys():
            if now.get(k) != wanted.get(k):
                print(*difflib.unified_diff(wanted.get(k, '').splitlines(), now.get(k, '').splitlines(), 'wanted', 'got', n=6), sep='\n')
        assert now == wanted, name

    def undo_redo(name, before, after):
        bed.key('ctrl+z', 'PCB Editor')
        same(f'{name}: one undo does not bring back what was', state(), before)
        bed.key('ctrl+y', 'PCB Editor')
        same(f'{name}: redo differs', state(), after)
        print(name, 'is one undo step')

    tracks, vias = board.get_tracks(), board.get_vias()
    # The net with the most tracks: enough to route in a crowd
    names = [t.net.name for t in tracks if t.net.name != 'GND']
    net = max(set(names), key=names.count)
    board.remove_items([i for i in [*tracks, *vias] if i.net.name == net])
    time.sleep(1)
    edges = patient(lambda: routing.get_ratsnest(board, [net]))
    assert edges, 'nothing to route'
    print(f'{net}: {len(edges)} connections')

    before = state()
    for edge in edges:
        answer = routing.route(board, edge.start.item, edge.end.item)
        if answer.status == pb.RTS_OK:
            break
        assert state() == before, 'a failure changed something'
    assert answer.status == pb.RTS_OK, 'none could be routed'
    after = state()
    assert before != after
    undo_redo('a route', before, after)
    bed.shot(f'{out}/route.png', 'PCB Editor')

    # A footprint whose tracks can follow
    for footprint in board.get_footprints():
        if footprint.locked:
            continue
        before = state()
        answer = routing.drag(board, [footprint], Vector2.from_xy_mm(0.1, 0.05))
        moved = [i for i in routing.items_of([*answer.created_items, *answer.updated_items]) if hasattr(i, 'width')]
        print('drag', footprint.reference_field.text.value, pb.RouteStatus.Name(answer.status), answer.message, len(moved))
        if answer.status == pb.RTS_OK and moved:
            break
        assert answer.status == pb.RTS_OK or state() == before, 'a refused drag changed something'
    else:
        raise SystemExit('no footprint with tracks could be dragged')
    after = state()
    undo_redo(f'a drag of {footprint.reference_field.text.value}, {len(moved)} tracks after it', before, after)
    bed.shot(f'{out}/drag.png', 'PCB Editor')

    # A whole commit of several routes is one step too
    edges = patient(lambda: routing.get_ratsnest(board, [net]))
    before = state()
    commit = board.begin_commit()
    laid = sum(routing.route(board, e.start.item, e.end.item).status == pb.RTS_OK for e in edges)
    board.push_commit(commit, 'several')
    after = state()
    if laid:
        undo_redo(f'a commit of {laid} routes', before, after)

    # The editor's router, whose global we borrowed, by hand: from R21 to D12
    board.remove_items([t for t in [*board.get_tracks(), *board.get_vias()] if t.net.name == 'Net-(D12-A)'])
    time.sleep(1)
    before = state()
    open_edge = patient(lambda: routing.get_ratsnest(board))[0]
    bed.key('Escape', 'PCB Editor')
    for step in ((1031, 647), 'Escape', 'x', (1031, 647), (1031, 625), (996, 607)):
        bed.click(*step) if isinstance(step, tuple) else bed.key(step)
        time.sleep(0.5)
        if step == (1031, 625):  # a track is on the pointer
            try:
                raise SystemExit(f'routed under the person: {routing.route(board, open_edge.start.item)}')
            except ApiError as e:
                print('while the person routes:', e)
    bed.shot(f'{out}/editor.png', 'PCB Editor')
    bed.key('Escape')
    bed.key('Escape')
    laid = len(state()) - len(before)
    print("the editor's own router laid", laid, 'items')
    assert laid > 0
    edges = patient(lambda: routing.get_ratsnest(board))
    assert routing.route(board, edges[0].start.item).status != pb.RTS_UNKNOWN
    print('alive:', kicad.get_version())
finally:
    if '--keep' not in sys.argv:
        stop(bed.dir)
