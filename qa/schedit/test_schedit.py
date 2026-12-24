#!/usr/bin/env python3
"""Edits schematics through the API and checks that they end as ones made by hand, with the netlist as intended.

test_schedit.py [-k part of a test's name] project.kicad_pro ...

Works on scratch copies, without a window. Exit status 1 if anything failed."""
import argparse
import difflib
import itertools
import random
import re
import sys
import time
import traceback

from redraw import redraw
from sch_api import *  # noqa: F403

JUNCTION, LINE = enums.KOT_SCH_JUNCTION, enums.KOT_SCH_LINE
SEED = 1


def free_corner(s, sheet):
    """A place right of everything on the sheet."""
    boxes = [b.full for b in s.bounds(sheet=sheet).values()]
    right = max((b.position.x_nm + b.size.x_nm for b in boxes), default=0)
    return round(right / 2.54e6 + 8) * 2.54, 50.8


def near(p, q):
    return abs(p[0] - q[0]) < 1e-4 and abs(p[1] - q[1]) < 1e-4


def junctions(s, sheet):
    return [at(j.position) for j in s.items(sheet, JUNCTION)]


def two_pin(s, *sheets):
    """A two-pin part, of any sheet without one given."""
    return next((x for sheet in sheets or [i.path for i in s.sheets()] for x in s.symbols(sheet)
                 if len({unpack(i.item).number for i in x.definition.items if i.item.Is(st.SchematicPin.DESCRIPTOR)}) == 2
                 and not x.reference_field.text.text.startswith('#')), None)


def copy_of(symbol, x, y, reference='U900'):
    n = st.SchematicSymbolInstance()
    n.CopyFrom(symbol)
    n.id.value = new_id()
    n.position.x_nm, n.position.y_nm = nm(x), nm(y)
    n.reference_field.text.text = reference
    return n


def fields(symbol):
    return [f for f in (symbol.reference_field, symbol.value_field, symbol.footprint_field, symbol.datasheet_field,
                        symbol.description_field, *symbol.user_fields)]


def place_fields(symbol, x, y):
    for f in fields(symbol):
        f.text.position.x_nm, f.text.position.y_nm = nm(x), nm(y)


def new_sheet(s, on, name, file, x, y, size):
    """A square sheet on the sheet `on`; its path below."""
    n = st.SheetSymbol(id=kiid(new_id()))
    for field, label, text in (n.name_field, 'Sheetname', name), (n.filename_field, 'Sheetfile', file):
        field.name, field.text.text = label, text
    n.position.x_nm, n.position.y_nm, n.size.x_nm, n.size.y_nm = nm(x), nm(y), nm(size), nm(size)
    made, = s.create(n, sheet=on)
    return next(i.path for i in s.sheets() if i.path.path[-1].value == made.id.value)


def test_part_on_sheet_used_twice(s):
    """A created part shows on both uses of the sheet, on the other one to be annotated by the client."""
    root = s.sheets()[0].path
    x, y = free_corner(s, root)
    uses = [new_sheet(s, root, name, 'used-twice.kicad_sch', x + 50.8 * n, y, 25.4) for n, name in enumerate(('one', 'two'))]
    source = next((p for i in s.sheets() for p in s.symbols(i.path) if p.unit.unit == 2), two_pin(s))
    unit = source.unit.unit

    def references(ident):
        return [[(p.reference_field.text.text, p.unit.unit) for p in s.symbols(u) if p.id.value == ident] for u in uses]

    for here, other in (0, 1), (1, 0):
        made, = s.create(copy_of(source, 50.8, 50.8 + 25.4 * here, f'U80{here}'), sheet=uses[here])
        ident, want = made.id.value, [None, None]
        want[here], want[other] = [(f'U80{here}', unit)], [('U?', unit)]
        assert references(ident) == want, (references(ident), want)
        there, = s.by_id(ident, sheet=uses[other])
        there.reference_field.text.text = f'U81{here}'
        s.update(there, sheet=uses[other])
        want[other] = [(f'U81{here}', unit)]
        assert references(ident) == want, (references(ident), want)

    lib = source.lib_id if source.HasField('lib_id') else source.definition.id
    if not lib.library_nickname:
        return f'unit {unit}, not from a library'
    request = sc.PlaceSymbolFromLibrary(header=s.header(uses[0]), lib_id=lib, reference='U820')
    request.position.x_nm = request.position.y_nm = nm(101.6)
    s.send(library.LoadAllLibraries())
    for left in reversed(range(50)):        # it answers before they are loaded
        try:
            placed = unpack(s.send(request).item)
            break
        except ApiError as e:
            if 'not found' not in str(e) or not left:
                raise
            time.sleep(0.2)
    assert references(placed.id.value) == [[('U820', 1)], [('U?', 1)]], references(placed.id.value)
    return f'unit {unit}'


def test_sheet_put_back(s):
    """A sheet that is deleted and put back by the client, as it does without an undo list, has its references below again."""
    root = s.sheets()[0].path
    x, y = free_corner(s, root)
    source = two_pin(s)
    uses = [new_sheet(s, root, name, 'put-back.kicad_sch', x + 50.8 * n, y, 25.4) for n, name in enumerate(('one', 'two'))]
    new_sheet(s, uses[0], 'inner', 'put-back-inner.kicad_sch', 101.6, 50.8, 25.4)
    for n, path in enumerate(i.path for i in s.sheets() if i.path.path_human_readable.startswith(('/one/', '/two/'))):
        ident = s.create(copy_of(source, 50.8, 50.8 + 5.08 * n, f'U8{n}0'), sheet=path)[0].id.value
        for m, i in enumerate(s.sheets()):
            for p in s.symbols(i.path):
                if p.id.value == ident:
                    p.reference_field.text.text = f'U8{n}{m}'
                    s.update(p, sheet=i.path)

    def references():
        return {(i.path.path_human_readable, p.id.value): p.reference_field.text.text for i in s.sheets() for p in s.symbols(i.path)}

    before = references()
    assert sum(path.startswith(('/one/', '/two/')) for path, _ in before) == 8, before
    ident = uses[1].path[-1].value
    sheet, = s.by_id(ident, sheet=root)
    begun = s.begin()
    s.delete(ident, sheet=root)
    s.end(begun, None)
    assert references() == before, 'a dropped commit'
    s.delete(ident, sheet=root)
    assert references() == {k: v for k, v in before.items() if not k[0].startswith('/two/')}
    s.save()
    s.create(sheet, sheet=root)
    after = references()
    assert after == before, [(k[0], v, after.get(k)) for k, v in before.items() if after.get(k) != v]


