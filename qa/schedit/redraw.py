#!/usr/bin/env python3
"""Takes the wires off a sheet and lets ConnectPins draw them again, to see whether they look like a person's.

redraw.py project.kicad_pro outdir [number of the sheet, 0 is the root]   -> outdir/<project>-<number>.png: before above after"""
import collections
import os
import subprocess
import sys

from sch_api import *  # noqa: F403


def spot(v):
    return v.x_nm, v.y_nm


def groups(s, sheet):
    """What the wires of the sheet connect: [({pin or label id: its place}, {ids of wires and junctions})].

    Without the wires at bus entries, as those can't be asked for."""
    wires = [w for w in s.items(sheet, enums.KOT_SCH_LINE) if w.type == st.SLT_WIRE]
    junctions = s.items(sheet, enums.KOT_SCH_JUNCTION)
    entries = {p for e in s.items(sheet, enums.KOT_SCH_BUS_WIRE_ENTRY)
               for p in (spot(e.position), (e.position.x_nm + e.size.x_nm, e.position.y_nm + e.size.y_nm))}
    ends = {p.id.value: spot(p.position) for b in s.bounds(sheet=sheet).values() for p in b.pins}
    for kind in (enums.KOT_SCH_LABEL, enums.KOT_SCH_GLOBAL_LABEL, enums.KOT_SCH_HIER_LABEL):
        ends.update((i.id.value, spot(i.position)) for i in s.items(sheet, kind))

    parent = {w.id.value: w.id.value for w in wires}

    def root(i):
        while parent[i] != i:
            i = parent[i]
        return i

    def on(w, p):
        (ax, ay), (bx, by) = spot(w.start), spot(w.end)
        return (min(ax, bx) <= p[0] <= max(ax, bx) and min(ay, by) <= p[1] <= max(ay, by)
                and (bx - ax) * (p[1] - ay) == (by - ay) * (p[0] - ax))

    def join(ids):
        for a, b in zip(ids, ids[1:]):
            parent[root(a)] = root(b)

    at_end = collections.defaultdict(list)
    for w in wires:
        for p in {spot(w.start), spot(w.end)}:
            at_end[p].append(w.id.value)
    for ids in at_end.values():
        join(ids)
    for p in [spot(j.position) for j in junctions] + list(ends.values()):
        join([w.id.value for w in wires if on(w, p)])

    found = collections.defaultdict(lambda: ({}, set()))
    for w in wires:
        found[root(w.id.value)][1].add(w.id.value)
    for ident, p in ends.items():
        for w in wires:
            if on(w, p):
                found[root(w.id.value)][0][ident] = p
                break
    for j in junctions:
        for w in wires:
            if on(w, spot(j.position)):
                found[root(w.id.value)][1].add(j.id.value)
                break
    kept = {root(w.id.value) for w in wires if entries & {spot(w.start), spot(w.end)}}
    return [g for r, g in found.items() if r not in kept and len(set(g[0].values())) > 1]


def pairs_of(group):
    """The shortest set of pairs that connects them all."""
    places = {}
    for ident, p in sorted(group.items()):
        places.setdefault(p, ident)
    points = sorted(places)
    done, pairs = {points[0]}, []
    while len(done) < len(points):
        _, a, b = min((abs(a[0] - b[0]) + abs(a[1] - b[1]), a, b) for a in done for b in points if b not in done)
        done.add(b)
        pairs.append((places[a], places[b]))
    return pairs


def redraw(s, sheet):
    """Returns the pairs asked for, and the PairResults."""
    found = groups(s, sheet)
    if not found:
        return [], []
    # The labels first: each sits on the wire of a pin, and the other wires find that one there
    labels = {i.id.value for k in (enums.KOT_SCH_LABEL, enums.KOT_SCH_GLOBAL_LABEL) for i in s.items(sheet, k)}
    first, then = [], []
    for ends, _ in found:
        for p in pairs_of(ends):
            (first if labels & set(p) else then).append(p)
    with s.commit('redraw'):
        s.delete(*[i for _, drawn in found for i in drawn], sheet=sheet)
        return first + then, [r for pairs in (first, then) if pairs for r in s.connect(*pairs, sheet=sheet).pairs]


def extent(s, sheet, margin=5):
    boxes = [b.full for b in s.bounds(sheet=sheet).values()]
    x, y = (min(getattr(b.position, c) for b in boxes) / 1e6 - margin for c in ('x_nm', 'y_nm'))
    x2, y2 = (max(getattr(b.position, c) + getattr(b.size, c) for b in boxes) / 1e6 + margin for c in ('x_nm', 'y_nm'))
    return x, y, x2 - x, y2 - y


def main():
    path, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    with server(path) as s:
        number = int(sys.argv[3]) if len(sys.argv) > 3 else 0
        sheet = s.sheets()[number].path
        name = f'{out}/{os.path.basename(path).removesuffix(".kicad_pro")}-{number}'
        box = extent(s, sheet)
        s.picture(f'{name}.before.png', sheet, box)
        want = partition(s.pins())
        start = time.time()
        pairs, results = redraw(s, sheet)
        took = time.time() - start
        s.picture(f'{name}.after.png', sheet, box)
        count = collections.Counter(se.ConnectStatus.Name(r.status) for r in results)
        print(f'{len(pairs)} pairs in {took:.1f}s: {dict(count)}; the nets are',
              'the same' if partition(s.pins()) == want else 'others')
        for r in results:
            if r.message:
                print(' ', se.ConnectStatus.Name(r.status), r.message)
    subprocess.run(['convert', f'{name}.before.png', f'{name}.after.png', '-bordercolor', 'red', '-border', '2', '-append',
                    f'{name}.png'], check=True)
    print(f'{name}.png')


if __name__ == '__main__':
    main()
