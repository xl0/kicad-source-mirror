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


@pytest.mark.parametrize("source, job_type, variant", [
    ("cli/variants", "sch_export_plot_pdf", {"variant_name": "Variant2"}),
    ("cli/variants", "sch_export_netlist", {"variant_names": ["Variant2"]}),
    ("cli/variants", "sch_export_bom", {"variant_names": ["Variant2"]}),
    ("pcbnew/variant_test", "pcb_export_pdf", {"variant": "Variant A", "layers": ["F.Fab"]}),
])
def test_jobset_variant_does_not_leak_into_next_job(tmp_path, source, job_type, variant):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/24373

    A job for the default variant has neither the name nor the content of the variant job before it.
    """
    work_dir = tmp_path / "project"
    shutil.copytree(Path(__file__).resolve().parent.parent.parent / "data" / source, work_dir)

    project_file = next(work_dir.glob("*.kicad_pro"))
    project = json.loads(project_file.read_text(encoding="utf-8"))
    project["text_variables"] = {"VARIANT": "mine"}
    project_file.write_text(json.dumps(project), encoding="utf-8")

    jobs = [
        ("sch_export_netlist", {"output_filename": "before-${VARIANT}.cir", "format": "spice"}),
        (job_type, {"output_filename": "variant.out", **variant}),
        ("sch_export_netlist", {"output_filename": "after-${VARIANT}.cir", "format": "spice"}),
    ]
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

    out_dir = work_dir / "out"
    assert (out_dir / "after-mine.cir").read_text() == (out_dir / "before-mine.cir").read_text()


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


def test_jobset_run_malformed_file_preserved(tmp_path):
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "pcbnew" / "issue24474"
    work_dir = tmp_path / "issue23141"
    shutil.copytree(source_dir, work_dir)

    jobset_path = work_dir / "common.kicad_jobset"
    bad_text = jobset_path.read_text().replace('"version": 1', '"version": 1,', 1)
    jobset_path.write_text(bad_text)

    command = [utils.kicad_cli(), "jobset", "run", "--file", str(jobset_path), "issue24474.kicad_pro"]
    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=work_dir)

    assert "Failed to load jobset file" in stderr
    assert exitcode == 3
    assert jobset_path.read_text() == bad_text


def test_jobset_run_reports_missing_project_and_output(tmp_path):
    source_dir = Path(__file__).resolve().parent.parent.parent / "data" / "pcbnew" / "issue24474"
    work_dir = tmp_path / "jobset"
    shutil.copytree(source_dir, work_dir)
    command = [utils.kicad_cli(), "jobset", "run", "--file", "common.kicad_jobset"]

    _, stderr, exitcode = utils.run_and_capture(command + ["missing.kicad_pro"], cwd=work_dir)
    assert exitcode == 3
    assert "missing.kicad_pro" in stderr
    assert not (work_dir / "missing.kicad_prl").exists()

    _, stderr, exitcode = utils.run_and_capture(command + ["--output", "nope", "issue24474"], cwd=work_dir)
    assert exitcode == 6
    assert "'nope'" in stderr

    # An output option without its value must not run every output
    _, _, exitcode = utils.run_and_capture(command + ["issue24474", "--output"], cwd=work_dir)
    assert exitcode == 1


@pytest.mark.parametrize("hop_over_size, hops", [(0, 0), (2, 1)])
def test_jobset_plot_uses_project_hop_over(tmp_path, hop_over_size, hops):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25861

    A schematic plot in a jobset draws hop-overs as set in the project, also when the jobset was
    saved by a version that stored "show_hop_over": false without offering a choice.
    """
    project = {"meta": {"version": 3}, "schematic": {"drawing": {"hop_over_size_choice": hop_over_size}}}
    jobset = {
        "jobs": [{"id": "0b0f4a5c-3a56-4b2c-8f7e-25861a000001", "type": "sch_export_plot_svg", "description": "",
                  "settings": {"format": "svg", "plot_drawing_sheet": False, "show_hop_over": False}}],
        "meta": {"version": 1},
        "outputs": [{"id": "0b0f4a5c-3a56-4b2c-8f7e-25861a000002", "type": "folder",
                     "description": "", "settings": {"output_path": "out/"}}],
    }
    (tmp_path / "hop.kicad_pro").write_text(json.dumps(project), encoding="utf-8")
    (tmp_path / "hop.kicad_jobset").write_text(json.dumps(jobset), encoding="utf-8")
    (tmp_path / "hop.kicad_sch").write_text("""(kicad_sch (version 20250114) (generator "eeschema")
        (uuid "3f0c2b5e-6a53-4c0f-9d0e-25861a000001") (paper "A4") (lib_symbols)
        (wire (pts (xy 50.8 50.8) (xy 76.2 50.8)) (uuid "3f0c2b5e-6a53-4c0f-9d0e-25861a000002"))
        (wire (pts (xy 63.5 38.1) (xy 63.5 63.5)) (uuid "3f0c2b5e-6a53-4c0f-9d0e-25861a000003")))""",
        encoding="utf-8")

    command = [utils.kicad_cli(), "jobset", "run", "--file", "hop.kicad_jobset", "hop.kicad_pro"]
    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=tmp_path)

    assert exitcode == 0, stdout + stderr

    svg = (tmp_path / "out" / "hop.svg").read_text(encoding="utf-8")
    assert len(re.findall(r"<path d=\"M\S+ \S+ A", svg)) == hops