def test_junctions(s):
    sheet = s.sheets()[0].path
    x, y = free_corner(s, sheet)
    before, pins = len(junctions(s, sheet)), partition(s.pins())
    bar, stub = wire((x, y), (x + 20.32, y)), wire((x + 10.16, y), (x + 10.16, y + 10.16))
    with s.commit():
        s.create(bar, sheet=sheet)
        s.create(stub, sheet=sheet)
    made = junctions(s, sheet)
    assert len(made) == before + 1 and any(near(j, (x + 10.16, y)) for j in made), made
    # Without a commit of the client's
    cross = wire((x + 5.08, y), (x + 5.08, y - 10.16))
    s.create(cross, sheet=sheet)
    assert len(junctions(s, sheet)) == before + 2
    # The one no longer needed goes
    s.delete(cross.id.value)
    assert len(junctions(s, sheet)) == before + 1
    # Two wires that merely cross stay apart
    s.create(wire((x + 2.54, y - 5.08), (x + 2.54, y + 5.08)), sheet=sheet)
    assert len(junctions(s, sheet)) == before + 1
    assert partition(s.pins()) == pins


def test_junction_at_pin(s):
    sheet = s.sheets()[0].path
    x, y = free_corner(s, sheet)
    src = two_pin(s)
    r, = s.create(copy_of(src, x, y), sheet=sheet)
    pin = s.bounds(r.id.value, sheet=sheet)[r.id.value].pins[0]
    px, py = at(pin.position)
    before = len(junctions(s, sheet))
    across = (pin.direction_y, pin.direction_x)
    s.create(wire((px - 5.08 * across[0], py - 5.08 * across[1]), (px + 5.08 * across[0], py + 5.08 * across[1])), sheet=sheet)
    made = junctions(s, sheet)
    assert len(made) == before + 1 and any(near(j, (px, py)) for j in made), (made, px, py)


def test_autoplace(s):
    sheet = s.sheets()[0].path
    x, y = free_corner(s, sheet)
    src = two_pin(s)

    unplaced = copy_of(src, x, y)
    unplaced.fields_autoplaced = False
    place_fields(unplaced, x, y)
    made, = s.create(unplaced, sheet=sheet)
    made, = s.by_id(made.id.value, sheet=sheet)
    ref = at(made.reference_field.text.position)
    assert made.fields_autoplaced and not near(ref, (x, y)), ref
    body = s.bounds(made.id.value, sheet=sheet)[made.id.value]
    assert not s.overlaps(made.id.value, sheet=sheet), s.overlaps(made.id.value, sheet=sheet)
    assert body.fields and body.pins

    # Turned: placed again
    made.transform.orientation = st.SSO_90 if made.transform.orientation in (st.SSO_0, st.SSO_180) else st.SSO_0
    turned, = s.update(made, sheet=sheet)
    assert turned.fields_autoplaced and not near(at(turned.reference_field.text.position), ref)
    assert not s.overlaps(made.id.value, sheet=sheet)

    # Placed by hand: left alone from then on
    hand = (x + 12.7, y - 12.7)
    turned.reference_field.text.position.x_nm, turned.reference_field.text.position.y_nm = nm(hand[0]), nm(hand[1])
    placed, = s.update(turned, sheet=sheet)
    assert not placed.fields_autoplaced and near(at(placed.reference_field.text.position), hand)
    placed.transform.orientation = st.SSO_180
    placed, = s.update(placed, sheet=sheet)
    assert near(at(placed.reference_field.text.position), hand)

    # On request
    asked, = s.autoplace(made.id.value, sheet=sheet)
    assert asked.fields_autoplaced and not near(at(asked.reference_field.text.position), hand)

    # A created one with its fields placed
    n = copy_of(src, x, y + 25.4, 'U901')
    n.fields_autoplaced = False
    place_fields(n, x + 7.62, y + 25.4)
    r, = s.create(n, sheet=sheet)
    assert near(at(r.reference_field.text.position), (x + 7.62, y + 25.4)) and not r.fields_autoplaced

    # In a commit the wires that come after count too
    with s.commit():
        n = copy_of(src, x, y + 50.8, 'U902')
        place_fields(n, x, y + 50.8)
        r, = s.create(n, sheet=sheet)
        fx, fy = at(r.reference_field.text.position)
        s.create(wire((fx - 2.54, fy), (fx + 7.62, fy)), sheet=sheet)
    hits = [o for o in s.overlaps(r.id.value, sheet=sheet) if o.item.value == r.id.value]
    assert not hits, hits


def test_drag(s):
    """Every symbol of every sheet, there and further: nets stay or nothing happens."""
    rng = random.Random(SEED)
    want = partition(s.pins())
    n = refused = changed = 0
    for sheet in s.sheets():
        def slanted():
            lines = s.items(sheet.path, LINE)
            return {w.id.value for w in lines if w.start.x_nm != w.end.x_nm and w.start.y_nm != w.end.y_nm}
        was_slanted = slanted()
        symbols = s.symbols(sheet.path)
        for sym in rng.sample(symbols, min(len(symbols), 30)) + list(s.items(sheet.path, enums.KOT_SCH_SHEET)):
            d = rng.choice([-5.08, -2.54, -1.27, 0, 1.27, 2.54, 5.08]), rng.choice([-5.08, -2.54, 2.54, 5.08])
            before = s.content(sheet.path)
            r = s.move([sym.id.value], *d, sheet=sheet.path)
            n += 1
            if r.status == se.MS_NETS_WOULD_CHANGE:
                refused += 1
                assert r.net_changes
                changes = list(difflib.unified_diff(before.splitlines(), s.content(sheet.path).splitlines(), n=4))
                assert not changes, f'a refused drag of {sym.id.value} by {d} changed the sheet: ' + '\n'.join(changes[:60])
                continue
            assert r.status == se.MS_OK and not r.net_changes
            now, = s.by_id(sym.id.value, sheet=sheet.path)
            was = at(sym.position)
            assert near(at(now.position), (was[0] + d[0], was[1] + d[1])), (was, d, at(now.position))
            if partition(s.pins()) != want:
                changed += 1
                raise AssertionError(f'{sym.id.value} by {d} changed nets')
            assert slanted() <= was_slanted, f'{sym.id.value} by {d} left a slanted wire'
            sym.CopyFrom(now)
    assert refused < n, 'every drag refused'
    return f'{n} drags, {refused} refused'


