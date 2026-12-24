#!/usr/bin/env python3
"""How well RouteDiffPair lays differential pairs: takes the tracks and vias of each pair off a copy of a routed board, one pair at a
time, has it laid again in the room that leaves, and compares with what was there.

    PYTHONPATH=<kipy with this tree's protocol> pairs.py --kicad dist/route [--only USB,ETH] demos/stickhub/StickHub.kicad_pro...

A line per pair, the original first: length of the longer track, share of it that has the other beside it, skew by KiCad's own
measure, vias, seconds of the slowest connection. Then the DRC's errors that are new. Pairs whose original isn't complete are left out,
as are nets with more pads than --pads. Works on copies in a temporary directory; needs no display."""
import argparse
import collections
import math
import os
import shutil
import statistics
import subprocess
import tempfile
import time

from kipy import KiCad
from kipy.board_types import ArcTrack
from kipy.errors import ApiError
from kipy.proto.board import board_routing_pb2 as pb
from kipy.proto.common.types.base_types_pb2 import DocumentType

import routing
from bench import MM, drc

SUFFIXES = (('+', '-'), ('_P', '_N'), ('.P', '.N'))


def points(track):
    """The middle of every 0.05 mm of it"""
    if isinstance(track, ArcTrack):
        center, radius = track.center(), track.radius()
        start = math.atan2(track.start.y - center.y, track.start.x - center.x)
        middle = math.atan2(track.mid.y - center.y, track.mid.x - center.x)
        half = math.remainder(middle - start, math.tau)
        length = abs(2 * half * radius)
        n = max(1, round(length / 50000))
        return length, [(center.x + radius * math.cos(start + 2 * half * (i + .5) / n),
                         center.y + radius * math.sin(start + 2 * half * (i + .5) / n)) for i in range(n)]
    length = track.length()
    n = max(1, round(length / 50000))
    return length, [(track.start.x + (track.end.x - track.start.x) * (i + .5) / n,
                     track.start.y + (track.end.y - track.start.y) * (i + .5) / n) for i in range(n)]


