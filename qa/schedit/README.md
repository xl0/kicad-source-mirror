# Tests of schematic editing through the API

`test_schedit.py [-k part of a name] [--seed 1] project.kicad_pro ...` runs every test on a scratch copy of every project in
`kicad-cli api-server`, and compares the netlist before and after. Exit status 1 if one failed. The seed chooses what is dragged.
`HEAP=1` in the environment ends KiCad at the first misuse of the heap; `test_person.py` always does.
With `WXTRACE=KICAD_SCH_GROUPS`, which both set, KiCad refuses to give its document out if groups and their members disagree.

`test_person.py project.kicad_pro` has a person's mouse and keys, and a client beside them, in an editor with a window: drags by
hand, Ctrl+Z while a commit is open, another sheet shown than edited, groups that two clients and the person change, random
input. `K=part of a name SEED=1 STEPS=25 NAME=bed`.

`test_alone.py [-k part of a name] [--shots DIR]` has a person alone, with no client connected, change what is not a plain item
of the shown sheet: page numbers and names of sheets, page settings, a wire in a group. It compares the saved files, also after
undo. It clicks at fixed places; the pictures in DIR show what it hit.

`redraw.py project.kicad_pro outdir [number of the sheet]` takes the wires off a sheet, has ConnectPins draw them again, and
puts pictures of before and after above each other. Look at them after a change to the costs in `sch_wire_router.cpp`.

`test_undo.py project.kicad_pro` does such edits in an editor with a window (a bed of `agent-loop/bed.py`), and undoes
each with Ctrl+Z: one step each.

`sch_api.py` is the client they use. It needs `protoc` and the Python packages `pynng` and `protobuf`, and generates its
messages from this tree's `api/proto`. `KICAD_AGENT_PREFIX` is the KiCad to test, by default `../dist/schedit` beside this tree.

Projects worth using: `demos/complex_hierarchy` (a sheet used twice), and any real one.