def refuse(s, sheet, symbol):
    """A drag onto a pin of another net: tried and taken back."""
    before = s.content(sheet)
    bounds = s.bounds(sheet=sheet)
    nets = {n.item.value: n.net for n in s.nets(sheet=sheet)}
    own = [(p.id.value, at(p.position)) for p in bounds[symbol].pins]
    others = [(p.id.value, at(p.position)) for i, b in bounds.items() if i != symbol for p in b.pins]
    for pin, (x, y) in own:
        for other, (ox, oy) in others[:20]:
            if nets.get(pin) != nets.get(other):
                r = s.move([symbol], ox - x, oy - y, sheet=sheet)
                assert r.status == se.MS_NETS_WOULD_CHANGE, (symbol, other, r.status)
                assert s.content(sheet) == before, f'a refused drag of {symbol} onto {other} changed the sheet'
                return True
    return False


def connections(s):
    """The nets as sets of what doesn't change by itself: pins, sheet pins, labels."""
    kinds = LINE, JUNCTION, enums.KOT_SCH_BUS_WIRE_ENTRY, enums.KOT_SCH_BUS_BUS_ENTRY
    drawn = {i.id.value for sheet in s.sheets() for k in kinds for i in s.items(sheet.path, k)}
    nets = {}
    for n in s.nets():
        if n.net and n.item.value not in drawn:
            nets.setdefault(n.net, set()).add(('/'.join(p.value for p in n.path.path), n.item.value))
    return {frozenset(i) for i in nets.values()}


def drawing(s, sheet):
    """Where everything is, whatever the ids of wires."""
    lines = {(w.type, *sorted((at(w.start), at(w.end)))) for w in s.items(sheet, LINE)}
    others = {(i.id.value, at(i.position)) for k in (enums.KOT_SCH_SYMBOL, enums.KOT_SCH_LABEL, enums.KOT_SCH_GLOBAL_LABEL,
                                                    enums.KOT_SCH_HIER_LABEL, enums.KOT_SCH_SHEET) for i in s.items(sheet, k)}
    return lines | others | {('junction', p) for p in junctions(s, sheet)}


def draggable(s, sheet):
    """[(kind, place, id)], in the same order wherever the drawing is the same."""
    found = [('wire', tuple(sorted((at(w.start), at(w.end)))), w.id.value) for w in s.items(sheet, LINE) if w.type != st.SLT_GRAPHIC]
    for name, k in (('symbol', enums.KOT_SCH_SYMBOL), ('label', enums.KOT_SCH_LABEL), ('label', enums.KOT_SCH_GLOBAL_LABEL),
                    ('label', enums.KOT_SCH_HIER_LABEL), ('sheet', enums.KOT_SCH_SHEET)):
        found += [(name, (at(i.position), i.id.value), i.id.value) for i in s.items(sheet, k)]
    return sorted(found)


def test_drag_wires(s):
    """Wires and labels, each in a commit after a refused drag, which must leave no trace."""
    rng = random.Random(SEED)
    want = connections(s)
    n = 0
    for sheet in s.sheets()[:3]:
        symbols = [x.id.value for x in s.symbols(sheet.path) if not x.reference_field.text.text.startswith('#')]
        items = [i for i in draggable(s, sheet.path) if i[0] != 'symbol']
        for kind, _, ident in rng.sample(items, min(len(items), 25)):
            if ident not in s.bounds(sheet=sheet.path):
                continue            # joined to another by one of the drags
            if symbols:
                refuse(s, sheet.path, rng.choice(symbols))
            d = rng.choice(((0, 2.54), (0, -2.54), (2.54, 0), (-2.54, 0)))
            before = s.content(sheet.path)
            try:
                with s.commit():
                    s.move([ident], *d, sheet=sheet.path)
                    raise KeyboardInterrupt
            except KeyboardInterrupt:
                assert s.content(sheet.path) == before, f'a dropped drag of {kind} {ident} by {d} left something'
            with s.commit():
                r = s.move([ident], *d, sheet=sheet.path)
            n += r.status == se.MS_OK
            assert connections(s) == want, f'{kind} {ident} by {d} changed nets, and said {r.status}'
    assert n
    return f'{n} drags'


def test_same_in_commit(s):
    """The same drags alone, and in commits with refused ones before them, end in the same drawing."""
    rng = random.Random(SEED)
    sheet = s.sheets()[0].path
    with server(s.project) as other:
        n = 0
        for _ in range(12):
            items, same = draggable(s, sheet), draggable(other, sheet)
            assert [i[:2] for i in items] == [i[:2] for i in same]
            at_ = rng.randrange(len(items))
            d = rng.choice([-2.54, 0, 2.54]), rng.choice([-5.08, -2.54, 2.54, 5.08])
            symbols = [x.id.value for x in other.symbols(sheet) if not x.reference_field.text.text.startswith('#')]
            refuse(other, sheet, rng.choice(symbols))
            r = s.move([items[at_][2]], *d, sheet=sheet)
            with other.commit():
                r2 = other.move([same[at_][2]], *d, sheet=sheet)
            assert r.status == r2.status, (items[at_], d, r.status, r2.status)
            n += r.status == se.MS_OK
            a, b = drawing(s, sheet), drawing(other, sheet)
            assert a == b, f'{items[at_]} by {d}: alone {a - b}, in a commit {b - a}'
    return f'{n} drags'


