#!/usr/bin/env python3
"""Whether RouteConnection, ShortenTracks and DragItems ever say that all is fine and leave a net apart: on small random boards
made for it, with a ground plane that a strip of another net and the clearances may cut, where the demos have too much room.
The nets are not numbered in the order of their names, and one keeps a larger clearance than the others.

    PYTHONPATH=<kipy with this tree's protocol> random_boards.py --kicad dist/route [--first 1] [--boards 100] [--dense]

After each request that was let pass, the zones are filled and the open connections compared, net by net. A line "MISSED" gives
the seed of the board and the request; the same seed gives the same board and requests again. Needs no display."""
import argparse
import collections
import json
import math
import os
import random
import shutil
import subprocess
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

from google.protobuf.text_format import MessageToString
from kipy import KiCad
from kipy.errors import ApiError
from kipy.geometry import Vector2
from kipy.proto.board import board_routing_pb2 as pb
from kipy.proto.common.types.base_types_pb2 import DocumentType

import routing

NETS = ['GND', 'VCC', 'HV', 'S', 'DATA', 'CLK', 'Q', 'J', 'M', 'B', 'X', 'E', 'K', 'A']
PLAIN = 6  # so many of them on a board that is not dense


def zone(net, layer, box, priority, connect, chance):
    x0, y0, x1, y1 = box
    return (f'(zone (net {NETS.index(net) + 1}) (net_name "{net}") (layer "{layer}") (hatch edge 0.5) (priority {priority}) '
            f'(connect_pads {connect} (clearance 0.2)) (min_thickness {chance.choice((0.2, 0.3))}) '
            f'(fill yes (thermal_gap 0.3) (thermal_bridge_width 0.3)) '
            f'(polygon (pts (xy {x0} {y0}) (xy {x1} {y0}) (xy {x1} {y1}) (xy {x0} {y1}))))')


