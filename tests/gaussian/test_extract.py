#!/usr/bin/env python3
"""Integration tests for default `cck extract`; set CCK_BINARY to the cck executable."""

import csv
import io
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

FIXTURES = Path(__file__).resolve().parent
REPO_ROOT = FIXTURES.parent.parent
BINARY = Path(os.environ.get("CCK_BINARY", REPO_ROOT / "build/bin/cck")).resolve()


def parse_csv_rows(content: str) -> list[dict[str, str]]:
    lines = content.splitlines()
    header_idx = next(i for i, line in enumerate(lines) if line.startswith("Output,"))
    return list(csv.DictReader(io.StringIO("\n".join(lines[header_idx:]))))


class ExtractCommandTests(unittest.TestCase):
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

    def test_gaussian_extract_csv_and_multithreaded_determinism(self):
        work = self.work / "gau"
        shutil.copytree(FIXTURES, work, ignore=shutil.ignore_patterns("*.py", "*.results", "*.csv"))

        r1 = self.run_cck(work, "extract", "-q", "-nt", "1", "-f", "csv")
        self.assertEqual(r1.returncode, 0, msg=r1.stderr)
        rows1 = parse_csv_rows((work / "gau.csv").read_text())

        r4 = self.run_cck(work, "extract", "-q", "-nt", "4", "-f", "csv")
        self.assertEqual(r4.returncode, 0, msg=r4.stderr)
        rows4 = parse_csv_rows((work / "gau.csv").read_text())

        self.assertEqual(rows1, rows4)
        self.assertGreaterEqual(len(rows4), 5)
        by_name = {r["Output"]: r for r in rows4}
        self.assertEqual(by_name["BIH-conformers-1.log"]["Status"], "DONE")
        self.assertAlmostEqual(float(by_name["to-10-step-1-TS.log"]["Low FC"]), -291.61, delta=500.0)

    def test_orca_and_qchem_program_detection(self):
        for sub, expected_file in (("orca", "Orca-C2v-water.out"), ("qchem", "QChem-C2H4.out")):
            work = self.work / sub
            shutil.copytree(REPO_ROOT / "tests" / sub, work, ignore=shutil.ignore_patterns("*.results", "*.csv"))
            res = self.run_cck(work, "extract", "-q", "-f", "csv")
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            rows = parse_csv_rows((work / f"{sub}.csv").read_text())
            by_name = {r["Output"]: r for r in rows}
            self.assertIn(expected_file, by_name)
            self.assertEqual(by_name[expected_file]["Status"], "DONE")

    def test_default_no_args_runs_extract(self):
        work = self.work / "gau_default"
        shutil.copytree(FIXTURES, work, ignore=shutil.ignore_patterns("*.py", "*.results", "*.csv"))

        res = self.run_cck(work)
        self.assertEqual(res.returncode, 0, msg=res.stderr)
        self.assertIn("Running default EXTRACT command", res.stdout)
        self.assertTrue((work / "gau_default.results").exists())


if __name__ == "__main__":
    unittest.main()