def on_free_wire(s, sheet, x, y, kind, by, begins_free):
    """A wire with a free end or two, and something on it, or away from it by the way of the drag.

    Returns the id of what to drag, and where the free ends are to be afterwards."""
    def part(px, py, reference):
        """With a pin there."""
        r, = s.create(copy_of(two_pin(s), px, py - 50.8, reference), sheet=sheet)
        pin = at(s.bounds(r.id.value, sheet=sheet)[r.id.value].pins[0].position)
        s.move([r.id.value], px - pin[0], py - pin[1], sheet=sheet, drag=False)
        return r.id.value

    def away(p):
        return p[0] - by[0], p[1] - by[1]

    free, middle, end = (x, y), (x + 20.32, y), (x + 40.64, y)
    if kind == 'wire dropped on a part':
        part(*middle, 'U911')
        w, = s.create(wire(away(free), away(end)), sheet=sheet)
        return w.id.value, (free, end)
    s.create(wire(free, end) if begins_free else wire(end, free), sheet=sheet)
    if kind == 'part dropped on a wire':
        return part(*away(middle), 'U911'), (free, end)
    part(*end, 'U910')
    if kind == 'label':
        label = st.LocalLabel(id=kiid(new_id()), spin_style=st.SLSS_RIGHT)
        label.text.text = 'ON_A_FREE_WIRE'
        label.position.x_nm, label.position.y_nm = nm(middle[0]), nm(middle[1])
        s.create(label, sheet=sheet)
        return label.id.value, (free,)
    if kind == 'part on a wire':
        s.create(wire(middle, (middle[0], y + 10.16)), sheet=sheet)
        middle = middle[0], y + 10.16
    return part(*middle, 'U911'), (free,)


def check_free_end(s, sheet, kind, there, by, x, y, begins_free=False):
    """A drag leaves the free end of a wire where it is, or takes it along with the wire.

    See https://gitlab.com/kicad/code/kicad/-/work_items/25373"""
    case = f'{kind}, {there}, by {by}, free end first: {begins_free}'
    ident, free = on_free_wire(s, sheet, x, y, kind, by, begins_free)
    want = connections(s)
    with s.commit() if there == 'commit' else contextlib.nullcontext():
        r = s.move([ident], *by, sheet=sheet, allow_net_changes='dropped' in kind)
    assert 'dropped' in kind or connections(s) == want, f'{case}: nets changed'
    assert 'dropped' not in kind or r.status == se.MS_OK, f'{case}: {r}'
    ends = {p for w in s.items(sheet, LINE) for p in (at(w.start), at(w.end))}
    assert all(any(near(f, p) for p in ends) for f in free), f'{case}: a free end is gone'
    s.delete(*[w.id.value for w in s.items(sheet, LINE) if at(w.start)[0] >= x - 1 and at(w.end)[0] >= x - 1],
             *[i.id.value for i in s.symbols(sheet) if i.reference_field.text.text in ('U910', 'U911')],
             *[i.id.value for i in s.items(sheet, enums.KOT_SCH_LABEL) if i.text.text == 'ON_A_FREE_WIRE'], sheet=sheet)


FREE_ENDS = 'label', 'part', 'part on a wire', 'part dropped on a wire', 'wire dropped on a part'


def test_free_end(s):
    wrong = []
    for sheet in (s.sheets()[0].path, s.sheets()[-1].path):
        x, y = free_corner(s, sheet)
        for kind, by, (there, begins_free) in itertools.product(FREE_ENDS, ((0, 5.08), (0, -5.08), (2.54, 0), (-5.08, 0)),
                                                                (('alone', True), ('commit', False))):
            if 'dropped' in kind:
                if not by[1]:
                    continue        # along the wire: on it already
                by = by[0], 3 * by[1]       # from farther away than the part's other pin
            try:
                check_free_end(s, sheet, kind, there, by, x, y + 101.6, begins_free)
            except AssertionError as error:
                wrong.append(str(error))
                x += 101.6      # away from what is left
    assert not wrong, '\n'.join(wrong)


def test_free_end_beyond_pin(s):
    """As in a file from elsewhere: a wire that runs over a pin without a junction keeps its free end, too, when the part at
    its other end is dragged."""
    sheet = s.sheets()[0].path
    x, y = free_corner(s, sheet)

    def part(px, reference):
        r, = s.create(copy_of(two_pin(s), px, y, reference), sheet=sheet)
        pin = at(s.bounds(r.id.value, sheet=sheet)[r.id.value].pins[0].position)
        s.move([r.id.value], px - pin[0], y - pin[1], sheet=sheet, drag=False)
        return r.id.value

    part(x + 20.32, 'U912')
    dragged = part(x + 40.64, 'U911')
    s.save()
    with open(s.path) as f:
        text = f.read()
    ident = new_id()
    with open(s.path, 'w') as f:
        f.write(text.replace('\t(symbol\n', f'\t(wire (pts (xy {x:g} {y:g}) (xy {x + 40.64:g} {y:g})) (stroke (width 0) '
                             f'(type solid)) (uuid "{ident}"))\n\t(symbol\n', 1))
    s.send(editor.RevertDocument(document=s.doc))
    assert ident in s.content(sheet)
    r = s.move([dragged], 0, 5.08, sheet=sheet, allow_net_changes=True)
    assert r.status == se.MS_OK
    assert any(near((x, y), at(p)) for w in s.items(sheet, LINE) for p in (w.start, w.end)), 'the free end is gone'


