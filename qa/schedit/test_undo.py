#!/usr/bin/env python3
"""Edits through the API in an editor with a window: Ctrl+Z takes back each in one step, Ctrl+Y brings it back.

test_undo.py project.kicad_pro

Brings up a bed (agent-loop/bed.py) of its own and takes it down."""
import os
import re
import subprocess
import sys
import time

from sch_api import *  # noqa: F403
from test_schedit import copy_of, free_corner, partition, place_fields, two_pin

BED = f'{os.path.dirname(TREE)}/agent-loop/bed.py'
NAME = 'schedit-undo'


def bed(*arguments):
    return subprocess.run(['/usr/bin/python3', BED, *arguments], check=True, stdout=subprocess.PIPE, text=True,
                          env={**os.environ, 'KICAD_AGENT_PREFIX': PREFIX}).stdout


def settled(content, want, seconds=10):
    """Waits until the sheet is as wanted, since a key takes its time."""
    end = time.time() + seconds
    while time.time() < end:
        if content() == want:
            return True
        time.sleep(0.2)
    return False


def main():
    out = bed('up', sys.argv[1], '--name', NAME)
    directory = re.search(r'(/\S*kicad-beds\S*/' + NAME + ')', out).group(1)
    failed = 0
    try:
        s = Sch(f'ipc://{directory}/tmp/kicad/api.sock').attach()
        # Before that the drawing takes no keys
        bed('click', NAME, '400', '110', '--window', 'Schematic Editor')
        bed('key', NAME, 'Escape', '--window', 'Schematic Editor')
        sheet = s.sheets()[0].path
        src = two_pin(s, sheet)
        x, y = free_corner(s, sheet)

        def drag():
            for d in ((2.54, 0), (0, 2.54), (-2.54, 0), (0, -2.54), (5.08, 0)):
                r = s.move([src.id.value], *d, sheet=sheet)
                if r.status == se.MS_OK:
                    return
            raise AssertionError(r.message)

        def create():
            n = copy_of(src, x, y)
            place_fields(n, x, y)
            with s.commit():
                s.create(n, wire((x, y + 20.32), (x + 20.32, y + 20.32)), sheet=sheet)
                s.create(wire((x + 10.16, y + 20.32), (x + 10.16, y + 30.48)), sheet=sheet)

        def drag_in_commit():
            with s.commit():
                n, = s.create(copy_of(src, x, y), sheet=sheet)
                s.move([n.id.value], 2.54, 2.54, sheet=sheet)
                s.move([src.id.value], 0, 2.54, sheet=sheet, drag=False)

        def refused_then_moved():
            pins = [b.pins[0] for b in s.bounds(sheet=sheet).values() if b.pins]
            mine = s.bounds(src.id.value, sheet=sheet)[src.id.value].pins[0]
            own = {p.id.value for p in s.bounds(src.id.value, sheet=sheet)[src.id.value].pins}
            net = {n.item.value: n.net for n in s.nets(sheet=sheet)}
            other = next(p for p in pins if net[p.id.value] != net[mine.id.value] and p.id.value not in own)
            r = s.move([src.id.value], at(other.position)[0] - at(mine.position)[0],
                       at(other.position)[1] - at(mine.position)[1], sheet=sheet)
            assert r.status == se.MS_NETS_WOULD_CHANGE, r
            s.move([src.id.value], 0, 2.54, sheet=sheet, drag=False)

        def autoplace():
            moved, = s.by_id(src.id.value, sheet=sheet)
            for f in (moved.reference_field, moved.value_field):
                f.text.position.x_nm += nm(12.7)
            with s.commit():
                s.update(moved, sheet=sheet)
                s.autoplace(src.id.value, sheet=sheet)
                s.create(wire((x, y), (x + 5.08, y)), sheet=sheet)

        def content():
            return s.content(sheet)

        for edit in (drag, create, drag_in_commit, refused_then_moved, autoplace):
            before, nets = content(), partition(s.pins())
            s.send(editor.AddToSelection(header=s.header(sheet), items=[kiid(src.id.value)]))
            edit()
            after = content()
            selected = s.send(editor.GetSelection(header=s.header(sheet)))
            assert [unpack(i).id.value for i in selected.items] == [src.id.value], f'{edit.__name__}: {selected}'[:2000]
            bed('key', NAME, 'ctrl+z', '--window', 'Schematic Editor')
            undone = after != before and settled(content, before)
            same_nets = partition(s.pins()) == nets
            bed('key', NAME, 'ctrl+y', '--window', 'Schematic Editor')
            redone = settled(content, after)
            bed('key', NAME, 'ctrl+z', '--window', 'Schematic Editor')
            again = settled(content, before)
            ok = undone and same_nets and redone and again
            failed += not ok
            print('ok  ' if ok else 'FAIL', edit.__name__, '' if ok else dict(undone=undone, nets=same_nets, redone=redone, again=again),
                  flush=True)
            if not ok:
                for name, text in (('before', before), ('after', after), ('now', content())):
                    with open(f'{os.environ.get("OUT", "/tmp")}/undo-{edit.__name__}-{name}.kicad_sch', 'w') as f:
                        f.write(text)
    finally:
        bed('down', NAME)
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
