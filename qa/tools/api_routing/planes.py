#!/usr/bin/env python3
"""Whether a route that KiCad calls fine leaves the filled zones in one piece: takes random tracks of a copy of a board away, has
RouteConnection lay them anew (every other one by way of some place nearby), fills the zones again and compares what is
unconnected, net by net.

    PYTHONPATH=<kipy with this tree's protocol> planes.py --kicad dist/route [--every 5] demos/openair-max/One-Air-Max.kicad_pro...

First, a route is asked for on every net that is connected: "NEEDLESS" says where the router didn't know. A line "MISSED" is a
route (with --drags a part that was moved, with --shorten some nets) that was let pass though a net came apart. "LATE" is a
request that took more than half as long again as --max-seconds. With --follow, a request that ran out of time is repeated with
as many seconds as the message asks for: "CIRCLES" is one that has no answer after two repeats. Works on copies in a temporary directory; needs no display."""
import argparse
import collections
import json
import os
import random
import re
import shutil
import subprocess
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

from kipy import KiCad
from kipy.errors import ApiError
from kipy.geometry import Vector2
from kipy.proto.board import board_routing_pb2 as pb
from kipy.proto.common.types.base_types_pb2 import DocumentType

import routing

MM = 1_000_000


def missing(board):
    return collections.Counter(e.net.name for e in routing.get_ratsnest(board))


def connected(board, name):
    """What hangs together for KiCad's connectivity does for the router, too: nothing to lay on a net without open ends."""
    still_open, pads, laid, asked = missing(board), collections.defaultdict(list), [], 0
    for pad in board.get_pads():
        if pad.net.name and not still_open[pad.net.name]:
            pads[pad.net.name].append(pad)
    for net, ends in sorted(pads.items()):
        try:
            answer = len(ends) > 1 and routing.route(board, ends[0], ends[-1])
        except ApiError as e:  # a pad without copper, for one
            print(f'{name}: {net}: {e}')
            continue
        if answer and answer.status != pb.RTS_ALREADY_CONNECTED:
            laid.append(net)
            board.remove_items(routing.items_of(answer.created_items))
        asked += bool(answer)
    if laid:
        print(f'NEEDLESS on {name}: {len(laid)} of {asked} nets are connected, but the router thinks not: {laid[:9]}', flush=True)
    return asked


def widen(project, pcb):
    """Twice the clearance for every third net: with one for all, nobody sees that a net was taken for another."""
    names = sorted(n for n in set(re.findall(r'\(net "([^"]+)"\)', open(pcb).read())) if not re.search(r'[][*?(){}|\\^$]', n))
    settings = json.load(open(project))
    nets = settings['net_settings']
    for c in nets['classes']:
        c['priority'] = min(c.get('priority', 0) + 1, 2 ** 31 - 1)
    default = next(c for c in nets['classes'] if c['name'] == 'Default')
    nets['classes'].append(default | {'name': 'wide', 'clearance': 2 * default['clearance'], 'priority': 0})
    nets['netclass_patterns'] = (nets.get('netclass_patterns') or []) + [{'pattern': n, 'netclass': 'wide'} for n in names[::3]]
    json.dump(settings, open(project, 'w'))


def ask(request, name, what, args, answers):
    """The answer to request(seconds), and how long it took."""
    seconds, repeats = args.max_seconds, 0
    while True:
        t, error = time.time(), None
        try:
            answer = request(seconds)
            message = answer.message
        except ApiError as e:
            error, message = e, str(e)
        took, asked = time.time() - t, re.search(r'max_seconds of (\d+)', message)
        if took > 1.5 * (seconds or 5):
            print(f'LATE on {name}: {what} took {took:.1f} s', flush=True)
        if not (args.follow and asked):
            answers[f'answered after {repeats} repeats'] += args.follow
            if error:
                raise error
            return answer, took
        repeats += 1
        print(f'{name}: {what} got {seconds or 5:g} s, took {took:.1f} s and asks for {asked[1]} s', flush=True)
        if repeats > 2:
            print(f'CIRCLES on {name}: {what}', flush=True)
        seconds = float(asked[1])