def test_junction_taken_away(s):
    """A junction that was deleted stays away when a wire there is sent back where it was."""
    sheet = s.sheets()[0].path
    x, y = free_corner(s, sheet)
    stub = wire((x + 10.16, y), (x + 10.16, y + 10.16))
    s.create(wire((x, y), (x + 20.32, y)), stub, sheet=sheet)
    j, = [j for j in s.items(sheet, JUNCTION) if near(at(j.position), (x + 10.16, y))]
    s.delete(j.id.value, sheet=sheet)
    count = len(junctions(s, sheet))
    now, = s.by_id(stub.id.value, sheet=sheet)
    now.stroke.width.value_nm = nm(0.3)
    with s.commit():
        s.update(now, sheet=sheet)
        s.create(wire((x, y + 40.64), (x + 20.32, y + 40.64)), sheet=sheet)
    assert len(junctions(s, sheet)) == count
    # Moved, it is a new meeting of wires
    now.start.y_nm = now.end.y_nm
    now.end.y_nm = nm(y)
    now.start.x_nm = now.end.x_nm = nm(x + 5.08)
    s.update(now, sheet=sheet)
    assert len(junctions(s, sheet)) == count + 1


def test_connect(s):
    """Parts beside the drawing: round what is in the way, together, not twice, and not at any price."""
    sheet = s.sheets()[0].path
    x, y = free_corner(s, sheet)
    src = two_pin(s)
    want = partition(s.pins())

    def part(dx, dy, ref):
        n = copy_of(src, x + dx, y + dy, ref)
        n.transform.orientation = st.SSO_0
        place_fields(n, x + dx, y + dy)
        r, = s.create(n, sheet=sheet)
        return r.id.value, s.bounds(r.id.value, sheet=sheet)[r.id.value].pins

    (a, ap), (_, _), (c, cp), (_, dp), (_, ep) = [part(dx, dy, f'U90{n}') for n, (dx, dy) in enumerate(
        ((0, 0), (25.4, 0), (50.8, 0), (25.4, 25.4), (50.8, 25.4)))]
    before = s.content(sheet)
    pairs = [(ap[0].id.value, cp[1].id.value), (ap[1].id.value, dp[0].id.value), (cp[0].id.value, ep[1].id.value),
             (dp[1].id.value, ep[0].id.value)]

    def path(result):
        points = [at(p) for p in result.path]
        assert all((p[0] == q[0]) != (p[1] == q[1]) for p, q in zip(points, points[1:])), points
        return tuple(points)

    # In any order the same
    drawn = []
    for order in (pairs, pairs[::-1], pairs[2:] + pairs[:2]):
        try:
            with s.commit():
                r = s.connect(*order, sheet=sheet)
                assert all(p.status == se.CS_OK for p in r.pairs), r.pairs
                assert r.created_items
                drawn.append({pair: path(p) for pair, p in zip(order, r.pairs)})
                raise KeyboardInterrupt
        except KeyboardInterrupt:
            assert s.content(sheet) == before, 'a dropped commit left something'
    assert drawn[0] == drawn[1] == drawn[2], drawn

    r = s.connect(*pairs, sheet=sheet)
    nets = {n.item.value: n.net for n in s.nets(sheet=sheet)}
    for i, j in pairs:
        assert nets[i] == nets[j], (i, j)
    assert len({nets[i] for i, _ in pairs}) == len(pairs), 'pairs joined'
    now = partition(s.pins())
    assert {n for n in now if not any(p[1].startswith('U90') for p in n)} == \
        {n for n in want if not any(p[1].startswith('U90') for p in n)}, 'other nets changed'
    assert all(p.status == se.CS_ALREADY_CONNECTED for p in s.connect(*pairs, sheet=sheet).pairs)

    # Too far
    far, fp = part(0, 400, 'U908')
    drawing = s.content(sheet)
    r = s.connect((ap[0].id.value, fp[0].id.value), sheet=sheet).pairs[0]
    assert r.status == se.CS_USE_LABELS and r.message and not r.path, r
    assert s.content(sheet) == drawing
    for bad in ((ap[0].id.value, a), (ap[0].id.value, new_id()), (ap[0].id.value, ap[0].id.value)):
        try:
            s.connect((ap[0].id.value, fp[0].id.value), bad, sheet=sheet)
            raise AssertionError(f'accepted {bad}')
        except ApiError as e:
            assert 'BAD_REQUEST' in str(e), e
    assert s.content(sheet) == drawing


def test_connect_pin_in_body(s):
    """Of a symbol whose graphics reach past the end of a pin, as the arrows of an LED: a wire leaves it outwards."""
    def in_body(p, body):
        (x, y), (x0, y0) = at(p.position), at(body.position)
        return x0 + .25 < x < x0 + body.size.x_nm / 1e6 - .25 and y0 + .25 < y < y0 + body.size.y_nm / 1e6 - .25

    for sheet in (i.path for i in s.sheets()):
        symbols = {i.id.value: i for i in s.symbols(sheet)}
        found = [symbols[b.id.value] for b in s.bounds(sheet=sheet).values()
                 if b.id.value in symbols and any(in_body(p, b.body) and not p.hidden for p in b.pins)]
        if found:
            break
    else:
        return 'has no such symbol'
    sheet = s.sheets()[0].path
    x, y = free_corner(s, sheet)
    ends = [r.id.value for i in range(2) for r in s.create(copy_of(two_pin(s), x + 38.1 * i, y, f'U90{i}'), sheet=sheet)]
    ends = [s.bounds(e, sheet=sheet)[e].pins[0].id.value for e in ends]
    for angle, mirrored in itertools.product(ANGLES, (False, True)):
        n = copy_of(found[0], x + 17.78, y + 20.32, 'U905')
        n.transform.orientation, n.transform.mirror_x = ANGLES[angle], mirrored
        r, = s.create(n, sheet=sheet)
        bounds = s.bounds(r.id.value, sheet=sheet)[r.id.value]
        assert any(in_body(p, bounds.body) for p in bounds.pins), (angle, mirrored)
        for p in bounds.pins:
            for end in ends:
                begun = s.begin()
                done = s.connect((p.id.value, end), sheet=sheet).pairs[0]
                s.end(begun, None)
                assert done.status == se.CS_OK, (angle, mirrored, p.number, done)
                (ax, ay), (bx, by) = [at(q) for q in done.path[:2]]
                if in_body(p, bounds.body):
                    assert (bx - ax) * p.direction_x + (by - ay) * p.direction_y > 0, (angle, mirrored, p, done)
        s.delete(r.id.value, sheet=sheet)
    return found[0].definition.id.entry_name