def make(path, chance, dense):
    """Write a board and its project; returns the layer of the ground plane."""
    width, height = 30, chance.choice((10, 14, 20))
    plane = chance.choice(('F.Cu', 'B.Cu'))
    places, out = [], []
    for net in ['GND'] * 4 + ['VCC'] * 2 + [n for n in NETS[2:None if dense else PLAIN] for _ in 'ab']:
        for _ in range(100):
            x, y = round(chance.uniform(1, width - 1), 2), round(chance.uniform(0.95, height - 0.95), 2)
            if all(math.dist((x, y), p[1:]) > (1.8 if dense else 2.4) for p in places):
                places.append((net, x, y))
                break
    for i, (net, x, y) in enumerate(places):
        kind = chance.choice(('thru_hole circle', 'smd rect'))
        layers = '"*.Cu" "*.Mask"' if kind[0] == 't' else f'"{plane}"'
        drill = '(drill 0.6) ' if kind[0] == 't' else ''
        out.append(f'(footprint "x:P" (layer "F.Cu") (at {x} {y}) (property "Reference" "P{i}" (at 0 0) (layer "F.Fab")) '
                   f'(pad "1" {kind} (at 0 0) (size 1.2 1.2) {drill}(layers {layers}) (net {NETS.index(net) + 1} "{net}")))')
        # Ground tracks may be what holds the plane together
        if net == 'GND' and chance.random() < 0.7:
            for _ in range(2):
                dx, dy = chance.choice(((1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (-1, 1), (1, -1), (-1, -1)))
                far = chance.randint(2, 8)
                x1, y1 = round(x + dx * far, 2), round(y + dy * far, 2)
                steps = [(x + dx * k / 4, y + dy * k / 4) for k in range(far * 4 + 1)]
                if not (0.9 < x1 < width - 0.9 and 0.9 < y1 < height - 0.9) or any(
                        math.dist(s, p[1:]) < 2 for s in steps for p in places if p[0] != 'GND'):
                    break
                out.append(f'(segment (start {x} {y}) (end {x1} {y1}) (width 0.8) (layer "{plane}") (net 1))')
                x, y = x1, y1
    out.append(zone('GND', plane, (0.4, 0.4, width - 0.4, height - 0.4), 0, chance.choice(('no', '', 'yes')), chance))
    if chance.random() < 0.7:
        left = chance.randint(1, 12)
        out.append(zone('VCC', plane, (left, 0.4, left + chance.randint(6, 16), height - 0.4), 1, '', chance))
    nets = ''.join(f'(net {i + 1} "{n}")' for i, n in enumerate(NETS))
    with open(path + '.kicad_pcb', 'w') as f:
        f.write('(kicad_pcb (version 20240108) (generator "random_boards") (general (thickness 1.6)) (paper "A4") '
                '(layers (0 "F.Cu" signal) (31 "B.Cu" signal) (38 "B.Mask" user) (39 "F.Mask" user) (44 "Edge.Cuts" user) '
                f'(49 "F.Fab" user)) (setup (pad_to_mask_clearance 0)) (net 0 "") {nets} (gr_rect (start 0 0) (end {width} {height}) '
                '(stroke (width 0.05) (type default)) (fill none) (layer "Edge.Cuts"))\n' + '\n'.join(out) + ')')
    default = dict(name='Default', clearance=0.2, track_width=0.2, via_diameter=0.6, via_drill=0.3, priority=2 ** 31 - 1)
    wide = default | dict(name='wide', clearance=chance.choice((0.5, 1.0)), priority=0)
    with open(path + '.kicad_pro', 'w') as f:
        json.dump({'meta': {'filename': os.path.basename(path) + '.kicad_pro', 'version': 3}, 'net_settings': {
            'classes': [default, wide], 'meta': {'version': 4}, 'netclass_patterns': [{'pattern': 'HV', 'netclass': 'wide'}]}}, f)
    return routing.F if plane == 'F.Cu' else routing.B


def run(seed, args):
    chance, root = random.Random(seed), tempfile.mkdtemp(prefix='rb', dir=args.tmp)
    env = dict(os.environ, KICAD_CONFIG_HOME=f'{root}/config', XDG_DATA_HOME=f'{root}/data', XDG_CACHE_HOME=f'{root}/cache')
    cli, path, socket, answers = f'{args.kicad}/bin/kicad-cli', f'{root}/board', f'{root}/s', collections.Counter()
    plane = make(path, chance, args.dense)
    subprocess.run([cli, 'pcb', 'upgrade', path + '.kicad_pcb'], env=env, check=True, stdout=subprocess.DEVNULL)
    server = subprocess.Popen([cli, 'api-server', '--socket', socket], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        while not os.path.exists(socket) and server.poll() is None:
            time.sleep(0.05)
        kicad = KiCad(socket_path=f'ipc://{socket}', client_name='random', timeout_ms=60000)
        kicad.open_document(path + '.kicad_pcb', DocumentType.DOCTYPE_PCB)
        board = kicad.get_board()

        def still_open():
            board.refill_zones(poll_interval_seconds=0.02)
            return collections.Counter(e.net.name for e in routing.get_ratsnest(board))

        before = still_open()

        def attempt(what, request):
            nonlocal before
            try:
                answer = request()
            except ApiError as e:
                answers[f'{what}: {e}'] += 1
                return
            answers['with something ripped up'] += bool(getattr(answer, 'ripped_up', ()))
            passed = answer.status == pb.RTS_OK if hasattr(answer, 'status') else bool(answer.items)
            answers[f'{what} {"passed" if passed else "refused"}'] += 1
            now = still_open()
            if worse := now - before:
                answers['MISSED'] += 1
                print(f'MISSED seed {seed}: {dict(worse)} came apart by {what}, request {sum(answers.values())}: '
                      f'{MessageToString(answer, as_one_line=True)[:300]}', flush=True)
            before = now

        for _ in range(30 if args.dense else 12):
            edges = [e for e in routing.get_ratsnest(board) if e.start.item.value and e.net.name != 'GND' or chance.random() < 0.2]
            if not edges:
                break
            edge = chance.choice(edges)
            layers = chance.choice(((routing.F,), (routing.B,), (routing.F, routing.B)))
            if args.dense and chance.random() < 0.8:  # where all pads are, and all have to get past each other
                layers = (plane,)
            rip_up, vias = chance.random() < (0.9 if args.dense else 0.5), chance.random() < 0.5
            attempt('rip_up' if rip_up else 'route', lambda: routing.route(
                board, edge.start.item, edge.end.item, layers=layers, rip_up=rip_up, vias=vias))
        for layers in ((routing.F,), (routing.B,), ()):
            attempt('shorten', lambda: routing.shorten(board, layers=layers))
        parts = sorted(board.get_footprints(), key=lambda f: f.reference_field.text.value)
        for _ in range(6):
            part, by = chance.choice(parts), Vector2.from_xy(*(chance.randint(-6, 6) * 500_000 for _ in 'xy'))
            attempt('drag', lambda: routing.drag(board, [part], by))
    except Exception as e:
        answers['BROKE OFF'] += 1
        print(f'BROKE OFF seed {seed}: {e!r}', flush=True)
    finally:
        if server.poll() is not None:
            print(f'THE SERVER DIED seed {seed}: {server.returncode}', flush=True)
        server.terminate()
        server.wait()
        shutil.rmtree(root)
    return answers


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--kicad', required=True, help='install directory')
    p.add_argument('--first', type=int, default=1, help='seed of the first board')
    p.add_argument('--boards', type=int, default=100)
    p.add_argument('--dense', action='store_true', help='three times the signals, so that rip_up has something to do')
    p.add_argument('--jobs', type=int, default=2, help='KiCads at once')
    p.add_argument('--tmp', help='where the boards go; a short path, as the socket is there')
    args = p.parse_args()
    args.kicad = os.path.abspath(args.kicad)
    with ThreadPoolExecutor(args.jobs) as pool:
        total = collections.Counter()
        for done, answers in enumerate(pool.map(lambda seed: run(seed, args), range(args.first, args.first + args.boards)), 1):
            total += answers
            if done % 25 == 0 and done < args.boards:
                print(f'so far {done} boards: {dict(sorted(total.items()))}', flush=True)
    print(f'{args.boards} boards: {dict(sorted(total.items()))}')


if __name__ == '__main__':
    main()
