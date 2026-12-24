# Tests of schematic editing through the API

`test_schedit.py [-k part of a name] project.kicad_pro ...` runs every test on a scratch copy of every project in
`kicad-cli api-server`, and compares the netlist before and after. Exit status 1 if one failed.

`test_undo.py project.kicad_pro` does such edits in an editor with a window (a bed of `agent-loop/bed.py`), and undoes
each with Ctrl+Z: one step each.

`sch_api.py` is the client they use. It needs `protoc` and the Python packages `pynng` and `protobuf`, and generates its
messages from this tree's `api/proto`. `KICAD_AGENT_PREFIX` is the KiCad to test, by default `../dist/schedit` beside this tree.

Projects worth using: `demos/complex_hierarchy` (a sheet used twice), and any real one.