def test_redraw(s):
    """Every sheet's wires, drawn again: what is connected was connected before, and most is."""
    want = partition(s.pins())
    asked = drawn = 0
    seen = set()
    for sheet in s.sheets():
        key = frozenset(x.id.value for x in s.symbols(sheet.path))
        if key in seen:
            continue
        seen.add(key)
        pairs, results = redraw(s, sheet.path)
        assert se.CS_NETS_WOULD_CHANGE not in [r.status for r in results], [r.message for r in results if r.message][:3]
        asked += len(pairs)
        drawn += sum(r.status in (se.CS_OK, se.CS_ALREADY_CONNECTED) for r in results)
    now = partition(s.pins())
    assert all(any(n <= w for w in want) for n in now), 'joined others'
    assert drawn < asked or now == want
    return f'{drawn} of {asked} pairs'


def test_drag_in_commit(s):
    sheet = s.sheets()[-1].path
    before, want = s.content(sheet), partition(s.pins())
    sym = two_pin(s, sheet) or s.symbols(sheet)[0]
    try:
        with s.commit():
            for d in ((2.54, 0), (0, 2.54), (2.54, 2.54)):
                s.move([sym.id.value], *d, sheet=sheet)
            raise KeyboardInterrupt
    except KeyboardInterrupt:
        pass
    assert s.content(sheet) == before, 'a dropped commit left something'
    with s.commit():
        n, = s.create(copy_of(sym, *free_corner(s, sheet)), sheet=sheet)
        r = s.move([n.id.value], 2.54, 2.54, sheet=sheet)          # created just now
        assert r.status == se.MS_OK and len(r.updated_items) == 1, r
        s.move([sym.id.value], 2.54, 0, sheet=sheet)
        s.delete(n.id.value)
    assert partition(s.pins()) == want
    assert not [x for x in s.symbols(sheet) if x.id.value == n.id.value]


def test_move(s):
    """Alone: its wires stay."""
    sheet = s.sheets()[-1].path
    nets = {}
    for n in s.nets(sheet=sheet):
        nets.setdefault(n.net, set()).add(n.item.value)
    wires = {w.id.value for w in s.items(sheet, LINE)}
    sym = next(x for x in s.symbols(sheet) if any(nets.get(n.net, set()) & wires for n in s.nets(x.id.value, sheet=sheet)))
    x, y = free_corner(s, sheet)
    dx, dy = x + 50.8 - at(sym.position)[0], 0
    dx = round(dx / 1.27) * 1.27
    r = s.move([sym.id.value], dx, dy, sheet=sheet, drag=False)
    assert r.status == se.MS_OK and r.net_changes, r
    assert not r.created_items
    refused = None
    try:
        s.move([new_id()], 1, 1, sheet=sheet)
    except ApiError as e:
        refused = str(e)
    assert refused and 'BAD_REQUEST' in refused, refused


def test_bounds(s):
    for sheet in s.sheets():
        bounds = s.bounds(sheet=sheet.path)
        for sym in s.symbols(sheet.path):
            b = bounds[sym.id.value]
            drawn = [i for i in sym.definition.items if i.item.type_url.endswith('.SchematicPin')
                     and i.unit.unit in (0, sym.unit.unit) and i.body_style.style in (0, sym.body_style.style or 1)]
            assert len(b.pins) == len(drawn), (sym.reference_field.text.text, len(b.pins), len(drawn))
            for p in b.pins:
                x, y = p.position.x_nm, p.position.y_nm
                f = b.full
                assert p.hidden or (f.position.x_nm - 1e5 <= x <= f.position.x_nm + f.size.x_nm + 1e5
                                    and f.position.y_nm - 1e5 <= y <= f.position.y_nm + f.size.y_nm + 1e5), (at(p.position), b)
                assert abs(p.direction_x) + abs(p.direction_y) == 1
        common = s.send(editor.GetBoundingBox(header=s.header(sheet.path), items=[kiid(i) for i in bounds],
                                              mode=editor.BBM_ITEM_AND_CHILD_TEXT))
        assert len(common.boxes) == len(bounds)
    return f'{sum(len(s.overlaps(sheet=x.path)) for x in s.sheets())} overlaps'


def test_overlaps(s):
    sheet = s.sheets()[0].path
    x, y = free_corner(s, sheet)
    src = two_pin(s)
    n = copy_of(src, x, y)
    n.fields_autoplaced = False
    n.reference_field.visible = n.value_field.visible = True
    n.value_field.text.text = 'VALUE'
    n.value_field.text.attributes.CopyFrom(n.reference_field.text.attributes)
    place_fields(n, x + 7.62, y)
    r, = s.create(n, sheet=sheet)
    ident = r.id.value
    box = next(f.box for f in s.bounds(ident, sheet=sheet)[ident].fields if f.name == 'Reference')
    cx, cy = (box.position.x_nm + box.size.x_nm / 2) / 1e6, (box.position.y_nm + box.size.y_nm / 2) / 1e6
    texts = {(o.field, o.other_field) for o in s.overlaps(ident, sheet=sheet) if o.other_text}
    assert ('Reference', 'Value') in texts or ('Value', 'Reference') in texts, texts
    w = wire((cx - 2.54, cy), (cx + 7.62, cy))
    s.create(w, sheet=sheet)
    lines = [o for o in s.overlaps(ident, sheet=sheet) if o.other_item.value == w.id.value]
    assert any(o.field == 'Reference' and not o.other_text for o in lines), lines
    # Beside the short line of a text is room, on the long one isn't
    def text(content, x, y):
        t = st.SchematicText()
        t.id.value = new_id()
        t.text.CopyFrom(n.reference_field.text)
        t.text.attributes.angle.value_degrees = 0
        t.text.attributes.horizontal_alignment, t.text.attributes.vertical_alignment = enums.HA_LEFT, enums.VA_TOP
        t.text.text, t.text.position.x_nm, t.text.position.y_nm = content, nm(x), nm(y)
        return t
    long, on, beside = (text('(a long line, 30 characters)\nij', x, y + 25.4), text('on', x + 20.32, y + 25.4),
                        text('beside', x + 10.16, y + 27.6))
    s.create(long, on, beside, sheet=sheet)
    pairs = {(o.text, o.other_text) for o in s.overlaps(long.id.value, sheet=sheet)}
    assert {frozenset(p) for p in pairs} == {frozenset((long.text.text, 'on'))}, pairs


