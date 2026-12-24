#
# This program source code file is part of KiCad, a free EDA CAD application.
#
# Copyright (C) 2023 Mark Roszko <mark.roszko@gmail.com>
# Copyright (C) 2023 KiCad Developers
#
#  This program is free software; you can redistribute it and/or modify
#  it under the terms of the GNU General Public License as published by
#  the Free Software Foundation; either version 2 of the License, or
#  (at your option) any later version.
#
#  This program is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU General Public License for more details.
#
#  You should have received a copy of the GNU General Public License
#  along with this program.  If not, see <https://www.gnu.org/licenses/>.
#

import pytest
import utils
import json
import re
import shutil
from pathlib import Path

def test_version():
    command = [utils.kicad_cli(), "version"]
    stdout, stderr, exitcode = utils.run_and_capture(command)
    assert exitcode == 0
    assert re.match("\\d+.\\d+.\\d+", stdout)
    assert stderr == ''

def test_version_plain():
    command = [utils.kicad_cli(), "version", "--format=plain"]
    stdout, stderr, exitcode = utils.run_and_capture(command)
    assert exitcode == 0
    assert re.match("\\d+.\\d+.\\d+", stdout)
    assert stderr == ''

def test_version_commit():
    command = [utils.kicad_cli(), "version", "--format=commit"]
    stdout, stderr, exitcode = utils.run_and_capture(command)
    assert exitcode == 0
    assert re.match("\\b[0-9a-f]{40}\\b", stdout)
    assert stderr == ''

def test_help():
    command = [utils.kicad_cli(), "help"]
    stdout, stderr, exitcode = utils.run_and_capture(command)
    assert exitcode == 1
    assert stdout != ''
    assert stderr == ''


