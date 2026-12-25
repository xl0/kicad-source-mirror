#!/usr/bin/env python3
"""A person at the keyboard of an editor with a window, and a client of the API beside them.

[K=part of a name] [SEED=1] [STEPS=25] [NAME=name of the bed] [NET=1] test_person.py project.kicad_pro

NET=1 for a build whose API_HANDLER_EDITOR::ReadyToEdit() does nothing: then a person's edit doesn't drop the commits it
touches when it begins, and what it does at its end must be enough.

Brings up a bed (agent-loop/bed.py) of its own and takes it down."""
import itertools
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
from test_schedit import (FREE_ENDS, check_free_end, connections, copy_of, draggable, ended, free_corner, junctions, near, new_sheet,
                          place_fields, refuse, set_value, two_pin)
from test_undo import BED, bed

test_undo.NAME = NAME = os.environ.get('NAME', 'schedit-person')
os.environ.update(HEAP_CHECKS | GROUP_CHECKS)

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
    begun = s.begin()
    try:
        yield
    finally:
        s.end(begun, None)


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

    begun = s.begin()
    s.move([part], 0, 2.54, sheet=sheet)
    time.sleep(11)
    play('ctrl+z')
    assert settles(lambda: s.content(sheet), before), 'a quiet client keeps undo away'
    how, text = ended(s, sheet, begun)
    assert how == 'dropped', text
    s.move([part], 0, 2.54, sheet=sheet)


def test_undo_of_two(s, sheet):
    """Two quiet clients: one Ctrl+Z drops the commits of both, and takes back one step of the person's."""
    x, y = free_corner(s, sheet)
    part, far, _ = part_with_bent_wire(s, sheet, x, y)
    first = s.content(sheet)
    s.move([part], 0, 2.54, sheet=sheet)
    other = Sch(s.socket, 'another').attach()
    begun = [(i, i.begin()) for i in (s, other)]
    new = copy_of(two_pin(s), x + 50.8, y, 'U902')
    s.create(new, sheet=sheet)
    s.move([part], 0, 2.54, sheet=sheet)
    other.delete(far, sheet=sheet)
    other.move([new.id.value], 0, 2.54, sheet=sheet)        # ends the commit of the first
    how, text = ended(s, sheet, begun[0][1])
    assert how == 'stayed', text
    begun[0], was = (s, s.begin()), s.content(sheet)
    s.move([new.id.value], 2.54, 0, sheet=sheet)
    how, text = ended(other, sheet, begun[1][1])
    assert how == 'stayed', text
    begun[1] = other, other.begin()
    other.create(wire((x, y + 60.96), (x + 10.16, y + 60.96)), sheet=sheet)
    other.move([part], 2.54, 0, sheet=sheet)
    time.sleep(11)
    play('ctrl+z')
    time.sleep(1)
    now = s.content(sheet)
    assert now not in (was, first)
    for client, commit in begun:
        how, text = ended(client, sheet, commit)
        assert how == 'dropped', text
    play('ctrl+y')
    assert settles(lambda: s.content(sheet), was), 'one Ctrl+Z has taken back more than one step'
    play('ctrl+z', 'ctrl+z', 'ctrl+z')
    assert settles(lambda: s.content(sheet), first)


# What a client does in its commit about the person's part, and the part that the person then edits
def label_and_wire(s, sheet, part, x, y):
    pin = s.bounds(part, sheet=sheet)[part].pins[1]
    (px, py), out = at(pin.position), (pin.direction_x, pin.direction_y)
    end = px + 7.62 * out[0], py + 7.62 * out[1]
    label = st.LocalLabel(id=kiid(new_id()), spin_style=st.SLSS_RIGHT)
    label.text.text, label.position.x_nm, label.position.y_nm = 'BY_THE_CLIENT', nm(end[0]), nm(end[1])
    s.create(wire((px, py), end), label, sheet=sheet)
    s.autoplace(part, sheet=sheet)
    return part


def own_part(s, sheet, part, x, y):
    new = copy_of(two_pin(s), x + 50.8, y, 'U902')
    s.create(new, sheet=sheet)
    s.move([new.id.value], 0, 2.54, sheet=sheet)
    return new.id.value


def new_value(s, sheet, part, x, y):
    now, = s.by_id(part, sheet=sheet)
    now.value_field.text.text = 'BY_THE_CLIENT'
    s.update(now, sheet=sheet)
    return part


