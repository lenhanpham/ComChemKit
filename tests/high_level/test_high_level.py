#!/usr/bin/env python3
"""Integration and regression tests for high-kj, high-au, and extract-au; set CCK_BINARY to the cck executable."""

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


def parse_csv_rows(content: str) -> tuple[list[str], list[dict[str, str]]]:
    lines = content.splitlines()
    header_idx = next(i for i, line in enumerate(lines) if line.startswith("Output,"))
    reader = csv.DictReader(io.StringIO("\n".join(lines[header_idx:])))
    return lines[:header_idx], list(reader)


class HighLevelEnergyTests(unittest.TestCase):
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

    def stage_mono_bd_fixture(self) -> tuple[Path, Path]:
        parent = self.work / "mono_bd"
        shutil.copytree(FIXTURES, parent, ignore=shutil.ignore_patterns("*.py", "__pycache__"))
        return parent, parent / "high_energy"

    def test_high_kj_and_high_au_golden_values(self):
        _, high_dir = self.stage_mono_bd_fixture()

        # 1. high-kj (CSV & text)
        res_kj = self.run_cck(high_dir, "high-kj", "-q", "-f", "csv")
        self.assertEqual(res_kj.returncode, 0, msg=res_kj.stderr)
        self.assertEqual(res_kj.stdout, "")

        preamble, rows = parse_csv_rows((high_dir / "high_energy-highLevel-kJ.csv").read_text())
        self.assertTrue(any("Temperature read from ../mono-bd-step1-3.log: 298.150 K." in ln for ln in preamble))
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["Output"], "mono-bd-step1-3.log")
        self.assertAlmostEqual(float(rows[0]["G kJ/mol"]), -6329606.459759, places=5)
        self.assertAlmostEqual(float(rows[0]["G a.u"]), -2410.819264, places=6)
        self.assertAlmostEqual(float(rows[0]["G eV"]), -65601.759223, places=5)
        self.assertAlmostEqual(float(rows[0]["LowFQ"]), -173.81, places=2)
        self.assertEqual(rows[0]["Status"], "DONE")
        self.assertEqual(rows[0]["PhCorr"], "YES")

        self.assertEqual(rows[1]["Output"], "mono-bd-step1-2p4-2.log")
        self.assertAlmostEqual(float(rows[1]["G kJ/mol"]), -6329605.049603, places=5)
        self.assertAlmostEqual(float(rows[1]["G a.u"]), -2410.818727, places=6)
        self.assertEqual(rows[1]["Status"], "DONE")
        self.assertEqual(rows[1]["PhCorr"], "YES")

        # 2. high-au (CSV & text)
        res_au = self.run_cck(high_dir, "high-au", "-q", "-f", "csv")
        self.assertEqual(res_au.returncode, 0, msg=res_au.stderr)
        self.assertEqual(res_au.stdout, "")

        _, au_rows = parse_csv_rows((high_dir / "high_energy-highLevel-au.csv").read_text())
        self.assertEqual(len(au_rows), 2)
        self.assertEqual(au_rows[0]["Output"], "mono-bd-step1-3.log")
        self.assertAlmostEqual(float(au_rows[0]["E high a.u"]), -2411.818453, places=6)
        self.assertAlmostEqual(float(au_rows[0]["E low a.u"]), -2411.000869, places=6)
        self.assertAlmostEqual(float(au_rows[0]["ZPE a.u"]), 1.085328, places=6)
        self.assertAlmostEqual(float(au_rows[0]["TC a.u"]), 0.057347, places=6)
        self.assertAlmostEqual(float(au_rows[0]["TS a.u"]), 0.147450, places=6)
        self.assertAlmostEqual(float(au_rows[0]["H a.u"]), -2410.674833, places=6)
        self.assertAlmostEqual(float(au_rows[0]["G a.u"]), -2410.819264, places=6)
        self.assertEqual(au_rows[0]["PhaseCorr"], "YES")

        # Text format table verification
        res_text = self.run_cck(high_dir, "high-au", "-q")
        self.assertEqual(res_text.returncode, 0, msg=res_text.stderr)
        text_out = (high_dir / "high_energy-highLevel-au.results").read_text()
        self.assertIn("-173.8103", text_out)
        self.assertIn("-174.8247", text_out)

    def test_extract_au_single_file_mode(self):
        parent_dir, _ = self.stage_mono_bd_fixture()
        res = self.run_cck(parent_dir, "extract-au", "-q", "-f", "csv")
        self.assertEqual(res.returncode, 0, msg=res.stderr)
        self.assertEqual(res.stdout, "")

        _, rows = parse_csv_rows((parent_dir / "mono_bd-extract-au.csv").read_text())
        self.assertEqual(len(rows), 2)
        self.assertEqual(rows[0]["Output"], "mono-bd-step1-2p4-2.log")
        self.assertAlmostEqual(float(rows[0]["E a.u"]), -2411.004488, places=6)
        self.assertAlmostEqual(float(rows[0]["ZPE a.u"]), 1.085228, places=6)
        self.assertAlmostEqual(float(rows[0]["G a.u"]), -2410.006837, places=6)
        self.assertEqual(rows[0]["PhaseCorr"], "NO")

    def test_tddft_and_pcm_energy_priority(self):
        tddft_root = REPO_ROOT / "tests" / "marcus" / "example-OSET-tddft"
        parent_dir = self.work / "tddft_parent"
        high_dir = parent_dir / "tddft_high"
        high_dir.mkdir(parents=True)

        for f1 in (tddft_root / "tddft_step_1").glob("*.log"):
            f2 = tddft_root / "tddft_step_2" / f1.name
            if f2.exists():
                shutil.copy2(f1, parent_dir / f1.name)
                shutil.copy2(f2, high_dir / f2.name)

        res = self.run_cck(high_dir, "high-au", "-q", "-f", "csv")
        self.assertEqual(res.returncode, 0, msg=res.stderr)

        _, rows = parse_csv_rows((high_dir / "tddft_high-highLevel-au.csv").read_text())
        by_name = {r["Output"]: r for r in rows}
        self.assertEqual(len(by_name), 4)

        # complex_9a-singlet-plus_init uses PCM/TD-DFT in high-level and CIS/TDA in low-level
        c9_init = by_name["complex_9a-singlet-plus_init.log"]
        self.assertAlmostEqual(float(c9_init["E high a.u"]), -4432.874437, places=6)
        self.assertAlmostEqual(float(c9_init["E low a.u"]), -4430.077987, places=6)
        self.assertAlmostEqual(float(c9_init["G a.u"]), -4432.252177, places=6)
        self.assertEqual(c9_init["PhaseCorr"], "YES")

    def test_thermo_recalculation_temp_and_pressure_triggers(self):
        _, high_dir = self.stage_mono_bd_fixture()

        # -T 300 recalculation
        res_t = self.run_cck(high_dir, "high-au", "-q", "-T", "300")
        self.assertEqual(res_t.returncode, 0, msg=res_t.stderr)
        out_t = (high_dir / "high_energy-highLevel-au.results").read_text()
        self.assertIn("User-specified temperature: 300.000 K", out_t)
        self.assertIn("Low-frequency vibrational treatment: grimme", out_t)
        self.assertIn("-2410.809343", out_t)
        self.assertIn("-2410.808838", out_t)

        # -P 2.0 recalculation (verifies use_input_pressure triggers thermo module)
        res_p = self.run_cck(high_dir, "high-kj", "-q", "-P", "2.0", "-f", "csv")
        self.assertEqual(res_p.returncode, 0, msg=res_p.stderr)
        preamble_p, rows_p = parse_csv_rows((high_dir / "high_energy-highLevel-kJ.csv").read_text())
        self.assertTrue(any("Low-frequency vibrational treatment: grimme" in ln for ln in preamble_p))
        # At higher gas-phase reference pressure P=2 atm, recalculated G differs from 1 atm default
        self.assertNotAlmostEqual(float(rows_p[0]["G a.u"]), -2410.819264, places=4)

    def test_synthetic_clr_status_out_extension_and_multithreaded_determinism(self):
        parent_dir = self.work / "synth_parent"
        high_dir = parent_dir / "synth_high"
        high_dir.mkdir(parents=True)

        parent_template = (
            " Entering Gaussian System\r\n"
            " SCF Done:  E(RB3LYP) =  -100.00000000     A.U. after   10 cycles\r\n"
            " Frequencies --    42.5000   120.0000   350.0000\r\n"
            " Temperature   298.150 Kelvin.  Pressure   1.00000 Atm.\r\n"
            " Zero-point correction=                           0.050000 (Hartree/Particle)\r\n"
            " Thermal correction to Energy=                    0.055000\r\n"
            " Thermal correction to Enthalpy=                  0.056000\r\n"
            " Thermal correction to Gibbs Free Energy=         0.025000\r\n"
            " Normal termination of Gaussian 16.\r\n"
        )

        # 1. CLR priority + .OUT uppercase extension + no trailing newline + DONE
        for idx in range(12):
            ext = ".OUT" if idx % 2 == 0 else ".log"
            name = f"mol_{idx:02d}{ext}"
            (parent_dir / name).write_text(parent_template, encoding="utf-8")
            e_clr = -100.500000 - idx * 0.01
            high_content = (
                " # B3LYP/def2TZVP scrf=(smd,solvent=water)\r\n"
                " SCF Done:  E(RB3LYP) =  -100.10000000     A.U. after   10 cycles\r\n"
                f" Total energy after correction =  {e_clr:.8f}\r\n"
                " Error on total polarization charges = 0.01234\r\n"
                " Normal termination of Gaussian 16"  # intentionally no trailing newline
            )
            (high_dir / name).write_text(high_content, encoding="utf-8")

        # Add one genuine ERROR job and one UNDONE job
        (parent_dir / "err_job.log").write_text(parent_template, encoding="utf-8")
        (high_dir / "err_job.log").write_text(
            " SCF Done:  E(RB3LYP) =  -100.20000000     A.U. after   10 cycles\n"
            " Error termination via Lnk1e in l502.exe\n",
            encoding="utf-8",
        )

        (parent_dir / "undone_job.log").write_text(parent_template, encoding="utf-8")
        (high_dir / "undone_job.log").write_text(
            " SCF Done:  E(RB3LYP) =  -100.30000000     A.U. after   10 cycles\n"
            " Convergence criterion not met.\n",
            encoding="utf-8",
        )

        res_nt1 = self.run_cck(high_dir, "high-kj", "-q", "-nt", "1", "-f", "csv")
        self.assertEqual(res_nt1.returncode, 0, msg=res_nt1.stderr)
        self.assertEqual(res_nt1.stdout, "")  # quiet mode must stay completely silent
        csv_nt1 = (high_dir / "synth_high-highLevel-kJ.csv").read_text()

        res_nt4 = self.run_cck(high_dir, "high-kj", "-q", "-nt", "4", "-f", "csv")
        self.assertEqual(res_nt4.returncode, 0, msg=res_nt4.stderr)
        self.assertEqual(res_nt4.stdout, "")
        csv_nt4 = (high_dir / "synth_high-highLevel-kJ.csv").read_text()

        self.assertEqual(csv_nt1, csv_nt4)

        _, rows = parse_csv_rows(csv_nt4)
        by_name = {r["Output"]: r for r in rows}
        self.assertEqual(len(by_name), 14)
        self.assertEqual(by_name["mol_00.OUT"]["Status"], "DONE")
        self.assertEqual(by_name["mol_00.OUT"]["PhCorr"], "YES")
        self.assertEqual(by_name["err_job.log"]["Status"], "ERROR")
        self.assertEqual(by_name["undone_job.log"]["Status"], "UNDONE")


if __name__ == "__main__":
    unittest.main()