def test_jobset_run_relative_project_path(tmp_path):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24474

    Running a jobset with a relative project path used to free the project out from under the
    jobset runner when a kiface board loader reloaded it by its absolute path. The dangling
    project pointer then crashed while resolving ${PROJECTNAME} for the archive output path.
    """
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "pcbnew" / "issue24474"
    work_dir = tmp_path / "issue24474"
    shutil.copytree(source_dir, work_dir)

    # Run only the archive destination, which is the one that resolves ${PROJECTNAME} in its
    # output path and triggered the crash. The project file is passed as a relative path.
    command = [
        utils.kicad_cli(),
        "jobset", "run",
        "--file", "common.kicad_jobset",
        "--output", "d289a4c3-15ec-4e02-92f4-a3700d8878f8",
        "issue24474.kicad_pro",
    ]

    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

    # A crash would manifest as a non-zero/negative exit code; the archive must also be produced.
    assert exitcode == 0
    assert (work_dir / "output" / "issue24474-gerber.zip").exists()


def test_jobset_drc_uses_selected_variant(tmp_path):
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "pcbnew" / "issue24900"
    work_dir = tmp_path / "issue24900"
    shutil.copytree(source_dir, work_dir)

    command = [
        utils.kicad_cli(),
        "jobset", "run",
        "--file", "TestProject.kicad_jobset",
        "--output", "f4454cb0-b93f-4f0c-bcdd-e3cd0a2dfc4a",
        "TestProject.kicad_pro",
    ]

    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

    assert exitcode == 0, stdout + stderr

    with (work_dir / "output" / "TestProject-Variant1-drc.json").open(encoding="utf-8") as report_file:
        descriptions = [v["description"] for v in json.load(report_file)["schematic_parity"]]

    # R1 is DNP and R2 is excluded from BOM only in Variant1
    assert any("Do not populate" in d for d in descriptions)
    assert any("bill of materials" in d for d in descriptions)


def run_variant_jobset(source_dir, work_dir, jobs, error=None):
    """Run (type, settings) jobs on a copy of the project, which gets a text variable VARIANT=mine.

    The run must succeed, or fail with the given error message. Returns the output directory.
    """
    shutil.copytree(source_dir, work_dir)

    project_file = next(work_dir.glob("*.kicad_pro"))
    project = json.loads(project_file.read_text(encoding="utf-8"))
    project["text_variables"] = {"VARIANT": "mine"}
    project_file.write_text(json.dumps(project), encoding="utf-8")

    jobset = {
        "jobs": [{"id": f"5261b358-63a1-4bc8-a8b2-6ec2ba79ea{i:02d}", "type": job_type,
                  "description": "", "settings": settings}
                 for i, (job_type, settings) in enumerate(jobs)],
        "meta": {"version": 1},
        "outputs": [{"id": "d9bbe1ae-e64d-4b3c-9bcd-e5b57a5a3b31", "type": "folder",
                     "description": "", "settings": {"output_path": "out/"}}],
    }
    (work_dir / "variants.kicad_jobset").write_text(json.dumps(jobset), encoding="utf-8")

    command = [utils.kicad_cli(), "jobset", "run", "--file", "variants.kicad_jobset", project_file.name]
    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

    if error:
        assert exitcode > 0
        assert error in stdout + stderr
    else:
        assert exitcode == 0, stdout + stderr

    return work_dir / "out"


def test_jobset_variant_does_not_leak_into_next_job(tmp_path):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24373

    ${VARIANT} in an output path is the variant of that job. The jobs that follow must not
    get it through the project text variables.
    """
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "cli" / "variants"
    plot = "sch_export_plot_pdf"
    netlist = "sch_export_netlist"
    jobs = [
        (plot, {"output_filename": "a-${VARIANT}.pdf", "variant_name": "Variant2"}),
        (plot, {"output_filename": "b-${VARIANT}.pdf", "variant_name": ""}),
        (plot, {"output_filename": "c-${VARIANT}.pdf"}),    # from before variants
        (netlist, {"output_filename": "d-${VARIANT}.net", "variant_names": ["Variant2"]}),
        (netlist, {"output_filename": "e-${VARIANT}.net", "variant_names": []}),
    ]
    out_dir = run_variant_jobset(source_dir, tmp_path / "variants", jobs)

    assert sorted(f.name for f in out_dir.iterdir()) == [
        "a-Variant2.pdf", "b-.pdf", "c-mine.pdf", "d-Variant2.net", "e-mine.net"]


@pytest.mark.parametrize("variant_job", [
    ("sch_export_plot_pdf", {"output_filename": "variant.pdf", "variant_name": "Variant2"}),
    ("sch_export_netlist", {"output_filename": "variant.net", "variant_names": ["Variant2"]}),
    ("sch_export_bom", {"output_filename": "variant.csv", "variant_names": ["Variant2"]}),
], ids=["plot", "netlist", "bom"])
def test_jobset_default_netlist_after_variant_job(tmp_path, variant_job):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24373

    All jobs share one schematic. A netlist of the default variant must have the default values,
    whatever variant the job before it selected.
    """
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "cli" / "variants"
    netlist = "sch_export_netlist"
    jobs = [
        (netlist, {"output_filename": "v2.cir", "format": "spice", "variant_names": ["Variant2"]}),
        variant_job,
        (netlist, {"output_filename": "default.cir", "format": "spice", "variant_names": []}),
        variant_job,
        (netlist, {"output_filename": "default.xml", "format": "xml", "variant_names": []}),
    ]
    out_dir = run_variant_jobset(source_dir, tmp_path / "variants", jobs)

    def spice_value(name):
        return re.search(r"^R1 .* (\S+)\s*$", (out_dir / name).read_text(encoding="utf-8"), re.M).group(1)

    xml = (out_dir / "default.xml").read_text(encoding="utf-8")
    xml_value = re.search(r'<comp ref="R1">\s*<value>(.*?)</value>', xml).group(1)

    assert spice_value("v2.cir").lower() == "10k_v2"
    assert (spice_value("default.cir").lower(), xml_value.lower()) == ("10k", "10k")


def test_jobset_board_variant_does_not_leak_into_next_job(tmp_path):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24373

    A board job for the default variant must not overwrite the output of the variant job before it,
    and schematic jobs must not take the variant of a board job.
    """
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "pcbnew" / "variant_test"

    board_plot = {"output_filename": "a-${VARIANT}.pdf", "layers": ["F.Fab", "Edge.Cuts"]}
    jobs = [
        ("pcb_export_pdf", {**board_plot, "variant": "Variant A"}),
        ("pcb_export_pdf", {**board_plot, "variant": ""}),
        ("sch_export_plot_pdf", {"output_filename": "b-${VARIANT}.pdf"}),
        ("sch_export_netlist", {"output_filename": "c-${VARIANT}.net", "variant_names": []}),
    ]
    out_dir = run_variant_jobset(source_dir, tmp_path / "variant_test", jobs)

    assert sorted(f.name for f in out_dir.iterdir()) == [
        "a-Variant A.pdf", "a-mine.pdf", "b-mine.pdf", "c-mine.net"]


