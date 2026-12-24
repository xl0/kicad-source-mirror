#!/usr/bin/python3
"""A person changes what is not a plain item of the shown sheet: page numbers, names of sheets, wires in a group. No client is
connected. Each change must be in the saved file, and gone from it after undo. test_alone.py [-k part of a name] [--shots DIR]

It works on pic_programmer of the demos, at places counted from its sheet as a window of 1920x1080 shows it. Those of a dialog or
a menu go by the bed's fonts: after a change to these look at --shots, with a picture before and after each step."""
import argparse
import difflib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

TREE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, f'{os.path.dirname(TREE)}/agent-loop')
import bed as beds  # noqa: E402

NAME = os.environ.get('NAME', 'schedit-alone')
WIRE = '482372f8-c547-45a9-bcbf-67458e79dd51'  # from 148.59 to 177.8 mm, at 73.66
EDITOR = 'Schematic Editor'


def project(directory):
    """The demo with a wire in a group."""
    shutil.copytree(f'{TREE}/demos/pic_programmer', directory)
    path = f'{directory}/pic_programmer.kicad_sch'
    with open(path) as f:
        text = f.read()
    group = f'(group "" (uuid "00000000-0000-4000-8000-000000000001") (members "{WIRE}"))\n\t(sheet_instances'
    assert text.count('(sheet_instances') == 1 and WIRE in text
    with open(path, 'w') as f:
        f.write(text.replace('(sheet_instances', group))
    return f'{directory}/pic_programmer.kicad_pro'

# What the fix of https://gitlab.com/kicad/code/kicad/-/issues/17241 cures: known where the tree does not have it yet
KNOWN = {'page_number_of_the_shown', 'page_number_of_the_top_in_the_hierarchy'}
with open(f'{TREE}/eeschema/tools/sch_edit_tool.cpp') as source:
    if 'Top-level sheets are on the screen of the virtual root' in source.read():
        KNOWN = set()


class Person:
    def __init__(self, bed, files, shots):
        self.bed, self.files, self.shots, self.count = bed, files, shots, 0

    def at(self, x, y, button=1, double=False):
        """Clicks at a place on the sheet, in mm."""
        self.bed.click(round(478 + 4.276 * x), round(101 + 4.276 * y), button=button, double=double)
        time.sleep(0.5)

    def click(self, x, y, **how):
        self.bed.click(x, y, **how)
        time.sleep(0.7)

    def keys(self, *keys):
        for key in keys:
            self.bed.key(key)
            time.sleep(0.4)

    def enter(self, text):
        """In place of what the field holds."""
        self.keys('ctrl+a')
        self.bed.type(text)
        time.sleep(0.3)

    def shot(self, name):
        if self.shots:
            self.count += 1
            self.bed.shot(f'{self.shots}/{self.count:02d}-{name}.png')

    def saved(self):
        self.bed.focus(EDITOR)
        self.keys('ctrl+s')
        time.sleep(1.5)
        out = {}
        for name in 'pic_programmer.kicad_sch', 'pic_sockets.kicad_sch', 'pic_programmer.kicad_pro':
            with open(f'{self.files}/{name}') as f:
                out[name] = f.read()
        return out

    def alive(self):
        return any(EDITOR in title for title, *_ in self.bed.windows())


def page_number_of_the_shown(p):
    p.click(56, 31)
    p.click(147, 467)
    p.shot('dialog')
    p.enter('71')
    p.keys('Return')
    return r'\(page "71"\)'


def page_number_of_the_selected(p):
    p.at(251.46, 95.25)
    p.click(56, 31)
    p.click(147, 467)
    p.shot('dialog')
    p.enter('72')
    p.keys('Return')
    return r'\(page "72"\)'


def break_a_grouped_wire(p):
    """In two, both in the group"""
    p.at(165.1, 73.66, double=True)     # enters the group
    p.at(165.1, 73.66)
    p.at(165.1, 73.66, button=3)
    p.shot('menu')
    p.click(1233, 627)
    p.at(165.1, 80.01)      # the break goes there, or the halves would be joined again
    p.shot('broken')
    p.keys('Escape', 'Escape')
    return r'\(group\b[^)]*\)\s*\(members "[^"]+" "[^"]+"'