def coupled(tracks, others):
    """Length, and the share of it with a track of the other net beside it, no further off than 1.5 widths and the usual gap"""
    cells, total, beside, distances = collections.defaultdict(list), 0, 0, []
    for other in others:
        for x, y in points(other)[1]:
            cells[other.layer, int(x // MM), int(y // MM)].append((x, y))
    for track in tracks:
        length, along = points(track)
        total += length
        for x, y in along:
            near = [math.dist((x, y), p) for i in (-1, 0, 1) for j in (-1, 0, 1)
                    for p in cells[track.layer, int(x // MM) + i, int(y // MM) + j]]
            distances.append((length / len(along), min(near, default=MM), track.width))
    usual = statistics.median(d - w for _, d, w in distances) if distances else 0
    beside = sum(part for part, d, w in distances if d - w < usual + 0.5 * w)
    return total / MM, beside / total if total else 0


def state(board, names):
    tracks = {n: [t for t in board.get_tracks() if t.net.name == n] for n in names}
    lengths = routing.lengths(board, names)
    length, share = min((coupled(tracks[a], tracks[b]) for a, b in (names, names[::-1])), key=lambda s: s[1])
    vias = [v for v in board.get_vias() if v.net.name in names]
    return (f'{length:6.1f} mm, coupled {share:4.0%}, skew {(lengths[names[0]].total.value_nm - lengths[names[1]].total.value_nm) / MM:6.3f}'
            f', vias {len(vias)}'), all(l.connected for l in lengths.values()), [*tracks[names[0]], *tracks[names[1]], *vias], share


def lay(board, names, layers):
    """From pad to pad, the shortest connection first: what went wrong, the longest time"""
    pads = [p for p in board.get_pads() if p.net.name == names[0]]
    group = {p.id.value: i for i, p in enumerate(pads)}
    slowest, problems = 0, []
    for a, b in sorted(((a, b) for i, a in enumerate(pads) for b in pads[:i]), key=lambda e: (e[0].position - e[1].position).length()):
        if group[a.id.value] == group[b.id.value]:
            continue
        began = time.time()
        try:
            answer = routing.route_pair(board, a, b, layers=layers)
            problem = '' if answer.status in (pb.RTS_OK, pb.RTS_ALREADY_CONNECTED) else (
                f'{pb.RouteStatus.Name(answer.status)} {answer.message} (at {answer.reached.x_nm / MM:.2f} {answer.reached.y_nm / MM:.2f}, '
                f'{answer.remaining.value_nm / MM:.1f} mm left)')
        except ApiError as e:
            problem = str(e)
        slowest = max(slowest, time.time() - began)
        if problem:
            problems.append(problem)
        else:
            old, new = group[a.id.value], group[b.id.value]
            group = {k: new if g == old else g for k, g in group.items()}
    return '; '.join(problems), slowest


def run(project, args):
    name = os.path.basename(project)[:-len('.kicad_pro')]
    root = tempfile.mkdtemp(prefix='rb', dir=args.tmp)
    directory = f'{root}/{os.path.basename(os.path.dirname(os.path.abspath(project)))}'
    shutil.copytree(os.path.dirname(os.path.abspath(project)), directory)
    env = dict(os.environ, KICAD_CONFIG_HOME=f'{root}/config', XDG_DATA_HOME=f'{root}/data', XDG_CACHE_HOME=f'{root}/cache')
    cli, pcb, socket = f'{args.kicad}/bin/kicad-cli', f'{directory}/{name}.kicad_pcb', f'{root}/s'
    subprocess.run([cli, 'pcb', 'upgrade', pcb], env=env, check=True, stdout=subprocess.DEVNULL)
    server = subprocess.Popen([cli, 'api-server', '--socket', socket], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        while not os.path.exists(socket) and server.poll() is None:
            time.sleep(0.1)
        kicad = KiCad(socket_path=f'ipc://{socket}', client_name='pairs', timeout_ms=170000)
        kicad.open_document(pcb, DocumentType.DOCTYPE_PCB)
        board = kicad.get_board()
        board.refill_zones(poll_interval_seconds=0.05)

        def errors():
            path = f'{directory}/check.kicad_pcb'
            shutil.copy(f'{directory}/{name}.kicad_pro', f'{directory}/check.kicad_pro')
            if os.path.exists(f'{directory}/{name}.kicad_dru'):
                shutil.copy(f'{directory}/{name}.kicad_dru', f'{directory}/check.kicad_dru')
            with open(path, 'w') as f:
                f.write(board.get_as_string())
            return drc(cli, env, path)

        pads = collections.Counter(p.net.name for p in board.get_pads())
        pairs = sorted({(n, n[:-len(p)] + m) for n in pads for p, m in SUFFIXES if n.endswith(p) and n[:-len(p)] + m in pads})
        before, open_before, _ = errors()
        laid = []
        print(f'{name}: {len(pairs)} pairs')
        for names in pairs:
            if args.only and not any(o in names[0] for o in args.only.split(',')) or max(pads[n] for n in names) > args.pads:
                continue
            was, complete, items, share = state(board, names)
            if not complete or not items or share < 0.3:
                continue
            layers = {routing.F, routing.B, *(i.layer for i in items if hasattr(i, 'layer'))}
            commit = board.begin_commit()
            board.remove_items(items)
            board.push_commit(commit)
            problem, slowest = lay(board, names, layers)
            now, complete, items, share = state(board, names)
            laid.append((complete, slowest))
            print(f'  {names[0]:28} was {was}\n  {"":28} now {now}, {slowest:.2f} s  {"" if complete else problem}')
        board.refill_zones(poll_interval_seconds=0.05)
        after, open_after, _ = errors()
        print(f'  {sum(c for c, _ in laid)} of {len(laid)} pairs laid, {max((s for _, s in laid), default=0):.2f} s at most; connections '
              f'missing {open_before} -> {open_after}; new in the DRC: {dict(after - before) or "nothing"}; gone: {dict(before - after) or "nothing"}')
        if args.keep:
            shutil.copy(f'{directory}/check.kicad_pcb', f'{args.keep}/{name}.pairs.kicad_pcb')
    finally:
        server.kill()
        server.wait()
        shutil.rmtree(root)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--kicad', required=True, help='install directory')
    parser.add_argument('--only', help='pairs with one of these in their name')
    parser.add_argument('--pads', type=int, default=4)
    parser.add_argument('--keep', help='a directory to put the resulting boards in')
    parser.add_argument('--tmp', help='for the working copies; a short path, as it is part of a socket name')
    parser.add_argument('projects', nargs='+')
    options = parser.parse_args()
    for path in options.projects:
        run(path, options)