def shortenings(board, name, args, chance):
    """Lay the connections of some nets anew, fill, and see if a net came apart."""
    before, answers = missing(board), collections.Counter()
    names = sorted({t.net.name for t in board.get_tracks()} - {''})
    for _ in range(args.shorten if names else 0):
        nets = chance.sample(names, min(chance.choice((1, 4, 16)), len(names)))
        try:
            answer, _ = ask(lambda s: routing.shorten(board, nets, max_seconds=s), name, f'shortening {len(nets)} nets', args, answers)
        except ApiError as e:
            answers[str(e)] += 1
            continue
        answers['shortened' if answer.items else 'not shortened'] += 1
        board.refill_zones(poll_interval_seconds=0.05)
        now = missing(board)
        if worse := now - before:
            answers['MISSED'] += 1
            print(f'MISSED on {name}: {dict(worse)} came apart when {nets} were shortened: {answer.message}', flush=True)
        before = now
    return answers


def drags(board, name, args, chance):
    """Move parts a bit, fill, and see if a net came apart."""
    before, answers = missing(board), collections.Counter()
    parts = sorted(board.get_footprints(), key=lambda f: str(f.id))
    for _ in range(args.drags if parts else 0):
        part = chance.choice(parts)
        by = Vector2.from_xy(*(chance.randint(-4, 4) * MM // 4 for _ in 'xy'))
        try:
            answer, _ = ask(lambda s: routing.drag(board, [part], by, max_seconds=s), name, 'a drag', args, answers)
        except ApiError as e:
            answers[str(e)] += 1
            continue
        answers['drag ' + pb.RouteStatus.Name(answer.status)] += 1
        if answer.status == pb.RTS_OK:
            board.refill_zones(poll_interval_seconds=0.05)
            now = missing(board)
            if worse := now - before:
                answers['MISSED'] += 1
                print(f'MISSED on {name}: {dict(worse)} came apart when {part.reference_field.text.value} moved by {by}: '
                      f'{answer.message}', flush=True)
            before = now
    return answers


def run(project, args):
    name = os.path.basename(project)[:-len('.kicad_pro')]
    root = tempfile.mkdtemp(prefix='rb', dir=args.tmp)
    directory = f'{root}/{os.path.basename(os.path.dirname(os.path.abspath(project)))}'
    shutil.copytree(os.path.dirname(os.path.abspath(project)), directory)
    env = dict(os.environ, KICAD_CONFIG_HOME=f'{root}/config', XDG_DATA_HOME=f'{root}/data', XDG_CACHE_HOME=f'{root}/cache')
    cli, pcb, socket = f'{args.kicad}/bin/kicad-cli', f'{directory}/{name}.kicad_pcb', f'{root}/s'
    subprocess.run([cli, 'pcb', 'upgrade', pcb], env=env, check=True, stdout=subprocess.DEVNULL)
    if args.two_clearances:
        widen(f'{directory}/{name}.kicad_pro', pcb)
    server = subprocess.Popen([cli, 'api-server', '--socket', socket], env=env, stdout=subprocess.DEVNULL,
                              stderr=open(args.log, 'w') if args.log else subprocess.DEVNULL)
    chance, answers, seconds, judging, misses, since = random.Random(args.seed), collections.Counter(), [], [], 0, []
    try:
        while not os.path.exists(socket) and server.poll() is None:
            time.sleep(0.1)
        kicad = KiCad(socket_path=f'ipc://{socket}', client_name='planes', timeout_ms=3_600_000)
        kicad.open_document(pcb, DocumentType.DOCTYPE_PCB)
        board = kicad.get_board()
        board.refill_zones(poll_interval_seconds=0.05)
        asked = connected(board, name)
        before, started, tried = missing(board), time.time(), 0
        layers = {routing.F, routing.B, *(t.layer for t in board.get_tracks())}

        while board.get_tracks() and tried < args.routes and time.time() - started < args.seconds:
            track = chance.choice(sorted(board.get_tracks(), key=lambda t: (t.net.name, str(t.start), str(t.end), t.layer)))
            board.remove_items([track])
            edges = routing.get_ratsnest(board, [track.net.name])
            if len(edges) <= before[track.net.name]:
                board.create_items([track])
                continue
            edge = min(edges, key=lambda e: (Vector2(e.start.position) - track.start).length())
            by = [Vector2.from_xy(*(c + chance.randint(-4 * MM, 4 * MM) for c in (track.start.x, track.start.y)))]
            by, tried = by if chance.random() < 0.5 else (), tried + 1
            try:
                answer, took = ask(lambda s: routing.route(board, edge.start.item, edge.end.item, layers=layers, waypoints=by,
                                                           rip_up=args.rip_up, max_seconds=s), name, 'a route', args, answers)
            except ApiError as e:  # between two zones, for one
                answers[str(e)] += 1
                board.create_items([track])
                continue
            seconds.append(took)
            zones = 'filled zones' in answer.message
            judging.append(answer.judging_seconds)
            answers['ripped up'] += bool(answer.ripped_up)
            answers[pb.RouteStatus.Name(answer.status) + (' for the zones' if zones and answer.status != pb.RTS_OK else '')] += 1
            if answer.status != pb.RTS_OK:
                board.create_items([track])
                continue
            before[track.net.name] = len(edges) - 1  # the track may have joined more than two ends
            since.append((track.net.name, str(track.start), answer.message))
            if len(since) == args.every:
                board.refill_zones(poll_interval_seconds=0.05)
                now = missing(board)
                if worse := now - before:
                    misses += 1
                    print(f'MISSED on {name}: {dict(worse)} came apart after {since}', flush=True)
                before = now
                since.clear()
        board.refill_zones(poll_interval_seconds=0.05)
        answers += drags(board, name, args, chance)
        board.refill_zones(poll_interval_seconds=0.05)
        answers += shortenings(board, name, args, chance)
    finally:
        died = server.poll()
        server.terminate()
        server.wait()
        shutil.rmtree(root)
    s = sorted(seconds) or [0]
    print(f'{name}: {asked} connected nets asked for; {dict(answers)}, {misses} missed, judged in {sum(judging) / max(1, len(judging)):.2f} s on average; per route median {s[len(s) // 2]:.2f} s, 90 % {s[len(s) * 9 // 10]:.2f}, '
          f'max {s[-1]:.2f}' + (f'; THE SERVER DIED with {died}' if died is not None else ''), flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('projects', nargs='+')
    p.add_argument('--kicad', required=True, help='install directory')
    p.add_argument('--routes', type=int, default=100, help='per board')
    p.add_argument('--drags', type=int, default=0, help='move so many parts, too')
    p.add_argument('--shorten', type=int, default=0, help='call ShortenTracks for so many nets, too')
    p.add_argument('--rip-up', action='store_true', help='let the routes take up others')
    p.add_argument('--two-clearances', action='store_true', help='twice the clearance for every third net')
    p.add_argument('--max-seconds', type=float, help='for each request, instead of 5')
    p.add_argument('--follow', action='store_true', help='ask again with as much time as a message asks for')
    p.add_argument('--seconds', type=float, default=120, help='per board, at most')
    p.add_argument('--every', type=int, default=1, metavar='N', help='fill the zones after every Nth route only')
    p.add_argument('--seed', type=int, default=1)
    p.add_argument('--log', help="for the server's messages")
    p.add_argument('--jobs', type=int, default=2, help='KiCads at once')
    p.add_argument('--tmp', help='where the copies go; a short path, as the socket is there')
    args = p.parse_args()
    args.kicad = os.path.abspath(args.kicad)
    with ThreadPoolExecutor(args.jobs) as pool:
        list(pool.map(lambda x: run(x, args), args.projects))


if __name__ == '__main__':
    main()
