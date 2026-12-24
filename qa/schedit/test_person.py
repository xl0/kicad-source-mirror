#!/usr/bin/env python3
"""A person at the keyboard of an editor with a window, and a client of the API beside them.

[K=part of a name] [SEED=1] [STEPS=25] [NAME=name of the bed] test_person.py project.kicad_pro

Brings up a bed (agent-loop/bed.py) of its own and takes it down."""
import json
import random
import re
import signal
import subprocess
import sys
import time
import traceback

import test_undo
from sch_api import *  # noqa: F403
from test_schedit import FREE_ENDS, check_free_end, connections, copy_of, draggable, free_corner, place_fields, refuse, two_pin
from test_undo import BED, bed

test_undo.NAME = NAME = os.environ.get('NAME', 'schedit-person')
os.environ.update(HEAP_CHECKS)

PLAY = f'''
import json, sys, time
sys.path.insert(0, {os.path.dirname(BED)!r})
from Xlib import X
from Xlib.ext import xtest
from bed import Bed
b = Bed({NAME!r})
with b.control():
    b.focus('Schematic Editor')
    xtest.fake_input(b.x, X.MotionNotify, x=960, y=540)     # else it leaves the drawing step by step
    b.x.sync()
    time.sleep(0.1)
    for step in json.loads(sys.argv[1]):
        if isinstance(step, str):
            b.key(step)
            time.sleep(1 if step in 'mg' else 0.3)     # they begin where the pointer is when KiCad gets to them
        else:
            for _ in range(step[2]):
                xtest.fake_input(b.x, X.MotionNotify, detail=1, x=step[0], y=step[1])
                b.x.sync()
                time.sleep(0.08)
    time.sleep(0.3)
    b.focus('Schematic Editor')
'''


def play(*steps):
    """Keys as bed.py names them, and (dx, dy, n): n motions of the pointer, in pixels. It begins in the middle."""
    r = subprocess.run(['/usr/bin/python3', '-c', PLAY, json.dumps(steps)], capture_output=True, text=True)
    assert r.returncode == 0, f'the editor is gone after {steps}: {r.stderr[-300:]}'


def select(s, sheet, *ids):
    s.send(editor.ClearSelection(header=s.header(sheet)))
    s.send(editor.AddToSelection(header=s.header(sheet), items=[kiid(i) for i in ids]))


def position(s, sheet, ident):
    return at(s.by_id(ident, sheet=sheet)[0].position)


def part_with_bent_wire(s, sheet, x, y):
    """A wire from a pin, and one that goes on at a right angle, each a step for Ctrl+Z.

    Returns the ids of the part and of the far wire, and the motion that makes a drag stretch that one."""
    n = copy_of(two_pin(s), x, y)
    n.transform.orientation = st.SSO_90
    place_fields(n, x, y)
    r, = s.create(n, sheet=sheet)
    pin = s.bounds(r.id.value, sheet=sheet)[r.id.value].pins[0]
    (px, py), out = at(pin.position), (pin.direction_x, pin.direction_y)
    along = abs(out[1]), abs(out[0])
    corner = px + 10.16 * out[0], py + 10.16 * out[1]
    s.create(wire((px, py), corner), sheet=sheet)
    far = wire(corner, (corner[0] + 20.32 * along[0], corner[1] + 20.32 * along[1]))
    s.create(far, sheet=sheet)
    return r.id.value, far.id.value, (6 * along[0], 6 * along[1], 6)


def test_cancelled_drag(s, sheet):
    """The wire that a cancelled drag had stretched is gone for good before the next move."""
    x, y = free_corner(s, sheet)
    part, far, along = part_with_bent_wire(s, sheet, x, y)
    start = at(s.by_id(far, sheet=sheet)[0].start)

    select(s, sheet, part)
    play('g', along, 'Escape')
    assert at(s.by_id(far, sheet=sheet)[0].start) == start, 'the drag was not taken back'

    play('ctrl+z')
    assert far not in [w.id.value for w in s.items(sheet, enums.KOT_SCH_LINE)], 'the wire is still there'

    # Another change, so that there is no redo: that frees the wire
    s.move([part], 0, -2.54, sheet=sheet)

    was = position(s, sheet, part)
    select(s, sheet, part)
    play('m', along, 'Return')
    assert position(s, sheet, part) != was, 'the part did not move'


def shown(s):
    """The path of the sheet in the window."""
    return tuple(p.value for p in s.send(editor.GetOpenDocuments(type=base.DOCTYPE_SCHEMATIC)).documents[0].sheet_path.path)


def selected(s, sheet):
    return {unpack(i).id.value for i in s.send(editor.GetSelection(header=s.header(sheet))).items}