def wire_only(s, sheet, part, x, y):
    pin = s.bounds(part, sheet=sheet)[part].pins[1]
    (px, py), out = at(pin.position), (pin.direction_x, pin.direction_y)
    s.create(wire((px, py), (px + 10.16 * out[0], py + 10.16 * out[1])), sheet=sheet)
    own_part(s, sheet, part, x, y)      # its move puts the wire on the sheet as well
    return part


DRAG, MOVE = ('g', (6, 6, 6), 'Return'), ('m', (6, 6, 6), 'Return')


def check_ended(s, sheet, begun, before, applied, name, want='stayed' if 'NET' in os.environ else 'dropped'):
    """After the person has changed something that the open commit `begun` was about. `before` is the sheet before the
    commit, `applied` that with what the commit had put there."""
    after = s.content(sheet)
    how, text = ended(s, sheet, begun)
    assert how == want, text
    assert begun.value in text or how == 'dropped', text
    steps = [i for i in (before, applied, after) if i != applied or how == 'stayed']
    if how == 'dropped' and after == before:        # what the person has grabbed is gone
        return how, text
    assert after != steps[-2], f'{name}: the person has changed nothing'
    last = s.unsaved()[:2]
    assert not last[0].by_api, last
    if how == 'stayed':
        assert last[1].by_api and last[1].id.value == begun.value and last[1].message in text, last
        play('ctrl+z')
        assert settles(lambda: s.content(sheet), applied), f'{name}: undo by the person'
        s.undo(begun)
        assert s.content(sheet) == before, f'{name}: undo by the client'
        s.undo(begun, redo=True)
        assert s.content(sheet) == applied, f'{name}: redo by the client'
        play('ctrl+y')
        assert settles(lambda: s.content(sheet), after), f'{name}: redo by the person'
    for want in steps[-2::-1]:
        play('ctrl+z')
        assert settles(lambda: s.content(sheet), want), f'{name}: undo, {how}'
    for want in steps[1:]:
        play('ctrl+y')
        assert settles(lambda: s.content(sheet), want), f'{name}: redo, {how}'
    for want in steps[-2::-1]:
        play('ctrl+z')
        assert settles(lambda: s.content(sheet), want), f'{name}: undo once more, {how}'
    return how, text


def test_person_takes_over(s, sheet):
    """The person edits what an open commit has changed: the person's edit stands, the client is told what became of its own,
    and undo and redo go through both."""
    x, y = free_corner(s, sheet)
    part, _, _ = part_with_bent_wire(s, sheet, x, y)
    before, said = s.content(sheet), set()
    for change in label_and_wire, own_part, new_value, wire_only:
        for keys in DRAG, MOVE, ('Delete',), ('r',), ('x',):
            if change is wire_only and keys is not DRAG:
                continue        # no edit of what the client has made
            name = f'{change.__name__}, {keys[0]}'
            begun = s.begin()
            ident = change(s, sheet, part, x, y)
            applied = s.content(sheet)
            assert applied != before
            staged = wire((x, y + 60.96), (x + 10.16, y + 60.96))
            s.create(staged, sheet=sheet)
            select(s, sheet, ident)
            play(*keys)
            settles(lambda: s.content(sheet) != applied, True)
            play('Escape', 'Escape')
            assert staged.id.value not in s.content(sheet), f'{name}: more of the commit was put on the sheet'
            said.add(check_ended(s, sheet, begun, before, applied, name))
            # Frees what redo had
            s.create(wire((x, y + 71.12), (x + 10.16, y + 71.12)), sheet=sheet)
            play('ctrl+z')
            assert settles(lambda: s.content(sheet), before), name
    return max(said)[1]


def test_find_and_replace(s, sheet):
    """A tool that doesn't say what it is about to edit: what the client had put on the sheet stays, as a step of its own."""
    x, y = free_corner(s, sheet)
    part, _, _ = part_with_bent_wire(s, sheet, x, y)
    before = s.content(sheet)
    begun = s.begin()
    new_value(s, sheet, part, x, y)
    own_part(s, sheet, part, x, y)
    applied = s.content(sheet)
    staged = wire((x, y + 60.96), (x + 10.16, y + 60.96))
    s.create(staged, sheet=sheet)
    title, by_name = 'Find and Replace', ('--window', 'Find and Replace')
    s.send(editor.ClearSelection(header=s.header(sheet)))       # Its text would be what to search for
    play('ctrl+alt+f')
    bed('place', NAME, title, '700', '400', '640', '340')
    bed('click', NAME, '230', '25', *by_name)
    bed('type', NAME, 'BY_THE_CLIENT')
    bed('click', NAME, '230', '62', *by_name)
    bed('type', NAME, 'BY_THE_PERSON')
    bed('click', NAME, '23', '165', *by_name)       # Include hidden fields
    bed('click', NAME, '577', '107', *by_name)      # Replace All
    assert settles(lambda: 'BY_THE_PERSON' in s.content(sheet), True), 'nothing was replaced'
    bed('click', NAME, '577', '147', *by_name)
    assert staged.id.value not in s.content(sheet)
    return check_ended(s, sheet, begun, before, applied, 'find and replace', 'stayed')[1]