VARIANT_EXPORTS = {
    "sch-bom": ["sch", "export", "bom"],
    "sch-netlist": ["sch", "export", "netlist"],
    "sch-pdf": ["sch", "export", "pdf"],
    "sch-svg": ["sch", "export", "svg"],
    "sch-ps": ["sch", "export", "ps"],
    "sch-dxf": ["sch", "export", "dxf"],
    "sch-png": ["sch", "export", "png"],
    "pcb-bom": ["pcb", "export", "bom"],
    "pcb-pdf": ["pcb", "export", "pdf", "--layers", "F.Fab"],
    "pcb-svg": ["pcb", "export", "svg", "--layers", "F.Fab", "--mode-single"],
    "pcb-ps": ["pcb", "export", "ps", "--layers", "F.Fab", "--mode-single"],
    "pcb-dxf": ["pcb", "export", "dxf", "--layers", "F.Fab", "--mode-single"],
    "pcb-png": ["pcb", "export", "png", "--layers", "F.Fab"],
    "pcb-gerbers": ["pcb", "export", "gerbers", "--layers", "F.Fab"],
    "pcb-pos": ["pcb", "export", "pos"],
    "pcb-ipc2581": ["pcb", "export", "ipc2581"],
    "pcb-odb": ["pcb", "export", "odb"],
    "pcb-step": ["pcb", "export", "step", "--board-only"],
    "pcb-glb": ["pcb", "export", "glb", "--board-only"],
    "pcb-render": ["pcb", "render", "--width", "64", "--height", "64"],
    "pcb-drc": ["pcb", "drc"],
}

DIRECTORY_EXPORTS = ["sch-svg", "sch-dxf", "sch-png", "pcb-png", "pcb-gerbers"]


def run_variant_export(tmp_path, export, *variants, filename=None):
    """Run an export on a copy of variant_test, whose only variant is "Variant A", also in the board.

    filename replaces the default name of the output file.

    Returns the output directory, the messages and the exit code.
    """
    work_dir = tmp_path / "variant_test"

    if not work_dir.exists():
        shutil.copytree(Path(__file__).resolve().parent.parent.parent / "data" / "pcbnew" / "variant_test", work_dir)

    out_dir = tmp_path / "out"
    shutil.rmtree(out_dir, ignore_errors=True)
    out_dir.mkdir()

    if filename is None:
        filename = {"pcb-render": "x.png", "pcb-odb": "x.zip"}.get(export, "x." + export.split("-")[1])

    output = out_dir if export in DIRECTORY_EXPORTS else out_dir / filename

    command = [utils.kicad_cli(), *VARIANT_EXPORTS[export], "--output", str(output),
               *(arg for variant in variants for arg in ("--variant", variant)),
               str(work_dir / ("variant_test.kicad_" + export.split("-")[0]))]
    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

    return out_dir, stdout + stderr, exitcode


