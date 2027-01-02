"""A schematic through KiCad's API, with the messages generated from this tree's api/proto. For the tests next to it."""
import contextlib
import glob
import importlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import uuid

import pynng

TREE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.realpath(__file__))))
PREFIX = os.environ.get('KICAD_AGENT_PREFIX') or f'{os.path.dirname(TREE)}/dist/schedit'

_generated = tempfile.TemporaryDirectory(prefix='kiapi-')
_proto = f'{TREE}/api/proto'
subprocess.run(['protoc', f'--python_out={_generated.name}', f'--proto_path={_proto}',
                *glob.glob(f'{_proto}/**/*.proto', recursive=True)], check=True)
sys.path.insert(0, _generated.name)


def _m(name):
    return importlib.import_module(f'{name}_pb2')


env, base, enums = _m('common.envelope'), _m('common.types.base_types'), _m('common.types.enums')
editor, project, library = (_m(f'common.commands.{n}_commands') for n in ('editor', 'project', 'library'))
st, sc, se = _m('schematic.schematic_types'), _m('schematic.schematic_commands'), _m('schematic.schematic_editing')
from google.protobuf import empty_pb2, symbol_database  # noqa: E402, F401: answers are looked up by name

ANGLES = {0: st.SSO_0, 90: st.SSO_90, 180: st.SSO_180, 270: st.SSO_270}


class ApiError(Exception):
    pass


def nm(mm):
    return round(mm * 1e6)


def kiid(value):
    return base.KIID(value=value)


def new_id():
    return str(uuid.uuid4())


def at(v):
    return v.x_nm / 1e6, v.y_nm / 1e6


def unpack(any_message):
    m = symbol_database.Default().GetSymbol(any_message.type_url.split('/')[-1])()
    any_message.Unpack(m)
    return m


