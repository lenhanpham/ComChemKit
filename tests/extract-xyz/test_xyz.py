#!/usr/bin/env python3
"""Integration tests for `cck xyz` coordinate extraction; set CCK_BINARY to the cck executable."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

FIXTURES = Path(__file__).resolve().parent
REPO_ROOT = FIXTURES.parent.parent
BINARY = Path(os.environ.get("CCK_BINARY", REPO_ROOT / "build/bin/cck")).resolve()


class ExtractCoordsTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.work = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def run_cck(self, cwd: Path, *args: str) -> subprocess.CompletedProcess:
        return subprocess.run(
            [str(BINARY), *args],
            cwd=str(cwd),
            text=True,
            capture_output=True,
        )

    def test_extract_xyz_fixtures_including_nosymm_and_conflicts(self):
        work = self.work / "extract_xyz"
        shutil.copytree(FIXTURES, work, ignore=shutil.ignore_patterns("*.py", "__pycache__"))

        res = self.run_cck(work, "xyz", "-q", "-nt", "4")
        self.assertEqual(res.returncode, 0, msg=res.stderr)

        final_dir = work / "extract_xyz_final_coord"
        running_dir = work / "extract_xyz_running_coord"
        final_xyz = {p.name for p in final_dir.glob("*.xyz")} if final_dir.exists() else set()
        running_xyz = {p.name for p in running_dir.glob("*.xyz")} if running_dir.exists() else set()
        all_xyz = final_xyz | running_xyz

        # Conflicting stems C4-2.log / C4-2.out must keep extension; NoSymm & mixed-case logs extracted
        self.assertIn("C4-2.log.xyz", all_xyz)
        self.assertIn("C4-2.out.xyz", all_xyz)
        self.assertIn("p-terphenyl-NoSymm.xyz", all_xyz)
        self.assertIn("CO2-minus-nosymm.xyz", all_xyz)
        self.assertIn("C5-test.xyz", all_xyz)
        self.assertIn("C6-test.xyz", all_xyz)
        expected_count = sum(1 for p in work.iterdir() if p.is_file() and p.suffix.lower() in {".log", ".out"})
        self.assertEqual(len(all_xyz), expected_count)

    def test_opt_freq_deep_orientation_block(self):
        work = self.work / "opt_freq"
        work.mkdir()
        shutil.copy2(REPO_ROOT / "tests/high_level/mono-bd-step1-3.log", work / "mono.log")

        res = self.run_cck(work, "xyz", "-q")
        self.assertEqual(res.returncode, 0, msg=res.stderr)

        xyz_file = work / "opt_freq_final_coord" / "mono.xyz"
        self.assertTrue(xyz_file.exists())
        lines = xyz_file.read_text().splitlines()
        natoms = int(lines[0].strip())
        self.assertGreater(natoms, 50)
        self.assertEqual(len(lines), natoms + 2)

    def test_error_running_and_truncated_eof_orientation_fallback(self):
        work = self.work / "status_cases"
        work.mkdir()

        # 1. Error job with complete orientation
        (work / "err_job.log").write_text(
            "                         Input orientation:\n"
            " ---------------------------------------------------------------------\n"
            " Center     Atomic      Atomic             Coordinates (Angstroms)\n"
            " Number     Number       Type             X           Y           Z\n"
            " ---------------------------------------------------------------------\n"
            "      1          8           0        0.000000    0.000000    0.117300\n"
            "      2          1           0        0.000000    0.757200   -0.469200\n"
            "      3          1           0        0.000000   -0.757200   -0.469200\n"
            " ---------------------------------------------------------------------\n"
            " Error termination via Lnk1e in l502.exe\n",
            encoding="utf-8",
        )

        # 2. Running job caught mid-write of a second orientation table -> must fall back to step 1!
        (work / "truncated_running.log").write_text(
            "                         Standard orientation:\n"
            " ---------------------------------------------------------------------\n"
            " Center     Atomic      Atomic             Coordinates (Angstroms)\n"
            " Number     Number       Type             X           Y           Z\n"
            " ---------------------------------------------------------------------\n"
            "      1          6           0        1.000000    2.000000    3.000000\n"
            "      2          1           0        1.000000    2.000000    4.090000\n"
            " ---------------------------------------------------------------------\n"
            " SCF Done:  E(RB3LYP) = -40.0 A.U.\n"
            "                         Standard orientation:\n"
            " ---------------------------------------------------------------------\n"
            " Center     Atomic      Atomic             Coordinates (Angstroms)\n"
            " Number     Number       Type             X           Y           Z\n"
            " ---------------------------------------------------------------------\n"
            "      1          6           0        1.100000    2.1",  # truncated mid-line!
            encoding="utf-8",
        )

        res = self.run_cck(work, "xyz", "-q", "-nt", "2")
        self.assertEqual(res.returncode, 0, msg=res.stderr)

        run_dir = work / "status_cases_running_coord"
        self.assertFalse((work / "status_cases_final_coord").exists())
        self.assertTrue((run_dir / "err_job.xyz").exists())
        self.assertTrue((run_dir / "truncated_running.xyz").exists())

        trunc_lines = (run_dir / "truncated_running.xyz").read_text().splitlines()
        self.assertEqual(trunc_lines[0].strip(), "2")
        self.assertIn("1.0000000000", trunc_lines[2])
        self.assertIn("4.0900000000", trunc_lines[3])


if __name__ == "__main__":
    unittest.main()