def settles(what, want, seconds=5):
    """Whether what() comes to be as wanted, since a key takes its time."""
    end = time.time() + seconds
    while time.time() < end:
        if what() == want:
            return True
        time.sleep(0.2)
    return False


@contextlib.contextmanager
def dropped(s):
    """A commit that is given up at the end of the block."""
    begun = s.send(editor.BeginCommit(header=s.header())).id
    try:
        yield
    finally:
        s.send(editor.EndCommit(header=s.header(), id=begun, action=editor.CMA_DROP))


def test_other_sheet(s, sheet):
    """What is drawn on a sheet that isn't shown stays out of the window."""
    others = [i.path for i in s.sheets()[1:]]
    if not others:
        return 'has one sheet only'
    play('Escape', 'Escape')
    here = {i.id.value for i in s.items(sheet)}
    parts = [x for x in s.symbols(others[-1]) if not x.reference_field.text.text.startswith('#')]
    for part in parts[:6]:
        with dropped(s):
            s.move([part.id.value], 0, 5.08, sheet=others[-1])
        with s.commit():
            s.move([part.id.value], 0, 2.54, sheet=others[-1])
    play('Home')
    bed('drag', NAME, '400', '110', '1840', '950', '--window', 'Schematic Editor')
    settles(lambda: bool(selected(s, sheet)), True)
    found = selected(s, sheet)
    play('Escape', 'Escape')
    # In a box around part of a symbol its fields are selected alone
    assert len(found) > len(here) / 2, f'the box has got {len(found)} of {len(here)} items only'
    here |= {p.id.value for b in s.bounds(sheet=sheet).values() for p in b.pins}     # those of sheets are selected too
    assert found <= here, f'{len(found - here)} items of another sheet can be selected'


def test_free_end_elsewhere(s, sheet):
    """A drag on a sheet that isn't shown leaves free ends of wires as one on the shown sheet does."""
    for there in (s.sheets()[-1].path, sheet):
        x, y = free_corner(s, there)
        for kind in FREE_ENDS:
            check_free_end(s, there, kind, 'alone', (2.54, 5.08), x, y + 101.6)


def test_undo_in_commit(s, sheet):
    """Undo waits while a client works at a commit, but not for one that has gone quiet, whose commit is dropped then."""
    x, y = free_corner(s, sheet)
    part, _, _ = part_with_bent_wire(s, sheet, x, y)
    other = wire((x, y + 60.96), (x + 10.16, y + 60.96))
    first = s.content(sheet)
    s.create(other, sheet=sheet)
    made = s.content(sheet)
    s.move([other.id.value], 0, 2.54, sheet=sheet)
    before = s.content(sheet)

    with s.commit():
        s.delete(other.id.value, sheet=sheet)
        s.move([part], 0, 2.54, sheet=sheet)
        play('ctrl+z')
        assert other.id.value not in s.content(sheet), 'undo brought back what the commit has deleted'
    after = s.content(sheet)
    assert other.id.value not in after
    for want in (before, made, first):
        play('ctrl+z')
        assert settles(lambda: s.content(sheet), want), 'the steps are not undone one by one'
    for want in (made, before, after):
        play('ctrl+y')
        assert settles(lambda: s.content(sheet), want), 'the steps are not done again one by one'

    s.send(editor.BeginCommit(header=s.header()))
    s.move([part], 0, 2.54, sheet=sheet)
    time.sleep(11)
    play('ctrl+z')
    assert settles(lambda: s.content(sheet), before), 'a quiet client keeps undo away'
    try:
        s.move([part], 0, 2.54, sheet=sheet)
        raise AssertionError('the client is not told that its commit is gone')
    except ApiError as error:
        assert 'dropped' in str(error), error
    s.move([part], 0, 2.54, sheet=sheet)


def test_drop_forgets(s, sheet):
    """What a dropped commit had made can't come back, though a person had moved it."""
    x, y = free_corner(s, sheet)
    before = s.content(sheet)
    n = copy_of(two_pin(s), x, y)
    with dropped(s):
        s.create(n, sheet=sheet)
        s.move([n.id.value], 0, 2.54, sheet=sheet)
        was = position(s, sheet, n.id.value)
        select(s, sheet, n.id.value)
        play('m', (6, 6, 6), 'Return')
        assert settles(lambda: position(s, sheet, n.id.value) != was, True), 'the person could not move it'
    assert s.content(sheet) == before
    play('ctrl+y', 'ctrl+z')
    time.sleep(0.5)
    assert n.id.value not in s.content(sheet), 'a dropped part is back'