def test_nets(s):
    listed = s.netlist()
    got = {('/'.join(p.value for p in n.path.path), n.item.value): n for n in s.nets()}
    for key, net in listed.items():
        if key in got:
            assert got[key].net == net, (key, net, got[key])
    unlisted = {k: n.net for k, n in got.items() if k not in listed and n.net and not n.is_bus}
    assert not unlisted, list(unlisted.items())[:5]
    pins = {k for k in listed if k in got}
    assert len(pins) > len(listed) / 2
    # The reverse
    name = max(set(listed.values()), key=list(listed.values()).count)
    assert s.netlist(name) == {k: v for k, v in listed.items() if v == name}
    assert s.netlist('no such net') == {}
    # A symbol stands for its pins, on every sheet that has it
    sheet = s.sheets()[-1].path
    sym = s.symbols(sheet)[0]
    some = s.nets(sym.id.value)
    assert some and {n.path.path[-1].value for n in s.nets(sym.id.value, sheet=sheet)} == {sheet.path[-1].value}


TURN = {0: lambda x, y: (x, y), 90: lambda x, y: (y, -x), 180: lambda x, y: (-x, -y), 270: lambda x, y: (-y, x)}


def test_orientations(s):
    """All turns and mirrors, created and updated: read back as the same transform, pins where they are drawn."""
    sheet = s.sheets()[0].path
    angle = {v: k for k, v in ANGLES.items()}

    def apply(t, p):
        x, y = TURN[angle[t.orientation]](*p)
        return (-x if t.mirror_y else x), (-y if t.mirror_x else y)

    src = max((x for i in s.sheets() for x in s.symbols(i.path)), key=lambda x: len(x.definition.items) if len(x.definition.items) < 60 else 0)
    x, y = free_corner(s, sheet)
    x += 50.8
    flat = copy_of(src, x, y)
    flat.transform.CopyFrom(st.SchematicSymbolTransform(orientation=st.SSO_0))
    r, = s.create(flat, sheet=sheet)
    base_pins = {p.number: (at(p.position)[0] - x, at(p.position)[1] - y) for p in s.bounds(r.id.value, sheet=sheet)[r.id.value].pins}
    s.delete(r.id.value)
    for update, a, mx, my in itertools.product((False, True), ANGLES, (False, True), (False, True)):
        want = st.SchematicSymbolTransform(orientation=ANGLES[a], mirror_x=mx, mirror_y=my)
        n = copy_of(src, x, y)
        n.transform.CopyFrom(want if not update else flat.transform)
        r, = s.create(n, sheet=sheet)
        if update:
            r.transform.CopyFrom(want)
            r, = s.update(r, sheet=sheet)
        r, = s.by_id(r.id.value, sheet=sheet)
        for p in s.bounds(r.id.value, sheet=sheet)[r.id.value].pins:
            local = base_pins[p.number]
            here = at(p.position)[0] - x, at(p.position)[1] - y
            assert near(apply(r.transform, local), here), ('read back', update, a, mx, my, p.number, here, r.transform)
            assert near(apply(want, local), here), ('asked for', update, a, mx, my, p.number, here)
        again, = s.update(r, sheet=sheet)
        assert again.transform == r.transform
        s.delete(r.id.value)


def test_orientation_from_file(s):
    """A file may have any of the ways to write a transform, KiCad itself writes some of them only."""
    sheet = s.sheets()[0].path
    x, y = free_corner(s, sheet)
    src = two_pin(s)
    n = copy_of(src, x, y)
    n.transform.CopyFrom(st.SchematicSymbolTransform(orientation=st.SSO_0, mirror_y=True))
    r, = s.create(n, sheet=sheet)

    def pins():
        return {p.number: at(p.position) for p in s.bounds(r.id.value, sheet=sheet)[r.id.value].pins}

    want = pins()
    s.save()
    with open(s.path) as f:
        text = f.read()
    found = re.search(rf'\(at {x:g} {y:g} (\d+)\)\s*\(mirror (.)\)', text)
    assert found, 'the symbol is not in the file'
    turned, axis = (int(found[1]) + 180) % 360, {'x': 'y', 'y': 'x'}[found[2]]
    with open(s.path, 'w') as f:
        f.write(text.replace(found[0], f'(at {x:g} {y:g} {turned}) (mirror {axis})'))
    s.send(editor.RevertDocument(document=s.doc))
    assert pins() == want
    read, = s.by_id(r.id.value, sheet=sheet)
    s.update(read, sheet=sheet)
    assert pins() == want


def ended(s, sheet, begun):
    """How somebody else's edit has ended the commit: 'dropped', or 'stayed' if what was applied has. And what the client
    is told, which is the same at every request until it ends the commit itself."""
    def told(request):
        try:
            request()
        except ApiError as error:
            return re.sub(r'^\w+: \w+ (kiapi\S+ failed: )?', '', str(error))
        raise AssertionError('a request of an ended commit goes in')

    said = {told(request) for request in (lambda: s.create(wire((0, 0), (2.54, 0)), sheet=sheet),
                                          lambda: s.delete(new_id(), sheet=sheet),
                                          lambda: s.autoplace(sheet=sheet),
                                          lambda: s.move([s.symbols(sheet)[0].id.value], 0, 2.54, sheet=sheet),
                                          lambda: s.end(begun))}
    assert len(said) == 1, said
    text, = said
    if 'nothing of it is in the document' in text:
        return 'dropped', text
    assert 'the rest was dropped' in text, text
    return 'stayed', text


def set_value(client, sheet, ident, text):
    part, = client.by_id(ident, sheet=sheet)
    part.value_field.text.text = text
    client.update(part, sheet=sheet)