def test_person_elsewhere(s, sheet):
    """A commit stays open while the person edits other things, and copies its own."""
    x, y = free_corner(s, sheet)
    part, _, _ = part_with_bent_wire(s, sheet, x, y)
    other, _, _ = part_with_bent_wire(s, sheet, x + 101.6, y)
    before = s.content(sheet)
    for change in label_and_wire, own_part, new_value, wire_only:
        begun = s.begin()
        ident = change(s, sheet, part, x, y)
        s.move([part], 0, 2.54, sheet=sheet)
        select(s, sheet, ident)
        play('ctrl+c', 'grave')
        for keys in DRAG, MOVE, ('r',), ('x',), ('Delete',):
            was = s.content(sheet)
            select(s, sheet, other)
            play(*keys)
            assert settles(lambda: s.content(sheet) != was, True), f'{keys[0]} did nothing'
        s.end(begun)
        after = s.content(sheet)
        play(*['ctrl+z'] * 6)
        assert settles(lambda: s.content(sheet), before), f'undo after {change.__name__}'
        play(*['ctrl+y'] * 6)
        assert settles(lambda: s.content(sheet), after), f'redo after {change.__name__}'
        play(*['ctrl+z'] * 6)
        assert settles(lambda: s.content(sheet), before), f'undo after {change.__name__}'


def test_same_items(s, sheet):
    """Random edits of the person among the items of an open commit: whatever becomes of it, undo leads back to what was
    there before."""
    rng = random.Random(int(os.environ.get('SEED', 1)))
    counts = {}
    for n in range(int(os.environ.get('STEPS', 25))):
        before = s.content(sheet)
        begun, mine = s.begin(), []
        for _ in range(rng.randint(1, 3)):
            kind, _, ident = rng.choice([i for i in draggable(s, sheet) if i[0] in ('symbol', 'wire', 'label')])
            what = rng.choice(('value', 'drag', 'move', 'autoplace', 'delete', 'create'))
            if what == 'create':
                x, y = free_corner(s, sheet)
                ident = own_part(s, sheet, None, x, y)
            elif kind == 'symbol' and what in ('value', 'autoplace'):
                new_value(s, sheet, ident, 0, 0) if what == 'value' else s.autoplace(ident, sheet=sheet)
            elif what == 'delete':
                s.delete(ident, sheet=sheet)
            else:
                s.move([ident], 0, rng.choice((-2.54, 2.54)), sheet=sheet, drag=what == 'drag', allow_net_changes=True)
            mine.append(ident)
        applied = s.content(sheet)
        there = {i for _, _, i in draggable(s, sheet)}
        mine = [i for i in mine if i in there]
        ident = rng.choice(mine if mine and rng.random() < .7 else sorted(there))
        keys = rng.choice((DRAG, DRAG, MOVE, ('Delete',), ('r',)))
        name = f'{n}: {keys[0]} of {ident}'
        select(s, sheet, ident)
        play(*keys)
        changed = settles(lambda: s.content(sheet) != applied, True, 2)
        play('Escape', 'Escape')
        try:
            s.end(begun)
            how = 'open'
        except ApiError as error:
            how = 'dropped' if 'nothing of it is in the document' in str(error) else 'stayed'
        counts[how] = counts.get(how, 0) + 1
        after = s.content(sheet)
        presses = 0
        while s.content(sheet) != before and presses < 2:
            play('ctrl+z')
            presses += 1
            if how == 'stayed' and presses == 1:
                assert settles(lambda: s.content(sheet), applied), f'{name} ({how}): one undo'
            settles(lambda: s.content(sheet), before, 1.5)
        assert s.content(sheet) == before, f'{name} ({how}): undo'
        play(*['ctrl+y'] * presses)
        assert settles(lambda: s.content(sheet), after), f'{name} ({how}): redo'
        play(*['ctrl+z'] * presses)
        assert settles(lambda: s.content(sheet), before), f'{name} ({how}): undo once more'
        if rng.random() < .5:       # goes on from there, and frees what redo had
            s.move([rng.choice([i for k, _, i in draggable(s, sheet) if k == 'symbol'])], 0, 2.54, sheet=sheet)
    return counts


