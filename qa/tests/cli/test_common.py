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