def test_two_clients(s):
    """A client takes an item that another's open commit has changed: the other's commit ends there, and that client is told.
    Commits about other items go on."""
    other = Sch(s.socket, 'another').attach()
    for sheet in (i.path for i in s.sheets()):
        parts = [i.id.value for i in s.symbols(sheet) if not i.reference_field.text.text.startswith('#')]
        if len(parts) > 2:
            break
    else:
        return 'has no sheet with three parts'

    def values():
        return [i.value_field.text.text for p in parts[:3] for i in s.by_id(p, sheet=sheet)]

    first, staged = s.begin(), wire((2.54, 2.54), (5.08, 2.54))        # not applied
    set_value(s, sheet, parts[0], 'ONE')
    s.move([parts[2]], 0, 2.54, sheet=sheet)
    s.create(staged, sheet=sheet)
    second = other.begin()
    set_value(other, sheet, parts[1], 'TWO')
    set_value(other, sheet, parts[0], 'THREE')
    how, text = ended(s, sheet, first)
    assert how == 'stayed' and staged.id.value not in s.content(sheet), text
    assert values()[:2] == ['THREE', 'TWO']

    third = s.begin()
    set_value(s, sheet, parts[2], 'FOUR')
    other.end(second, None)
    assert values() == ['ONE', values()[1], 'FOUR'] and values()[1] != 'TWO'
    s.end(third)
    assert values()[2] == 'FOUR'
    s.move([parts[2]], 0, -2.54, sheet=sheet)


def test_connections(s):
    """Two programs of one name, each with a connection: none edits in the commit of the other or ends it, and each is told
    of the end of its own only."""
    same, other = Sch(s.socket, s.name).attach(), Sch(s.socket, 'another').attach()
    sheet = s.sheets()[0].path
    parts = [i.id.value for i in s.symbols(sheet) if not i.reference_field.text.text.startswith('#')][:2]
    x, y = free_corner(s, sheet)

    def refused(client, begun):
        before = s.content(sheet)
        for request in (lambda: client.create(wire((x, y), (x + 5.08, y)), sheet=sheet),
                        lambda: client.delete(parts[1], sheet=sheet),
                        lambda: client.update(*client.by_id(parts[1], sheet=sheet), sheet=sheet),
                        lambda: client.move([parts[1]], 2.54, 0, sheet=sheet),
                        lambda: client.autoplace(parts[1], sheet=sheet),
                        lambda: client.end(begun), lambda: client.end(begun, None), client.begin):
            try:
                request()
            except ApiError as error:
                assert 'over another connection' in str(error) or 'already has a commit' in str(error), error
            else:
                raise AssertionError('another connection has changed something')
        assert s.content(sheet) == before

    begun = s.begin()
    set_value(s, sheet, parts[0], 'V1')
    refused(same, begun)
    set_value(s, sheet, parts[0], 'V2')
    s.end(begun)
    made = s.content(sheet)

    # The commit of the one is ended, and the other begins while the one doesn't know yet
    begun = s.begin()
    set_value(s, sheet, parts[0], 'V3')
    set_value(other, sheet, parts[0], 'V4')
    second = same.begin()
    set_value(same, sheet, parts[1], 'V5')
    how, text = ended(s, sheet, begun)
    assert how == 'stayed', text
    refused(s, second)
    same.end(second)
    set_value(s, sheet, parts[1], 'V6')
    assert s.content(sheet) != made

    # Nothing is left of a connection that is gone
    before = s.content(sheet)
    same.begin()
    set_value(same, sheet, parts[1], 'V7')
    same.conn.close()
    for _ in range(50):
        if s.content(sheet) == before:
            break
        time.sleep(0.1)
    assert s.content(sheet) == before, 'the commit of a closed connection is still there'
    s.end(s.begin(), None)


def test_end_as_told(s):
    """What is said of the nets inside a commit holds after it, whatever its end joins and cleans up."""
    sheet = s.sheets()[0].path
    x, y = free_corner(s, sheet)
    part, _ = (i.id.value for i in s.create(copy_of(two_pin(s), x, y + 50.8), copy_of(two_pin(s), x + 25.4, y + 50.8, 'U901'),
                                            sheet=sheet))
    labels = []
    for name, place in ('ACROSS', (x, y)), ('UP', (x + 10.16, y - 10.16)):
        label = st.LocalLabel(id=kiid(new_id()), spin_style=st.SLSS_RIGHT)
        label.position.x_nm, label.position.y_nm = nm(place[0]), nm(place[1])
        label.text.text = name
        labels.append(label)
    lines = [((x, y), (x + 20.32, y)), ((x + 10.16, y - 10.16), (x + 10.16, y)), ((x + 10.16, y - 5.08), (x + 10.16, y + 10.16))]
    results = set()
    for order in itertools.permutations(lines):
        begun = s.begin()
        for line in order:
            s.create(wire(*line), sheet=sheet)
        s.create(*labels, sheet=sheet)
        s.move([part], 0, 2.54, sheet=sheet)
        inside, drawn = connections(s), drawing(s, sheet)
        s.end(begun)
        assert connections(s) == inside, f'{order}: the end of the commit has changed nets'
        assert drawing(s, sheet) == drawn
        here = {l.id.value for l in labels}
        results.add(any({i for _, i in net} >= here for net in inside))
        s.delete(*here, *[w.id.value for w in s.items(sheet, LINE) if at(w.start)[0] >= x], sheet=sheet)
    return f'joined: {results}'


def main():
    global SEED
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('-k', default='')
    p.add_argument('--seed', type=int, default=SEED, help='for what is dragged and where to')
    p.add_argument('project', nargs='+')
    a = p.parse_args()
    SEED = a.seed
    failed = 0
    for project_file in a.project:
        for name, test in [(n, t) for n, t in globals().items() if n.startswith('test_') and a.k in n]:
            t0 = time.time()
            try:
                with server(project_file) as s:
                    note = test(s)
                print('ok  ', end=' ')
            except Exception:
                failed += 1
                note = '\n'.join(traceback.format_exc().rstrip().splitlines()[-12:])
                print('FAIL', end=' ')
            print(f'{project_file.split("/")[-1]} {name} {time.time() - t0:.1f}s {note or ""}', flush=True)
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