def test_dropped_member(s, sheet):
    """A group lets go of what a dropped commit had put into it, and gets back what the commit had taken out."""
    x, y = free_corner(s, sheet)
    parts = [r.id.value for i in range(2) for r in s.create(copy_of(two_pin(s), x + 25.4 * i, y), sheet=sheet)]
    group = st.Group(id=kiid(new_id()), name='made by a test', items=[kiid(i) for i in parts])
    s.create(group, sheet=sheet)
    before = s.content(sheet)

    def put(*members):
        set_group(s, sheet, group.id.value, *members)

    new = copy_of(two_pin(s), x + 50.8, y)
    other = st.Group(id=kiid(new_id()), name='another', items=[kiid(parts[1]), new.id])

    for person in (), ('ctrl+z',):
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


def set_group(s, sheet, group, *members):
    now, = s.by_id(group, sheet=sheet)
    del now.items[:]
    now.items.extend(kiid(i) for i in members)
    s.update(now, sheet=sheet)


def new_group(s, sheet, name, *members, id=None):
    made, = s.create(st.Group(id=kiid(id or new_id()), name=name, items=[kiid(i) for i in members]), sheet=sheet)
    return made.id.value


def groups_of(s, sheet):
    return {g.id.value: {i.value for i in g.items} for g in s.items(sheet, enums.KOT_SCH_GROUP)}


def test_group_and_members_deleted(s, sheet):
    """In one request, which KiCad goes through in the order of the ids: the group before its members and after them; and a
    group in a group that stays."""
    x, y = free_corner(s, sheet)
    a, b, c = [r.id.value for i in range(3)
               for r in s.create(copy_of(two_pin(s), x + 25.4 * i, y, f'U90{i}'), sheet=sheet)]

    for first, second in ('0', 'f'), ('f', '0'):
        inner, outer = first * 8 + new_id()[8:], second * 8 + new_id()[8:]
        new_group(s, sheet, 'inner', a, b, id=inner)
        new_group(s, sheet, 'outer', inner, c, id=outer)
        before, full = s.content(sheet), {inner: {a, b}, outer: {inner, c}}
        assert groups_of(s, sheet) == full

        for gone, left in (((inner,), {outer: {c}}), ((inner, a), {outer: {c}}), ((inner, a, b), {outer: {c}}),
                           ((outer,), {inner: {a, b}}), ((outer, c), {inner: {a, b}}), ((outer, inner), {}),
                           ((outer, inner, a), {}), ((outer, a), {inner: {b}})):
            for how in ('request', 'one by one', 'dropped')[:3 if first == '0' else 1]:
                name = f"{how}, group {first}: {[{inner: 'inner', outer: 'outer', a: 'a', b: 'b', c: 'c'}[i] for i in gone]}"
                begun = None if how == 'request' else s.begin()
                for ids in [(i,) for i in gone] if how == 'one by one' else [gone]:
                    s.delete(*ids, sheet=sheet)
                assert groups_of(s, sheet) == left, name
                s.content(sheet)
                if begun:
                    s.end(begun, None if how == 'dropped' else 'test')
                if how != 'dropped':
                    after = s.content(sheet)
                    there = {i.id.value for i in s.symbols(sheet)}
                    assert groups_of(s, sheet) == left and {a, b, c} - there == {a, b, c} & set(gone), name
                    for key, want in (('ctrl+z', before), ('ctrl+y', after), ('ctrl+z', before))[:3 if how == 'request' else 1]:
                        play(key)
                        assert settles(lambda: s.content(sheet), want), f'{name}: {key}'
                assert s.content(sheet) == before and groups_of(s, sheet) == full, name
        s.delete(inner, outer, sheet=sheet)


