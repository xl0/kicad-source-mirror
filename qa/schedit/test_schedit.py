#!/usr/bin/env python3
"""Edits schematics through the API and checks that they end as ones made by hand, with the netlist as intended.

test_schedit.py [-k part of a test's name] project.kicad_pro ...

Works on scratch copies, without a window. Exit status 1 if anything failed."""
import argparse
import itertools
import random
import re
import sys
import time
import traceback

from sch_api import *  # noqa: F403

JUNCTION, LINE = enums.KOT_SCH_JUNCTION, enums.KOT_SCH_LINE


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
    rng = random.Random(1)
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
                assert r.net_changes and s.content(sheet.path) == before, 'a refused drag changed the sheet'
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
            assert b.pins or not sym.definition.items
            for p in b.pins:
                x, y = p.position.x_nm, p.position.y_nm
                f = b.full
                assert f.position.x_nm - 1e5 <= x <= f.position.x_nm + f.size.x_nm + 1e5, (sym.reference_field.text.text, b)
                assert f.position.y_nm - 1e5 <= y <= f.position.y_nm + f.size.y_nm + 1e5, (sym.reference_field.text.text, b)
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


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('-k', default='')
    p.add_argument('project', nargs='+')
    a = p.parse_args()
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
