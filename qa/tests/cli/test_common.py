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


def run_variant_jobset(source_dir, work_dir, jobs):
    """Run (type, settings) jobs on a copy of the project, which gets a text variable VARIANT=mine.

    Returns the output directory.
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