def test_groups_of_ended(s, sheet):
    """Another client takes an item of a commit that has changed groups. What becomes of the commit is a step that the person's
    undo and redo take back and bring back, also with the file that is saved in between."""
    other = Sch(s.socket, 'another').attach()
    x, y = free_corner(s, sheet)
    a, b, c, d = [r.id.value for i in range(4)
                  for r in s.create(copy_of(two_pin(s), x + 25.4 * i, y, f'U90{i}'), sheet=sheet)]
    one, two = new_group(s, sheet, 'one', a, b), new_group(s, sheet, 'two', c, d)

    def state():
        return s.content(sheet), groups_of(s, sheet)

    def saved():
        s.save()
        with open(glob.glob(f'{os.environ["BED"]}/files/*/{os.path.basename(sys.argv[1])[:-10]}.kicad_sch')[0]) as f:
            return re.sub(r'\s+', '', f.read())

    def delete():
        s.delete(c, sheet=sheet)

    def regroup():
        new_group(s, sheet, 'three', b)

    def delete_and_regroup():
        set_value(s, sheet, a, 'CHANGED')
        delete()
        regroup()
        set_value(s, sheet, b, 'CHANGED')

    def move_too():
        set_group(s, sheet, one, a, d)
        delete_and_regroup()
        s.move([d], 0, 2.54, sheet=sheet)

    def member_then_group():
        delete()
        s.delete(two, sheet=sheet)

    def group_of_the_commit():
        s.delete(new_group(s, sheet, 'three', b, c), sheet=sheet)
        set_value(s, sheet, c, 'CHANGED')

    def inner_group_of_the_commit():
        inner = new_group(s, sheet, 'inner', b, c)
        outer = new_group(s, sheet, 'outer', inner, d)
        s.delete(inner, sheet=sheet)
        assert groups_of(s, sheet) == {one: {a}, two: set(), outer: {d}}

    def outer_group_of_the_commit():
        inner = new_group(s, sheet, 'inner', b, c)
        s.delete(new_group(s, sheet, 'outer', inner, d), sheet=sheet)
        assert groups_of(s, sheet) == {one: {a}, two: set(), inner: {b, c}}

    before = state()
    for edit, taken in ((delete, two), (regroup, b), (delete_and_regroup, a), (delete_and_regroup, b), (move_too, b),
                        (move_too, d), (member_then_group, None), (group_of_the_commit, b), (group_of_the_commit, c),
                        (inner_group_of_the_commit, b), (outer_group_of_the_commit, c), (outer_group_of_the_commit, d)):
        name = f'{edit.__name__}, then another takes {"abcd2-"[(a, b, c, d, two, None).index(taken)]}'
        begun = s.begin()
        edit()
        applied = state()
        assert applied != before, name
        if taken is None:       # nothing of it is left on the sheet
            s.end(begun)
        if taken == two:
            set_group(other, sheet, two, d, a)
        else:
            set_value(other, sheet, taken or a, 'BY ANOTHER')
        after = state()
        if taken:
            how, text = ended(s, sheet, begun)
            assert how == 'stayed', (name, text)
        steps = [before, applied, after]
        for key, want in (('ctrl+z', 1), ('ctrl+z', 0), ('ctrl+y', 1), ('ctrl+y', 2), ('ctrl+z', 1), ('ctrl+z', 0)):
            play(key)
            assert settles(state, steps[want]), f'{name}: {key} to {want}'
            assert saved() == re.sub(r'\s+', '', s.content(sheet)), f'{name}: the file after {key}'
        # As groups that nothing has happened to
        begun = s.begin()
        s.delete(c, sheet=sheet)
        assert groups_of(s, sheet) == {one: {a, b}, two: {d}}, name
        s.end(begun, None)
        assert state() == before, name


def test_entered_group(s, sheet):
    """The person is in a group that a commit has made, and the commit is dropped; or one that a client dissolves."""
    x, y = free_corner(s, sheet)
    parts = [r.id.value for i in range(2) for r in s.create(copy_of(two_pin(s), x + 25.4 * i, y), sheet=sheet)]
    before = s.content(sheet)

    def selected():
        return {unpack(i).id.value for i in s.send(editor.GetSelection(header=s.header(sheet))).items}

    def enter():
        s.send(editor.ClearSelection(header=s.header(sheet)))
        s.send(editor.FocusOnItems(document=s.document(sheet), items=[kiid(parts[0])]))
        time.sleep(.5)
        bed('click', NAME, '1112', '550', '--double')
        assert settles(selected, set(parts)), f'not in the group: {selected()}'

    def back(how):
        for _ in range(4):
            play('ctrl+z')
            if settles(lambda: s.content(sheet), before, 1):
                return
        raise AssertionError(f'{how}: undo')

    for how in 'drop', 'drop', 'dissolve', 'dissolve and drop':
        begun = s.begin()
        group = new_group(s, sheet, 'made', *parts)
        if 'dissolve' in how:
            s.end(begun)
            begun = s.begin()
        enter()
        if 'dissolve' in how:
            s.delete(group, sheet=sheet)
        s.end(begun, None if 'drop' in how else 'test')
        for _ in range(2):
            bed('click', NAME, '1112', '550')
            bed('click', NAME, '1300', '800')
            play('r', 'Escape', 'Escape')
        s.content(sheet)
        select(s, sheet, parts[0])
        play(*MOVE)
        assert settles(lambda: s.content(sheet) != before, True), how
        back(how)
        s.move([parts[1]], 0, 2.54, sheet=sheet)        # frees what redo had
        bed('click', NAME, '1112', '550')
        play('Escape')
        back(how)