def test_dropped_member(s, sheet):
    """A group lets go of what a dropped commit had put into it, and gets back what the commit had taken out."""
    x, y = free_corner(s, sheet)
    parts = [r.id.value for i in range(2) for r in s.create(copy_of(two_pin(s), x + 25.4 * i, y), sheet=sheet)]
    group = st.Group(id=kiid(new_id()), name='made by a test', items=[kiid(i) for i in parts])
    s.create(group, sheet=sheet)
    before = s.content(sheet)

    def put(*members):
        now, = s.by_id(group.id.value, sheet=sheet)
        del now.items[:]
        now.items.extend(kiid(i) for i in members)
        s.update(now, sheet=sheet)

    new = copy_of(two_pin(s), x + 50.8, y)
    other = st.Group(id=kiid(new_id()), name='another', items=[kiid(parts[1]), new.id])

    for person in (), ('ctrl+z',), ('m', (6, 6, 6), 'Return'):
        with dropped(s):
            s.create(new, sheet=sheet)
            put(*parts, new.id.value)
            s.move([new.id.value], 0, 2.54, sheet=sheet)
            put(parts[0], new.id.value)
            s.create(other, sheet=sheet)
            s.move([group.id.value], 2.54, 0, sheet=sheet)
            if person:
                select(s, sheet, new.id.value)
                play(*person)
                time.sleep(0.5)
        assert s.content(sheet) == before, f'after {person}'
    s.move([group.id.value], 0, 2.54, sheet=sheet)
    s.delete(group.id.value, sheet=sheet)
    play('ctrl+z', 'ctrl+z')
    assert settles(lambda: s.content(sheet), before), 'after a move, a deletion and their undo'
    play('ctrl+y', 'ctrl+y')
    assert settles(lambda: group.id.value in s.content(sheet), False), 'redo'


def test_changed_moved_deleted(s, sheet):
    """All in one commit: undone or dropped, the part is what it was before."""
    x, y = free_corner(s, sheet)
    ident, _, _ = part_with_bent_wire(s, sheet, x, y)
    before = s.content(sheet)

    def edit(moves):
        part, = s.by_id(ident, sheet=sheet)
        part.value_field.text.text = 'CHANGED'
        s.update(part, sheet=sheet)
        for d in moves:
            s.move([ident], *d, sheet=sheet)
        s.delete(ident, sheet=sheet)

    for moves in ((), ((0, 2.54),), ((0, 2.54), (2.54, 0))):
        with dropped(s):
            edit(moves)
        assert s.content(sheet) == before, f'dropped after {len(moves)} moves'
        with s.commit():
            edit(moves)
        assert ident not in s.content(sheet)
        play('ctrl+z')
        assert settles(lambda: s.content(sheet), before), f'undone after {len(moves)} moves'


def test_drop_leaves_sheet(s, sheet):
    """Nor does the window stay on a sheet that is gone."""
    x, y = free_corner(s, sheet)
    new = st.SheetSymbol(id=kiid(new_id()))
    new.position.x_nm, new.position.y_nm, new.size.x_nm, new.size.y_nm = nm(x), nm(y), nm(25.4), nm(25.4)
    new.name_field.text.text, new.filename_field.text.text = 'made by a test', 'made_by_a_test.kicad_sch'
    inner = st.SheetSymbol()
    inner.CopyFrom(new)
    inner.id.value = new_id()
    inner.name_field.text.text, inner.filename_field.text.text = 'inside', 'inside_the_test.kicad_sch'
    with dropped(s):
        s.create(new, sheet=sheet)
        s.move([new.id.value], 0, 2.54, sheet=sheet)
        path = next(i.path for i in s.sheets() if i.path.path[-1].value == new.id.value)
        s.create(inner, sheet=path)
        s.move([inner.id.value], 0, 2.54, sheet=path)
        for _ in range(20):
            if shown(s)[-1] == inner.id.value:
                break
            play('Page_Down')
        assert shown(s)[-1] == inner.id.value, shown(s)
    assert shown(s) == tuple(p.value for p in sheet.path), shown(s)
    play('Home')
    s.symbols(sheet)


def test_selection_stays(s, sheet):
    """A person's selection is theirs, whatever is dragged meanwhile."""
    x, y = free_corner(s, sheet)
    part, far, _ = part_with_bent_wire(s, sheet, x, y)
    symbols = [i.id.value for i in s.symbols(sheet) if i.id.value != part and not i.reference_field.text.text.startswith('#')]
    chosen = {symbols[0], far, part}
    select(s, sheet, *chosen)
    assert refuse(s, sheet, symbols[0])
    assert selected(s, sheet) == chosen, 'lost by a refused drag'
    assert refuse(s, sheet, part)
    assert selected(s, sheet) == chosen, 'lost by a refused drag of the selected'
    for ident in (part, symbols[1], symbols[0]):
        s.move([ident], 0, 2.54, sheet=sheet)
        assert selected(s, sheet) == chosen, 'lost by a drag'
        with s.commit():
            s.move([ident], 0, -2.54, sheet=sheet)
            assert selected(s, sheet) == chosen, 'lost by a drag in a commit'
        assert selected(s, sheet) == chosen, 'lost at the end of a commit'