@pytest.mark.parametrize("export", VARIANT_EXPORTS)
def test_export_unknown_variant_fails(tmp_path, export):
    """Seen while fixing https://gitlab.com/kicad/code/kicad/-/issues/24373

    Exports with an unknown variant name silently gave the default variant, so a typo gave wrong
    assembly data. The error names the variants there are, and nothing is written.
    """
    # A schematic can have variants which differ only in case. The board does not care about case.
    unknown = ["Bogus", "variant a"] if export.startswith("sch") else ["Bogus"]

    for variant in unknown:
        out_dir, messages, exitcode = run_variant_export(tmp_path, export, variant)

        assert exitcode > 0
        assert f"no variant named '{variant}'" in messages
        assert "Existing variants: 'Variant A'" in messages
        assert list(out_dir.iterdir()) == []


@pytest.mark.parametrize("export", ["sch-bom", "sch-netlist", "sch-pdf", "pcb-bom", "pcb-pdf", "pcb-pos",
                                    "pcb-ipc2581", "pcb-odb", "pcb-drc"])
def test_export_known_variant_names(tmp_path, export):
    """Names that must stay valid: see test_export_unknown_variant_fails"""
    known = ["Variant A", "", "< Default >"]

    if export.startswith("pcb"):
        known.append("variant a")

    if export.startswith("sch") or export == "pcb-bom":
        known.append("all")

    for variant in known:
        out_dir, messages, exitcode = run_variant_export(tmp_path, export, variant)

        assert exitcode == 0 or (export == "pcb-drc" and exitcode == 5), messages
        assert "no variant named" not in messages
        assert list(out_dir.iterdir()) != [], messages


@pytest.mark.parametrize("export", ["sch-bom", "pcb-bom"])
def test_bom_checks_every_variant_name(tmp_path, export):
    """Seen while fixing https://gitlab.com/kicad/code/kicad/-/issues/24373

    A BOM export takes several names and writes a file for each. "all", the default variant here, is
    valid at any place in the list and does not make the other names valid.
    """
    for variants in (["all", "Variant A"], ["Variant A", "all"]):
        out_dir, messages, exitcode = run_variant_export(tmp_path, export, *variants, filename="${VARIANT}.csv")

        assert exitcode == 0, messages
        assert sorted(f.name for f in out_dir.iterdir()) == ["Variant A.csv", "all.csv"]
        assert (out_dir / "Variant A.csv").read_bytes() != (out_dir / "all.csv").read_bytes()

    for variants in (["all", "Bogus"], ["Bogus", "all"], ["Variant A", "Bogus"]):
        out_dir, messages, exitcode = run_variant_export(tmp_path, export, *variants, filename="${VARIANT}.csv")

        assert exitcode > 0
        assert "no variant named 'Bogus'" in messages
        assert list(out_dir.iterdir()) == []


def test_jobset_unknown_variant_fails(tmp_path):
    """Seen while fixing https://gitlab.com/kicad/code/kicad/-/issues/24373

    A schematic and a board job each need a variant which their own file knows.
    """
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "pcbnew" / "variant_test"
    bom = ("sch_export_bom", {"output_filename": "a.csv", "variant_names": ["Variant A"]})
    pos = ("pcb_export_pos", {"output_filename": "b.csv", "single_file": True, "variant": "Variant A"})
    default = ("pcb_export_pos", {"output_filename": "c.csv", "single_file": True, "variant": ""})

    out_dir = run_variant_jobset(source_dir, tmp_path / "known", [bom, pos, default])
    assert sorted(f.name for f in out_dir.iterdir()) == ["a.csv", "b-all.csv", "c-all.csv"]

    bogus_bom = ("sch_export_bom", {"output_filename": "a.csv", "variant_names": ["Bogus"]})
    out_dir = run_variant_jobset(source_dir, tmp_path / "sch", [bogus_bom, pos],
                                 error="The schematic has no variant named 'Bogus'.")
    assert not out_dir.exists()

    bogus_board_bom = ("pcb_export_bom", {"output_filename": "a-${VARIANT}.csv", "variant_names": ["all", "Bogus"]})
    out_dir = run_variant_jobset(source_dir, tmp_path / "pcb_bom", [bogus_board_bom],
                                 error="The board has no variant named 'Bogus'.")
    assert not out_dir.exists()

    bogus_pos = ("pcb_export_pos", {"output_filename": "b.csv", "single_file": True, "variant": "Bogus"})
    out_dir = run_variant_jobset(source_dir, tmp_path / "pcb", [bom, bogus_pos],
                                 error="The board has no variant named 'Bogus'.")
    assert not out_dir.exists()