def test_groups_at_random(s, sheet):
    """Two clients and the person change groups and what is in them. Their members agree after every step (GROUP_CHECKS), a
    commit is one step, and undo and redo lead back and forth."""
    rng = random.Random(int(os.environ.get('SEED', 1)))
    other = Sch(s.socket, 'another').attach()
    x, y = free_corner(s, sheet)
    own, made, counts, name = [], [], {}, 'at the beginning'       # in the order they were made, whatever their ids

    def content():
        try:
            return s.content(sheet)
        except ApiError as error:
            raise AssertionError(f'{name}: {error}')

    def part(client):
        new, = client.create(copy_of(two_pin(s), x + 25.4 * rng.randrange(8), y + 25.4 * rng.randrange(8)), sheet=sheet)
        own.append(new.id.value)

    def there():
        on_sheet = {i.id.value for i in s.symbols(sheet)}
        return [i for i in own if i in on_sheet], [i for i in made if i in groups_of(s, sheet)]

    def edit(client):
        """Not all of it is possible: a part may be gone, a group may contain the other."""
        nonlocal name
        parts, groups = there()
        what = rng.choice(('part', 'new', 'new', 'members', 'members', 'delete', 'delete', 'dissolve', 'move', 'value'))
        some = rng.sample(parts + groups, min(len(parts + groups), rng.randint(1, 3)))
        with contextlib.suppress(ApiError):
            if what == 'part' or len(parts) < 4:
                part(client)
            elif what == 'new':
                made.append(new_group(client, sheet, 'made', *some))
            elif what == 'members' and groups:
                set_group(client, sheet, rng.choice(groups), *some)
            elif what == 'dissolve' and groups:
                client.delete(rng.choice(groups), sheet=sheet)
            elif what == 'delete':
                client.delete(*some[:2], sheet=sheet)
            elif what == 'move':
                client.move(some, 2.54, 0, sheet=sheet, drag=rng.random() < .5)
            else:
                set_value(client, sheet, rng.choice(parts), new_id())
        name += f', {what}'
        content()

    for _ in range(6):
        part(s)
    for n in range(int(os.environ.get('STEPS', 25))):
        before, begun = content(), s.begin()
        name = f'{n}: '
        for _ in range(rng.randint(1, 5)):
            edit(s)
        by = rng.choice(('nobody', 'another', 'another', 'person', 'person'))
        if by == 'another':
            name += ' | another'
            edit(other)
        elif by == 'person':
            items = sum(there(), [])
            keys = rng.choice((DRAG, MOVE, ('Delete',), ('r',), ('ctrl+z',)))
            select(s, sheet, *rng.sample(items, min(len(items), 2)))
            name += f' | person: {keys[0]}'
            play(*keys)
            time.sleep(.5)
            play('Escape', 'Escape')
        content()
        drop = rng.random() < .2
        try:
            s.end(begun, None if drop else 'test')
            how = 'given up' if drop else 'open'
        except ApiError as error:
            how = 'dropped' if 'nothing of it is in the document' in str(error) else 'stayed'
        counts[how] = counts.get(how, 0) + 1
        name += f' ({how})'
        after = content()
        if by == 'nobody' and drop:
            assert after == before, name
        steps = [after]
        while steps[-1] != before and len(steps) < (2 if by == 'nobody' else 4):
            play('ctrl+z')
            assert settles(lambda: content() != steps[-1], True), f'{name}: an undo that does nothing'
            steps.append(content())
        assert steps[-1] == before, f'{name}: {len(steps) - 1} undone'
        for _ in range(2):
            for want in steps[-2::-1]:
                play('ctrl+y')
                assert settles(content, want), f'{name}: redo'
            if _ or rng.random() < .5:
                break                       # goes on from there
            for want in steps[1:]:
                play('ctrl+z')
                assert settles(content, want), f'{name}: undo once more'
    return counts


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


def joined(nets):
    return {frozenset(pair) for net in nets for pair in itertools.combinations(net, 2)}