def test_jobset_run_malformed_file(tmp_path):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23141

    A jobset with a syntax error was deleted, and the run succeeded without doing anything.
    """
    project = tmp_path / "test.kicad_pro"
    project.touch()

    jobset = tmp_path / "test.kicad_jobset"
    malformed = '{\n  "jobs": [\n    1,\n  ]\n}\n'
    jobset.write_text(malformed)

    command = [utils.kicad_cli(), "jobset", "run", "--file", str(jobset), str(project)]

    stdout, stderr, exitcode = utils.run_and_capture(command)

    assert exitcode == 3
    assert "line 4" in stderr
    assert jobset.read_text() == malformed


@pytest.mark.parametrize("has_schematic, revision", [(True, "S1"), (False, "B2")])
def test_jobset_special_jobs_use_title_block(tmp_path, monkeypatch, has_schematic, revision):
    """Regression test for https://gitlab.com/kicad/code/kicad/-/issues/26108

    Special jobs have no document. They take the title block of the schematic, or of the board
    in a project without one. An environment variable of the same name still wins in a copy path.
    """
    monkeypatch.setenv("COMPANY", "env")

    jobs = [
        ("special_execute", {"command": "echo rev=${REVISION}", "output_filename": "log_${REVISION}.txt",
                             "record_output": True}),
        ("special_copyfiles", {"source": "notes_${REVISION}.txt", "dest": "copy_${COMPANY}"}),
        ("special_archive", {"output_filename": "archive_${REVISION}.zip"}),
    ]
    jobset = {
        "jobs": [{"id": str(i), "type": t, "settings": s} for i, (t, s) in enumerate(jobs)],
        "outputs": [{"id": "out", "type": "folder", "settings": {"output_path": "out/"}}],
        "meta": {"version": 1},
    }
    (tmp_path / "test.kicad_jobset").write_text(json.dumps(jobset))
    (tmp_path / "test.kicad_pro").write_text('{"meta": {"version": 3}}')
    (tmp_path / "test.kicad_pcb").write_text(
        '(kicad_pcb (version 20260206) (generator "pcbnew") (title_block (rev "B2")))')
    (tmp_path / f"notes_{revision}.txt").write_text("notes")

    if has_schematic:
        (tmp_path / "test.kicad_sch").write_text(
            '(kicad_sch (version 20260306) (generator "eeschema") (title_block (rev "S1")))')

    command = [utils.kicad_cli(), "jobset", "run", "--file", "test.kicad_jobset", "test.kicad_pro"]
    stdout, stderr, exitcode = utils.run_and_capture(command, cwd=tmp_path)

    assert exitcode == 0, stdout + stderr
    assert (tmp_path / "out" / f"log_{revision}.txt").read_text().startswith(f"rev={revision}")
    assert (tmp_path / "out" / "copy_env" / f"notes_{revision}.txt").exists()
    assert (tmp_path / "out" / f"archive_{revision}.zip").exists()


@pytest.mark.parametrize("settings, expected", [
    # One file: the name given is the name of the file
    ({"output_filename": "given.csv", "format": "csv", "single_file": True}, ["given.csv"]),
    ({"output_filename": "given.gbr", "format": "gerber", "side": "front"}, ["given.gbr"]),
    # Two files need two names
    ({"output_filename": "given.csv", "format": "csv", "single_file": False},
     ["given-bottom-pos.csv", "given-top-pos.csv"]),
    # No name given
    ({"output_filename": "", "format": "csv", "single_file": True}, ["variant_test-all-pos.csv"]),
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

    assert sorted(f.name for f in (work_dir / "out").iterdir()) == expected