def test_jobset_run_unknown_job_type(tmp_path):
    """A jobset saved by a newer KiCad can contain job types this version does not know.

    These used to deserialize to a null job and segfault as soon as the job list was
    printed. Now they load as placeholders and fail the run with a clear message.
    """
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "cli" / "jobset_unknown_type"
    work_dir = tmp_path / "jobset_unknown_type"
    shutil.copytree(source_dir, work_dir)

    command = [
        utils.kicad_cli(),
        "jobset", "run",
        "--file", "jobset_unknown_type.kicad_jobset",
        "jobset_unknown_type.kicad_pro",
    ]

    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

    # The run must fail gracefully: a positive exit code, not a signal (segfault gives a
    # negative returncode), and the unknown job reported by name.
    assert exitcode > 0
    assert "Unsupported job type 'special_from_the_future'" in stdout


@pytest.mark.parametrize("hop_over_size, hops", [(0, 0), (2, 1)])
def test_jobset_plot_uses_project_hop_over(tmp_path, hop_over_size, hops):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25861

    A schematic plot in a jobset draws hop-overs as set in the project, also when the jobset was
    saved by a version that stored "show_hop_over": false without offering a choice.
    """
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "cli" / "jobset_hop_over"
    work_dir = tmp_path / "jobset_hop_over"
    shutil.copytree(source_dir, work_dir)

    project_file = work_dir / "jobset_hop_over.kicad_pro"
    project = json.loads(project_file.read_text(encoding="utf-8"))
    project["schematic"]["drawing"]["hop_over_size_choice"] = hop_over_size
    project_file.write_text(json.dumps(project), encoding="utf-8")

    def count_hops(svg):
        return len(re.findall(r"<path d=\"M\S+ \S+ A", svg.read_text(encoding="utf-8")))

    command = [
        utils.kicad_cli(),
        "jobset", "run",
        "--file", "jobset_hop_over.kicad_jobset",
        "jobset_hop_over.kicad_pro",
    ]

    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

    assert exitcode == 0, stdout + stderr
    assert count_hops(work_dir / "out" / "jobset_hop_over.svg") == hops

    # Outside of jobsets they are drawn on request only
    for args, expected in (([], 0), (["--draw-hop-over"], hops)):
        command = [utils.kicad_cli(), "sch", "export", "svg", *args, "-e", "-o", "cli", "jobset_hop_over.kicad_sch"]
        stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

        assert exitcode == 0, stdout + stderr
        assert count_hops(work_dir / "cli" / "jobset_hop_over.svg") == expected


def test_jobset_run_malformed_file(tmp_path):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23141

    A jobset with a syntax error used to load as an empty one, which replaced the file on disk
    and let the run succeed without doing anything.
    """
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "cli" / "jobset_unknown_type"
    work_dir = tmp_path / "jobset_malformed"
    shutil.copytree(source_dir, work_dir)

    jobset = work_dir / "jobset_unknown_type.kicad_jobset"
    malformed = '{\n  "jobs": [\n    1,\n  ]\n}\n'
    jobset.write_text(malformed)

    command = [
        utils.kicad_cli(),
        "jobset", "run",
        "--file", str(jobset),
        "jobset_unknown_type.kicad_pro",
    ]

    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

    assert jobset.exists()
    assert jobset.read_text() == malformed
    assert exitcode == 3
    assert "line 4" in stderr