def by_hand_and_api(s, sheet, ident, motion):
    """One drag made both ways: ((connections, junctions) before, the same by hand, and through the API, the offset).

    None if the hand moved nothing, or dropped it into a sheet, as KiCad does with what nothing is connected to."""
    def state():
        return joined(connections(s)), set(junctions(s, sheet))

    before, was, place = s.content(sheet), state(), position(s, sheet, ident)
    select(s, sheet, ident)
    play('g', motion, 'Return')
    settles(lambda: s.content(sheet) != before, True, 2)
    play('Escape', 'Escape')
    if s.content(sheet) == before:
        return None
    if ident not in s.content(sheet):
        assert any(ident in s.content(i.path) for i in s.sheets()), f'{ident} is on no sheet after a drag by hand'
        play('ctrl+z')
        assert settles(lambda: s.content(sheet), before), 'undo of a drop into a sheet'
        return None
    x, y = position(s, sheet, ident)
    hand = state()
    play('ctrl+z')
    assert settles(lambda: s.content(sheet), before), 'undo of a drag by hand'
    r = s.move([ident], x - place[0], y - place[1], sheet=sheet, allow_net_changes=True)
    api = state()
    assert (api[0] != was[0]) == bool(r.net_changes), f'a drag of {ident} changed nets and did not say so'
    play('ctrl+z')
    assert settles(lambda: s.content(sheet), before), 'undo of a drag through the API'
    return was, hand, api, (x - place[0], y - place[1])


def test_pin_under_stretched_wire(s, sheet):
    """It gets connected, by hand and through the API, and the API says so.

    See https://gitlab.com/kicad/code/kicad/-/work_items/25002"""
    x, y = free_corner(s, sheet)
    part, _, _ = part_with_bent_wire(s, sheet, x, y)
    pin = s.bounds(part, sheet=sheet)[part].pins[0]
    (px, py), out = at(pin.position), (pin.direction_x, pin.direction_y)
    target = px - 2.54 * out[0], py - 2.54 * out[1]
    other, = s.create(copy_of(two_pin(s), x, y + 50.8, 'U901'), sheet=sheet)
    for angle in 0, 90:         # with one pin only on the wire
        other.transform.orientation = ANGLES[angle]
        s.update(other, sheet=sheet)
        first, second = s.bounds(other.id.value, sheet=sheet)[other.id.value].pins[:2]
        (ax, ay), (bx, by) = at(first.position), at(second.position)
        if (bx - ax) * out[1] != (by - ay) * out[0]:
            break
    s.move([other.id.value], target[0] - ax, target[1] - ay, sheet=sheet, drag=False)
    path = '/'.join(p.value for p in sheet.path)
    pair = frozenset(((path, pin.id.value), (path, first.id.value)))
    for aside in 0, 0, 1, -1, 2, -2, 3, -3:     # KiCad may snap to something beside, and the wire misses the pin
        was, hand, api, by = by_hand_and_api(s, sheet, part, (-24 * out[0] + aside * out[1], -24 * out[1] + aside * out[0], 4))
        assert pair not in was[0]
        if abs(by[0] * out[1]) + abs(by[1] * out[0]) < 1e-4:
            break
    else:
        return 'NOT TESTED, no drag went straight'
    for how, (nets, dots) in ('the API', api), ('hand', hand):
        assert pair in nets, f'not connected by {how}'
        assert any(near(p, target) for p in dots), f'no junction there by {how}'


def test_as_by_hand(s, sheet):
    """A drag connects and disconnects the same through the API as by hand."""
    rng = random.Random(int(os.environ.get('SEED', 1)))
    items = [ident for kind, _, ident in draggable(s, sheet) if kind != 'wire']
    dragged = changed = 0
    for _ in range(int(os.environ.get('STEPS', 25))):
        ident, motion = rng.choice(items), (rng.randint(-14, 14), rng.randint(-14, 14), 3)
        if nets := by_hand_and_api(s, sheet, ident, motion):
            was, hand, api = (connected for connected, _ in nets[:3])       # the wires may take other ways
            dragged += 1
            changed += hand != was
            assert hand == api, f'{ident}, {motion}: {len(hand - api)} connections by hand only, {len(api - hand)} by the API only'
    assert dragged
    return f'{dragged} drags, {changed} changed nets'