class Sch:
    """One open schematic. `sheet` in the calls is a SheetPath, or None for the root."""

    def __init__(self, socket, name='test'):
        self.socket, self.name = socket, name
        self.conn = pynng.Req0(dial=socket, block_on_dial=True, send_timeout=60000, recv_timeout=60000)
        self.doc = None

    def send(self, message, answer=None):
        request = env.ApiRequest()
        request.message.Pack(message)
        request.header.client_name = self.name
        self.conn.send(request.SerializeToString())
        reply = env.ApiResponse()
        try:
            reply.ParseFromString(self.conn.recv())
        except pynng.exceptions.Closed:
            raise ApiError(f'KiCad died at {type(message).__name__}: {message}'[:2000])
        if reply.status.status != env.AS_OK:
            raise ApiError(f'{type(message).__name__}: {env.ApiStatusCode.Name(reply.status.status)} '
                           f'{reply.status.error_message}')
        if reply.message.type_url:
            return unpack(reply.message)

    def open(self, path):
        self.doc = self.send(project.OpenDocument(type=base.DOCTYPE_SCHEMATIC, path=path)).document
        self.doc.ClearField('sheet_path')
        return self

    def attach(self):
        """The one a window has open."""
        self.doc = self.send(editor.GetOpenDocuments(type=base.DOCTYPE_SCHEMATIC)).documents[0]
        self.doc.ClearField('sheet_path')
        return self

    def document(self, sheet=None):
        d = base.DocumentSpecifier()
        d.CopyFrom(self.doc)
        if sheet is not None:
            d.sheet_path.CopyFrom(sheet)
        return d

    def header(self, sheet=None):
        return base.ItemHeader(document=self.document(sheet))

    def sheets(self):
        """[SheetInstance], parents first."""
        out = []

        def walk(s):
            out.append(s)
            for c in s.children:
                walk(c)
        for s in self.send(sc.GetSchematicHierarchy(document=self.doc)).top_level_sheets:
            walk(s)
        return out

    def items(self, sheet=None, *types):
        r = self.send(editor.GetItems(header=self.header(sheet), types=types))
        return [unpack(i) for i in r.items]

    def symbols(self, sheet=None):
        """In the same order every time, other than KiCad's."""
        return sorted(self.items(sheet, enums.KOT_SCH_SYMBOL), key=lambda s: s.id.value)

    def by_id(self, *ids, sheet=None):
        r = self.send(editor.GetItemsById(header=self.header(sheet), items=[kiid(i) for i in ids]))
        return [unpack(i) for i in r.items]

    def _status(self, results):
        for r in results:
            if r.status.code != editor.ISC_OK:
                raise ApiError(f'{editor.ItemStatusCode.Name(r.status.code)} {r.status.error_message}')
        return [unpack(r.item) for r in results]

    def _pack(self, message, items):
        for i in items:
            message.items.add().Pack(i)
        return message

    def create(self, *items, sheet=None):
        r = self.send(self._pack(editor.CreateItems(header=self.header(sheet)), items))
        return self._status(r.created_items)

    def update(self, *items, sheet=None):
        r = self.send(self._pack(editor.UpdateItems(header=self.header(sheet)), items))
        return self._status(r.updated_items)

    def delete(self, *ids, sheet=None):
        r = self.send(editor.DeleteItems(header=self.header(sheet), item_ids=[kiid(i) for i in ids]))
        assert all(d.status == editor.IDS_OK for d in r.deleted_items), r

    def begin(self):
        return self.send(editor.BeginCommit(header=self.header())).id

    def end(self, begun, message='test'):
        """Drops the commit without a message."""
        self.send(editor.EndCommit(header=self.header(), id=begun, message=message or '',
                                   action=editor.CMA_COMMIT if message else editor.CMA_DROP))

    def undo(self, commit, redo=False):
        """The commit of this id, which must be the last change"""
        self.send((editor.RedoCommit if redo else editor.UndoCommit)(header=self.header(), id=commit))

    def unsaved(self):
        """[UnsavedChange], the last one first"""
        return list(self.send(editor.GetUnsavedChanges(document=self.doc)).changes)

    @contextlib.contextmanager
    def commit(self, message='test'):
        begun = self.begin()
        try:
            yield
        except BaseException:
            self.end(begun, None)
            raise
        self.end(begun, message)

    def _ids(self, request, sheet, ids, **more):
        return self.send(request(header=self.header(sheet), items=[kiid(i) for i in ids], **more))

    def move(self, ids, dx, dy, sheet=None, drag=True, allow_net_changes=False):
        """By millimetres. Look at .status: a drag that would change nets does nothing."""
        return self._ids(se.MoveItems, sheet, ids, offset=base.Vector2(x_nm=nm(dx), y_nm=nm(dy)),
                         mode=se.MM_DRAG if drag else se.MM_MOVE, allow_net_changes=allow_net_changes)

    def connect(self, *pairs, sheet=None):
        """Wires between (pin or label id, pin or label id). One PairResult each in .pairs: look at .status."""
        return self.send(se.ConnectPins(header=self.header(sheet), pairs=[se.PinPair(first=kiid(a), second=kiid(b))
                                                                          for a, b in pairs]))

    def autoplace(self, *ids, sheet=None):
        return [unpack(i) for i in self._ids(se.AutoplaceFields, sheet, ids).items]

    def bounds(self, *ids, sheet=None):
        """{id: ItemBounds}, of all items without ids"""
        return {b.id.value: b for b in self._ids(se.GetItemBounds, sheet, ids).items}

    def overlaps(self, *ids, sheet=None):
        return list(self._ids(se.GetTextOverlaps, sheet, ids).overlaps)

    def nets(self, sheet):
        """{item id: net} of what is on a sheet"""
        here = '/'.join(p.value for p in sheet.path)
        return {item: net for (path, item), net in self.netlist().items() if path == here}

    def netlist(self, *nets):
        """{(sheet path, item id): net}"""
        r = self.send(sc.GetSchematicNetlist(document=self.doc, nets=nets))
        return {('/'.join(p.value for p in s.path.path), i.value): n.name for n in r.nets for s in n.sheets for i in s.items}

    def pins(self):
        """{(sheet path as shown, reference, pin number): net}: what an edit must keep, whatever its nets are called."""
        nets, out = self.netlist(), {}
        for s in self.sheets():
            key = '/'.join(p.value for p in s.path.path)
            for sym in self.symbols(s.path):
                for n, c in enumerate(sym.definition.items):
                    p = unpack(c.item)
                    if isinstance(p, st.SchematicPin) and (key, p.id.value) in nets:
                        out[s.path.path_human_readable, sym.reference_field.text.text, p.number, n] = nets[key, p.id.value]
        return out

    def content(self, sheet=None):
        """The sheet's file as KiCad would write it."""
        return self.send(editor.SaveDocumentToString(document=self.document(sheet))).contents

    def save(self):
        self.send(project.SaveDocument(document=self.doc))

    def picture(self, png, sheet=None, box=None, dpi=150):
        """Saves the schematic and draws the sheet, or only box = (x, y, width, height) of it in mm. Needs inkscape."""
        self.save()
        with tempfile.TemporaryDirectory(prefix='sce-') as d:
            env = dict(os.environ, KICAD_CONFIG_HOME=d, XDG_DATA_HOME=d)
            subprocess.run([f'{PREFIX}/bin/kicad-cli', 'sch', 'export', 'svg', '-e', '-n', '-o', d, self.path], check=True,
                           env=env, capture_output=True)
            number = 0 if sheet is None else [s.path for s in self.sheets()].index(sheet)
            name = self.sheets()[number].path.path_human_readable.strip('/').replace('/', '-')
            stem = os.path.basename(self.path).removesuffix('.kicad_sch')
            x, y, w, h = box or (0, 0, 1189, 841)
            subprocess.run(['inkscape', '-o', os.path.abspath(png), '-d', str(dpi), '-b', 'white',
                            f'--export-area={x * 96 / 25.4}:{y * 96 / 25.4}:{(x + w) * 96 / 25.4}:{(y + h) * 96 / 25.4}',
                            f'{d}/{stem}-{name}.svg' if name else f'{d}/{stem}.svg'], check=True, capture_output=True)