@pytest.mark.parametrize("has_schematic, revision", [(True, "S1"), (False, "B2")])
def test_jobset_special_jobs_use_title_block(tmp_path, has_schematic, revision):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26108

    Special jobs left ${REVISION} and the other title block variables of the command alone, and
    took them for empty in output paths. They come from the schematic, or from the board of a
    project without one.
    """
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "cli" / "jobset_title_block"
    work_dir = tmp_path / "jobset_title_block"
    shutil.copytree(source_dir, work_dir)
    (work_dir / f"notes_{revision}.txt").write_text("notes")

    if not has_schematic:
        (work_dir / "jobset_title_block.kicad_sch").unlink()

    command = [
        utils.kicad_cli(),
        "jobset", "run",
        "--file", "jobset_title_block.kicad_jobset",
        "jobset_title_block.kicad_pro",
    ]

    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

    assert f"echo rev={revision} title=Demo name=jobset_title_block" in stdout
    assert exitcode == 0, stdout + stderr

    out = work_dir / "out"
    assert (out / f"log_{revision}.txt").read_text().startswith(f"rev={revision} title=Demo")
    assert (out / f"copy_{revision}" / f"notes_{revision}.txt").exists()
    assert (out / f"archive_{revision}.zip").exists()


@pytest.mark.parametrize("settings, expected", [
    # One file: the name given is the name of the file
    ({"output_filename": "given.csv", "format": "csv", "single_file": True}, ["given.csv"]),
    ({"output_filename": "sub/given.pos", "format": "ascii", "single_file": True}, ["sub/given.pos"]),
    ({"output_filename": "given.csv", "format": "csv", "side": "back"}, ["given.csv"]),
    ({"output_filename": "given.gbr", "format": "gerber", "side": "front"}, ["given.gbr"]),
    # Two files need two names
    ({"output_filename": "given.csv", "format": "csv", "single_file": False},
     ["given-bottom-pos.csv", "given-top-pos.csv"]),
    ({"output_filename": "given.gbr", "format": "gerber", "single_file": True},
     ["given-pnp_bottom.gbr", "given-pnp_top.gbr"]),
    # No name given
    ({"output_filename": "", "format": "csv", "single_file": True}, ["variant_test-all-pos.csv"]),
    ({"output_filename": "", "format": "ascii", "single_file": True}, ["variant_test-all.pos"]),
    ({"output_filename": "sub/", "format": "csv", "single_file": True}, ["sub/-all-pos"]),
])
def test_jobset_position_file_name(tmp_path, settings, expected):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/22818

    A jobset added "-all-pos" to the file name given for a single position file.
    """
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "pcbnew" / "variant_test"
    work_dir = tmp_path / "variant_test"
    shutil.copytree(source_dir, work_dir)

    jobset = {
        "jobs": [{"id": "5261b358-63a1-4bc8-a8b2-6ec2ba79ea01", "type": "pcb_export_pos",
                  "description": "", "settings": settings}],
        "meta": {"version": 1},
        "outputs": [{"id": "d9bbe1ae-e64d-4b3c-9bcd-e5b57a5a3b31", "type": "folder",
                     "description": "", "settings": {"output_path": "out/"}}],
    }
    (work_dir / "pos.kicad_jobset").write_text(json.dumps(jobset), encoding="utf-8")

    command = [utils.kicad_cli(), "jobset", "run", "--file", "pos.kicad_jobset", "variant_test.kicad_pro"]
    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

    assert exitcode == 0, stdout + stderr

    out_dir = work_dir / "out"
    assert sorted(f.relative_to(out_dir).as_posix() for f in out_dir.rglob("*") if f.is_file()) == expected