def test_drop_into_sheet(s, sheet):
    """The person drops a part into a sheet, and then a sheet into another. All keep their references and units, each placement
    its own; where one part gets onto two sheets, the second is left to be annotated. Undo and redo lead back and forth."""
    x, y = free_corner(s, sheet)

    def placed(*names):
        return next(i.path for i in s.sheets() if i.path.path_human_readable.strip('/').split('/')[-len(names):] == list(names))

    def references(ident):
        """{sheet: (reference, unit)} wherever it is"""
        return {i.path.path_human_readable: (p.reference_field.text.text, p.unit.unit)
                for i in s.sheets() for p in s.symbols(i.path) if p.id.value == ident}

    def drop(on, ident, what):
        """Its middle is in a sheet already, so that it drops wherever a small motion ends"""
        before = [s.content(i.path) for i in s.sheets()]
        s.send(editor.FocusOnItems(document=s.document(on), items=[kiid(ident)]))
        time.sleep(1)
        select(s, on, ident)
        play('g', (2, 2, 4), 'Return')
        assert settles(lambda: ident not in s.content(on), True), f'{what} was not dropped into the sheet'
        after = [s.content(i.path) for i in s.sheets()]
        yield
        for key, want in ('ctrl+z', before), ('ctrl+y', after):
            play(key)
            assert settles(lambda: [s.content(i.path) for i in s.sheets()], want), f'{what}: {key}'
            yield

    source = next((p for i in s.sheets() for p in s.symbols(i.path) if p.unit.unit == 2), two_pin(s))

    def new_part(x, y, reference):
        part = copy_of(source, x, y, reference)
        place_fields(part, x, y)
        return part

    for n, name in enumerate(('twice', 'again')):
        new_sheet(s, sheet, name, 'drop-a.kicad_sch', x + 76.2 * n, y, 63.5)
    first, second = placed('twice'), placed('again')
    new_sheet(s, first, 'inner', 'drop-b.kicad_sch', 50.8, 50.8, 63.5)
    made, = s.create(new_part(81.28, 81.28, 'U801'), sheet=first)
    made.reference_field.text.text = 'U802'
    s.update(made, sheet=second)
    part = made.id.value
    want = {i.path_human_readable: (r, source.unit.unit) for i, r in ((first, 'U801'), (second, 'U802'))}
    assert references(part) == want, references(part)

    inside = {path.rstrip('/') + '/inner/': value for path, value in want.items()}
    for now in drop(first, part, 'a part'), :
        for expected in inside, want, inside:
            next(now)
            assert references(part) == expected, (references(part), expected)

    part, = [r.id.value for r in s.create(new_part(x + 30.48, y + 30.48, 'U803'), sheet=sheet)]
    root = sheet.path_human_readable
    one, rest = [i.path_human_readable for i in (first, second)]
    unannotated = re.sub('[0-9]+$', '?', 'U803')
    for expected, _ in zip(({one: ('U803', source.unit.unit), rest: (unannotated, source.unit.unit)},
                            {root: ('U803', source.unit.unit)},
                            {one: ('U803', source.unit.unit), rest: (unannotated, source.unit.unit)}),
                           drop(sheet, part, 'a part for two sheets')):
        assert references(part) == expected, (references(part), expected)

    new_sheet(s, sheet, 'around', 'drop-c.kicad_sch', x + 63.5, y - 12.7, 101.6)
    moved = second.path[-1].value
    parts = [p.id.value for p in s.symbols(placed('again', 'inner'))]
    here = [references(p) for p in parts]
    there = [{path.replace('/again/', '/around/again/'): value for path, value in r.items()} for r in here]
    for expected, _ in zip((there, here, there), drop(sheet, moved, 'a sheet')):
        assert [references(p) for p in parts] == expected, ([references(p) for p in parts], expected)
    return f'unit {source.unit.unit}'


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
    os.environ['BED'] = directory
    failed = 0
    try:
        s = Sch(f'ipc://{directory}/tmp/kicad/api.sock').attach()
        # Before that the drawing takes no keys
        bed('click', NAME, '400', '110', '--window', 'Schematic Editor')
        play('Escape')
        for name, test in [(n, t) for n, t in globals().items()
                           if n.startswith('test_') and callable(t) and os.environ.get('K', '') in n]:
            try:
                print('ok  ', name, test(s, s.sheets()[0].path) or '', flush=True)
            except (ApiError, AssertionError) as error:
                failed += 1
                lines = [f for f in traceback.extract_tb(error.__traceback__)[1:] if 'schedit' in f.filename]
                print('FAIL', name, type(error).__name__, str(error)[:1500] or lines[-1].line,
                      ' '.join(f'{f.name}:{f.lineno}' for f in lines), flush=True)
                with contextlib.suppress(ApiError):
                    s.end(kiid(new_id()), None)     # of a commit that the test left open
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
