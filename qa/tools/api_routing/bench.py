#!/usr/bin/env python3
"""How well RouteConnection lays out a board: strips the tracks from a copy of a routed one, routes it again net by net in a
naive order (nets with the least to connect first, the shortest connection of a net first), and compares.

    PYTHONPATH=<kipy with this tree's protocol> bench.py --kicad dist/route [--layers F,B,In2] BOARD.kicad_pro...

For instance with
    --any-end --planes-first --rip-up --shorten 1 demos/pic_programmer/pic_programmer.kicad_pro
all 86 connections are there without a DRC error: 1422 mm and 7 vias, where the original has 1746 mm and 6; 0.3 s per connection,
0.7 s for the slowest, on a busy machine.

Prints a summary per board as it is done, and the failures with -v. Works on copies in a temporary directory; needs no display."""
import argparse
import collections
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

from kipy import KiCad
from kipy.errors import ApiError
from kipy.proto.board import board_routing_pb2 as pb
from kipy.proto.board.board_types_pb2 import BoardLayer
from kipy.proto.common.types.base_types_pb2 import DocumentType

import routing

MM = 1_000_000
NARROWER = (300_000, 200_000)  # where the net class's width doesn't fit, as people do near pads


def drc(cli, env, path):
    """Errors and warnings by type; connections missing"""
    out = path + '.drc.json'
    subprocess.run([cli, 'pcb', 'drc', '--format', 'json', '--severity-all', '-o', out, path], env=env, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    report = json.load(open(out))
    return collections.Counter(v['type'] for v in report['violations']), len(report['unconnected_items']), report


def processor_time(pid):
    """Seconds: what a busy machine does not blur"""
    fields = open(f'/proc/{pid}/stat').read().rsplit(')', 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf('SC_CLK_TCK')


def copper(board):
    """Length, count of vias, both by net, and the items"""
    tracks, vias = board.get_tracks(), board.get_vias()
    nets = collections.defaultdict(lambda: [0, 0])
    for t in tracks:
        nets[t.net.name][0] += t.length() / MM
    for v in vias:
        nets[v.net.name][1] += 1
    return sum(n[0] for n in nets.values()), len(vias), nets, [*tracks, *vias]


def fingerprint(items):
    """The same for the same copper: to see whether two runs did the same"""
    return hashlib.sha1('\n'.join(sorted(
        f'{i.net.name} {i.start} {i.end} {i.layer} {i.width}' if hasattr(i, 'start') else f'{i.net.name} {i.position}'
        for i in items)).encode()).hexdigest()[:8]


def run(project, args):
    name = os.path.basename(project)[:-len('.kicad_pro')]
    root = tempfile.mkdtemp(prefix='rb', dir=args.tmp)
    source = os.path.dirname(os.path.abspath(project))
    directory = f'{root}/{os.path.basename(source)}'
    shutil.copytree(source, directory)
    if os.path.isdir(f'{source}/../lib'):
        shutil.copytree(f'{source}/../lib', f'{root}/lib')
    env = dict(os.environ, KICAD_CONFIG_HOME=f'{root}/config', XDG_DATA_HOME=f'{root}/data', XDG_CACHE_HOME=f'{root}/cache')
    cli, pcb, socket = f'{args.kicad}/bin/kicad-cli', f'{directory}/{name}.kicad_pcb', f'{root}/s'
    subprocess.run([cli, 'pcb', 'upgrade', pcb], env=env, check=True, stdout=subprocess.DEVNULL)  # an older one is read-only
    log = open(f'{root}/server.log', 'w')
    server = subprocess.Popen([cli, 'api-server', '--socket', socket], env=env, stdout=log,
                              stderr=log)
    r = dict(board=name, failures=[], seconds=[], wrong=[], requests=[], processor=0, shorten=[], shortened=[], rip_up=False, ripped=0,
             timed_out=0)
    try:
        while not os.path.exists(socket) and server.poll() is None:
            time.sleep(0.1)
        kicad = KiCad(socket_path=f'ipc://{socket}', client_name='bench', timeout_ms=600000)
        kicad.open_document(pcb, DocumentType.DOCTYPE_PCB)
        board = kicad.get_board()
        board.refill_zones(poll_interval_seconds=0.05)
        r['human_length'], r['human_vias'], r['human_nets'], laid = copper(board)
        board.save()
        r['human_drc'], r['human_open'], _ = drc(cli, env, pcb)
        board.remove_items(laid)
        board.refill_zones(poll_interval_seconds=0.05)

        edges = routing.get_ratsnest(board)
        r['connections'] = len(edges)
        layers = [BoardLayer.Value(f'BL_{x}_Cu') for x in args.layers.split(',')]
        nets = collections.defaultdict(float)
        for e in edges:
            nets[e.net.name] += e.length.value_nm
        failed, seen = {}, set()

        def attempt(edge):
            widths, last = [None], None
            while widths:
                width = widths.pop(0)
                before = len(routing.get_ratsnest(board))
                t, used = time.time(), processor_time(server.pid)
                end = None if args.any_end else (edge.end.item, routing.Vector2(edge.end.position))
                try:
                    answer = routing.route(board, edge.start.item, end, layers=layers, width=width, mode=getattr(pb, args.mode),
                                           rip_up=r['rip_up'], max_seconds=args.max_seconds)
                except ApiError as e:  # from one zone to another, for one
                    return pb.RouteConnectionResponse(status=pb.RTS_NO_PATH, message=str(e))
                r['timed_out'] += 'time limit' in answer.message
                r['ripped'] += len(answer.ripped_up)
                r['seconds'].append(time.time() - t)
                r['requests'].append((r['seconds'][-1], edge.net.name, edge.length.value_nm / MM, pb.RouteStatus.Name(answer.status)))
                r['processor'] += processor_time(server.pid) - used
                r['statuses'][pb.RouteStatus.Name(answer.status)] += 1
                if args.v and len(r['seconds']) % 50 == 0:
                    print(f"{name}: {len(r['seconds'])} requests, {sum(r['seconds']):.0f} s, {before - 1} still open", file=sys.stderr, flush=True)
                if args.check and answer.status == pb.RTS_OK:
                    told = len(routing.get_ratsnest(board))
                    board.refill_zones(poll_interval_seconds=0.05)
                    if (after := len(routing.get_ratsnest(board))) > told:
                        r['wrong'].append((told, after, edge, answer))
                if answer.status == pb.RTS_OK and (after := len(routing.get_ratsnest(board))) >= before:
                    # The first via into a plane changes nothing, but then the same connection may not come again
                    key = (edge.start.item.value, after)
                    if after > before or key in seen:
                        r['wrong'].append((before, after, edge, answer))
                        return answer
                    seen.add(key)
                if answer.status in (pb.RTS_OK, pb.RTS_ALREADY_CONNECTED):
                    r['narrow'] += width is not None
                    return None
                last = answer
                if width is None:
                    widths = [w for w in NARROWER if narrowest <= w < class_width[edge.net.name]]
            return last

        class_width = {}
        narrowest = board.get_design_rules().rules.constraints.min_track_width
        r['statuses'], r['narrow'] = collections.Counter(), 0
        every = board.get_nets()
        for net, cls in board.get_netclass_for_nets(every).items():
            class_width[net] = cls.proto.board.track_width.value_nm

        started = time.time()
        def lay(names):
            for net in names:
                tried = set()
                while todo := [e for e in routing.get_ratsnest(board, [net])
                               if (e.start.item.value, e.end.item.value) not in tried]:
                    edge = todo[0]
                    key = (edge.start.item.value, edge.end.item.value)
                    if answer := attempt(edge):
                        tried.add(key)
                        failed[key] = (edge, answer)

        planes = {z.net.name for z in board.get_zones() if z.net} if args.planes_first else ()
        lay(sorted(nets, key=lambda n: (n not in planes, nets[n])))
        r['open_first'] = len(routing.get_ratsnest(board))
        if args.rip_up:
            again, r['rip_up'] = {e.net.name for e, _ in failed.values()}, True
            failed.clear()
            lay(sorted(again))
        # Tracks cut the planes up; what that took off is laid too
        for _ in range(3):
            board.refill_zones(poll_interval_seconds=0.05)
            if len(routing.get_ratsnest(board)) == len(failed):
                break
            failed.clear()
            lay(sorted({e.net.name for e in routing.get_ratsnest(board)}))
        for _ in range(args.shorten):
            before = copper(board)[:2]
            for net in sorted(nets):  # each by itself, so that KiCad stays responsive
                t = time.time()
                routing.shorten(board, [net], layers=layers, mode=getattr(pb, args.mode), max_seconds=args.max_seconds)
                r['shorten'].append(time.time() - t)
            r['shortened'].append((*before, *copper(board)[:2]))
        r['total'] = time.time() - started

        board.refill_zones(poll_interval_seconds=0.05)
        r['open'] = len(routing.get_ratsnest(board))
        r['length'], r['vias'], r['nets'], laid = copper(board)
        r['fingerprint'] = fingerprint(laid)
        board.save()
        r['drc'], r['drc_open'], r['report'] = drc(cli, env, pcb)
        r['failures'] = [(e.net.name, e.length.value_nm / MM, pb.RouteStatus.Name(a.status), a.message, a.remaining.value_nm / MM,
                          (a.reached.x_nm / MM, a.reached.y_nm / MM), len(a.obstacles)) for e, a in failed.values()]
        r['pcb'] = pcb
    finally:
        r['died'] = server.poll()
        server.terminate()
        server.wait()
    if not args.keep:
        shutil.rmtree(root)
    show(r, args)


def show(r, args):
    s, n = sorted(r['seconds']), r['connections']
    new, gone = r['drc'] - r['human_drc'], r['human_drc'] - r['drc']
    out = [f"{r['board']}: {n - r['open']} of {n} connections, {n - r['open_first']} before {r['ripped']} were ripped up; "
           f"answers {dict(r['statuses'])}, {r['narrow']} narrowed",
           f"  length {r['length']:.0f} mm (original {r['human_length']:.0f}), vias {r['vias']} ({r['human_vias']}), {r['fingerprint']}",
           f"  time {r['total']:.0f} s, {sum(s):.0f} s of it routing ({r['processor']:.0f} s on the processor), per request median {s[len(s) // 2]:.2f}, 90 % {s[len(s) * 9 // 10]:.2f}, max {s[-1]:.2f}; {r['timed_out']} ran into a time limit",
           f"  DRC: more than the original {dict(new)}, less {dict(gone)}; unconnected {r['drc_open']} ({r['human_open']})"]
    for l0, v0, l1, v1 in r['shortened']:
        out.append(f"  shortened from {l0:.0f} mm, {v0} vias to {l1:.0f} mm, {v1} vias; "
                   f"{sum(r['shorten']):.1f} s, {max(r['shorten']):.1f} for the longest net")
    if r['died'] is not None:
        out.append(f"  THE SERVER DIED with {r['died']}")
    for before, after, edge, answer in r['wrong']:
        out.append(f"  WRONG: ok, but {before} open connections became {after}: {edge} {answer}")
    if args.keep:
        out.append('  ' + r['pcb'])
    if args.v:
        by_status = collections.defaultdict(list)
        for seconds, _, _, status in r['requests']:
            by_status[status].append(seconds)
        out.append('  seconds by answer: ' + ', '.join(f'{k} {len(v)} x {sum(v) / len(v):.2f}' for k, v in by_status.items()))
        out += ['  slow: %.1f s %s %.1f mm %s' % x for x in sorted(r['requests'], reverse=True)[:12]]
        longer = sorted(((n[0] - r['human_nets'][name][0], name, *n, *r['human_nets'][name]) for name, n in r['nets'].items()), reverse=True)
        out += ['  longer: %+.1f mm %s %.1f mm %d vias (original %.1f, %d)' % x for x in longer[:12]]
        for f in sorted(r['failures']):
            out.append('  failed: %s %.1f mm: %s %s left %.1f mm at (%.2f, %.2f), %d obstacles' % (*f[:5], *f[5], f[6]))
        for v in r['report']['violations']:
            if v['type'] in new:
                out.append(f"  {v['type']} {v['severity']} | " + ' / '.join(
                    f"{i['description']} @{i['pos']['x']:.2f},{i['pos']['y']:.2f}" for i in v['items']))
    print('\n'.join(out), flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('projects', nargs='+')
    p.add_argument('--kicad', required=True, help='install directory')
    p.add_argument('--layers', default='F,B')
    p.add_argument('--mode', default='RM_SHOVE')
    p.add_argument('--max-seconds', type=float, help='for one connection, instead of 20')
    p.add_argument('--rip-up', action='store_true', help='then try what failed again, with rip_up')
    p.add_argument('--shorten', type=int, default=0, metavar='N', help='then ShortenTracks, net by net, N times')
    p.add_argument('--planes-first', action='store_true', help='lay the nets with zones first')
    p.add_argument('--any-end', action='store_true', help='let the router pick where on the net to arrive, planes included')
    p.add_argument('--tmp', help='where the copies go; a short path, as the socket is there')
    p.add_argument('--check', action='store_true', help='fill the zones after each route, and see if a net came apart; slow')
    p.add_argument('--keep', action='store_true', help='leave the routed copies')
    p.add_argument('-v', action='store_true')
    args = p.parse_args()
    args.kicad = os.path.abspath(args.kicad)
    with ThreadPoolExecutor(3) as pool:
        list(pool.map(lambda x: run(x, args), args.projects))


if __name__ == '__main__':
    main()