def test_between(s, sheet):
    """A person's drags and undo between a client's, refused ones and commits and those of other sheets among them: every
    person's drag is undone to what was there before."""
    rng = random.Random(int(os.environ.get('SEED', 1)))
    others = [i.path for i in s.sheets()]
    dragged = 0
    for _ in range(int(os.environ.get('STEPS', 25))):
        there = rng.choice(others)
        parts = [i.id.value for i in s.symbols(there) if not i.reference_field.text.text.startswith('#')]
        want = connections(s)
        refuse(s, there, rng.choice(parts))
        _, _, ident = rng.choice(draggable(s, there))
        d = rng.choice((-2.54, 0, 2.54)), rng.choice((-2.54, 2.54))
        how = rng.choice(('alone', 'commit', 'dropped', 'none'))
        if how != 'none':
            with {'alone': contextlib.nullcontext, 'commit': s.commit, 'dropped': lambda: dropped(s)}[how]():
                s.move([ident], *d, sheet=there)
        assert connections(s) == want, f'a drag ({how}) of {ident} by {d} changed nets'

        kind, _, ident = rng.choice(draggable(s, sheet))
        before = s.content(sheet)
        select(s, sheet, ident)
        play(rng.choice('ggm'), (rng.randint(-9, 9), rng.randint(-9, 9), 3), 'Return')
        changed = settles(lambda: s.content(sheet) != before, True, 2)
        play('Escape', 'Escape')
        if changed:
            dragged += 1
            play('ctrl+z')
            assert settles(lambda: s.content(sheet), before), f'undo of a drag of {kind} {ident}, after a drag ({how}), left something'
    assert dragged
    return f'{dragged} drags by hand'


def test_random_input(s, sheet):
    """Moves and drags mixed with undo, delete and cancel. Whatever comes of it, KiCad lives.

    In between new wires, which undo takes back, and a new edit then frees."""
    rng = random.Random(int(os.environ.get('SEED', 1)))
    x, y = free_corner(s, sheet)
    for n in range(int(os.environ.get('STEPS', 25))):
        items = s.symbols(sheet) + sorted(s.items(sheet, enums.KOT_SCH_LINE), key=lambda i: i.id.value)
        chosen = [i.id.value for i in rng.sample(items, min(len(items), rng.choice((1, 1, 2, 5))))]
        along = rng.randint(-12, 12), rng.randint(-12, 12), 3
        if n % 2 == 0:
            part, _, along = part_with_bent_wire(s, sheet, x, y + 5.08 * rng.randint(0, 20))
            chosen = [part]
        select(s, sheet, *chosen)
        script = [rng.choice('gggm'), along]
        for _ in range(rng.randint(0, 2)):
            script += rng.choice(([], [], ['r'], ['g'], ['m'], ['x']))
            script.append((rng.randint(-12, 12), rng.randint(-12, 12), 3))
        script.append(rng.choice(('Escape', 'Escape', 'Return', 'Delete', 'ctrl+z')))
        script += rng.choice(([], ['ctrl+z'], ['ctrl+z'], ['ctrl+z', 'ctrl+z'], ['ctrl+y'], ['Delete'], ['ctrl+z', 'Delete']))
        play(*script, 'Escape', 'Escape')
    s.symbols(sheet)


def main():
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(2))
    out = bed('up', sys.argv[1], '--name', NAME)
    directory = re.search(r'(/\S*kicad-beds\S*/' + NAME + ')', out).group(1)
    failed = 0
    try:
        s = Sch(f'ipc://{directory}/tmp/kicad/api.sock').attach()
        for name, test in [(n, t) for n, t in globals().items()
                           if n.startswith('test_') and callable(t) and os.environ.get('K', '') in n]:
            try:
                print('ok  ', name, test(s, s.sheets()[0].path) or '', flush=True)
            except (ApiError, AssertionError) as error:
                failed += 1
                line = next(f for f in traceback.extract_tb(error.__traceback__)[::-1] if 'schedit' in f.filename)
                print('FAIL', name, type(error).__name__, str(error)[:1500] or line.line, f'({line.name}:{line.lineno})', flush=True)
            except pynng.exceptions.NNGException as error:
                failed += 1
                print('FAIL', name, 'KiCad does not answer', error)
                break
    finally:
        if 'OUT' in os.environ:
            bed('shot', NAME, os.environ['OUT'] + f'/{NAME}.png')
        bed('down', NAME)
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