def sheet_properties(p):
    p.at(251.46, 95.25)
    p.keys('e')
    time.sleep(1)
    p.click(648, 545)
    p.enter('73')
    p.click(778, 376, double=True)
    p.enter('renamed')
    p.keys('Return')
    p.shot('dialog')
    p.click(1340, 766)
    return r'"Sheetname" "renamed"[^$]*\(page "73"\)'


def page_settings(p):
    p.click(18, 31)
    p.click(80, 278)
    time.sleep(1)
    p.click(1034, 396)
    p.enter('R77')
    p.shot('dialog')
    p.click(1354, 874)
    return r'\(rev "R77"\)'


def name_in_the_hierarchy(p):
    p.click(112, 524, button=3)
    p.click(172, 569)
    p.enter('renamed')
    p.shot('edit')
    p.keys('Return')
    return '"Sheetname" "renamed"'


def name_of_the_top_in_the_hierarchy(p):
    p.click(112, 501, button=3)
    p.click(172, 546)
    p.enter('renamed')
    p.shot('edit')
    p.keys('Return')
    return '"name": "renamed"'


def page_number_in_the_hierarchy(p):
    p.click(112, 524, button=3)
    p.click(172, 542)
    p.shot('dialog')
    p.enter('74')
    p.keys('Return')
    return r'\(page "74"\)'


def page_number_of_the_top_in_the_hierarchy(p):
    p.click(112, 501, button=3)
    p.click(172, 519)
    p.shot('dialog')
    p.enter('75')
    p.keys('Return')
    return r'\(page "75"\)'


CHANGES = (page_number_of_the_shown, page_number_of_the_selected, break_a_grouped_wire, sheet_properties, page_settings,
           name_in_the_hierarchy, name_of_the_top_in_the_hierarchy, page_number_in_the_hierarchy,
           page_number_of_the_top_in_the_hierarchy)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('-k', default='')
    p.add_argument('--shots')
    a = p.parse_args()
    if a.shots:
        os.makedirs(a.shots, exist_ok=True)
    failed = 0
    with tempfile.TemporaryDirectory(prefix='alone-') as d:
        source = project(f'{d}/pic_programmer')
        for change in [c for c in CHANGES if a.k in c.__name__]:
            out = subprocess.run([sys.executable, beds.__file__, 'up', source, '--name', NAME], check=True, capture_output=True,
                                 text=True).stdout
            directory = os.path.dirname(re.search(r'/\S+/files/\S+\.kicad_pro', out).group())
            bed = beds.Bed(NAME)
            person = Person(bed, directory, a.shots)
            try:
                time.sleep(5)       # until the board is there, too, and the drawing takes keys
                bed.click(400, 110, EDITOR)
                person.keys('Escape')
                before = person.saved()
                assert '(group' in before['pic_programmer.kicad_sch'], 'the group was not read'
                person.shot(f'{change.__name__}-before')
                want = change(person)
                time.sleep(1)
                person.shot(f'{change.__name__}-after')
                assert person.alive(), 'KiCad is gone'
                after = person.saved()
                assert person.alive(), 'KiCad is gone after saving'
                assert not any(re.search(want, text) for text in before.values())
                assert any(re.search(want, text) for text in after.values()), f'{want} is not in the files'
                person.click(247, 63)       # not Ctrl+Z, which goes where the focus is
                undone = person.saved()
                person.shot(f'{change.__name__}-undone')
                assert person.alive(), 'KiCad is gone after undo'
                differ = [line for n in before for line in difflib.unified_diff(before[n].splitlines(), undone[n].splitlines(), n, n, n=0, lineterm='')]
                assert not differ, 'after undo there is still\n' + '\n'.join(differ[:20])
                print('ok  ', change.__name__, flush=True)
            except AssertionError as e:
                known = change.__name__ in KNOWN and person.alive()
                failed += not known
                print('known' if known else 'FAIL', change.__name__, e, flush=True)
            except Exception as e:      # the bed can't find a window that is gone
                failed += 1
                print('FAIL', change.__name__, 'KiCad is gone' if not person.alive() else repr(e), flush=True)
            finally:
                bed.down()
    sys.exit(bool(failed))


if __name__ == '__main__':
    main()