def partition(pins):
    """The nets as sets of pins, without their names."""
    nets = {}
    for pin, net in pins.items():
        nets.setdefault(net, set()).add(pin)
    return {frozenset(p) for p in nets.values()}


def wire(a, b, kind=st.SLT_WIRE):
    w = st.SchematicLine(id=kiid(new_id()), type=kind)
    w.start.x_nm, w.start.y_nm, w.end.x_nm, w.end.y_nm = nm(a[0]), nm(a[1]), nm(b[0]), nm(b[1])
    return w


# For the environment of a KiCad: ends it at the first misuse of the heap, and overwrites what is freed
HEAP_CHECKS = {'GLIBC_TUNABLES': 'glibc.malloc.check=3:glibc.malloc.perturb=165', 'LD_PRELOAD': 'libc_malloc_debug.so.0'}


# With it SaveDocumentToString, so Sch.content(), fails if a group and its members don't agree
GROUP_CHECKS = {'WXTRACE': 'KICAD_SCH_GROUPS'}


@contextlib.contextmanager
def server(project_file, client='test'):
    """kicad-cli api-server on a scratch copy of the project, in this build's file format. Yields its Sch.

    HEAP=1 in the environment: with HEAP_CHECKS."""
    d = tempfile.mkdtemp(prefix='sce-')
    process = None
    try:
        e = {k: v for k, v in os.environ.items() if k not in ('DISPLAY', 'WAYLAND_DISPLAY')}
        for name in ('tmp', 'cfg', 'data'):
            os.mkdir(f'{d}/{name}')
        e.update(GROUP_CHECKS, TMPDIR=f'{d}/tmp', KICAD_CONFIG_HOME=f'{d}/cfg', XDG_DATA_HOME=f'{d}/data')
        shutil.copytree(os.path.dirname(os.path.abspath(project_file)), f'{d}/p',
                        ignore=shutil.ignore_patterns('*.lck', '*-backups', '.history', '.git', '3d*', '*.step'))
        sch = f'{d}/p/' + os.path.basename(project_file).replace('.kicad_pro', '.kicad_sch')
        subprocess.run([f'{PREFIX}/bin/kicad-cli', 'sch', 'upgrade', sch], check=True, env=e, capture_output=True)
        # Room for the tests beside the drawing: to KiCad's field placement everything off the page is as bad as a collision
        for path in glob.glob(f'{d}/p/**/*.kicad_sch', recursive=True):
            with open(path) as f:
                text = f.read()
            with open(path, 'w') as f:
                f.write(re.sub(r'\(paper "[^)]*\)', '(paper "A0")', text, count=1))
        if os.environ.get('HEAP'):
            e.update(HEAP_CHECKS)
        with open(f'{d}/log', 'w') as log:
            process = subprocess.Popen([f'{PREFIX}/bin/kicad-cli', 'api-server', '--socket', f'{d}/s'], env=e,
                                       stdout=log, stderr=log, stdin=subprocess.DEVNULL)
        for _ in range(300):
            if os.path.exists(f'{d}/s'):
                break
            time.sleep(0.1)
        s = Sch(f'ipc://{d}/s', client)
        s.project, s.path, s.process, s.log = project_file, sch, process, f'{d}/log'
        # Rather than wait for the answer of a dead one
        threading.Thread(target=lambda: (process.wait(), s.conn.close()), daemon=True).start()
        for _ in range(100):
            try:
                s.open(sch)
                break
            except ApiError as error:
                if 'NOT_READY' not in str(error) and 'UNHANDLED' not in str(error):
                    raise
                time.sleep(0.1)
        yield s
        if process.poll() is not None:
            raise ApiError(f'KiCad died with {process.returncode}: {open(s.log).read()[-2000:]}')
    finally:
        if process:
            process.kill()
            process.wait()
        shutil.rmtree(d)
