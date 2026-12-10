#!/usr/bin/env python3
"""Regression tests for cck done, errors, pcm, imode, and check-all commands."""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

CCK = Path(os.environ.get("CCK_BINARY") or sys.argv[1]).resolve()


def run_cck(cwd: Path, args: list[str]) -> subprocess.CompletedProcess:
    res = subprocess.run(
        [str(CCK)] + args,
        cwd=str(cwd),
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        raise AssertionError(
            f"cck {' '.join(args)} failed (rc={res.returncode}):\n"
            f"STDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )
    return res


def test_done():
    with tempfile.TemporaryDirectory(prefix="cck_test_done_") as td:
        root = Path(td)
        (root / "ok.log").write_text("Step 1\n Normal termination of Gaussian 16.\n")
        (root / "ok.chk").write_text("chk")
        (root / "ok.gau").write_text("gau")
        (root / "running.log").write_text("SCF Done: E = -100.0\n" * 50)
        (root / "err.log").write_text("Error termination via Lnk1e.\n")

        res = run_cck(root, ["done", "-nt", "2"])
        assert "Total execution time:" in res.stdout, res.stdout

        done_dir = root / f"{root.name}-done"
        assert (done_dir / "ok.log").exists()
        assert (done_dir / "ok.chk").exists()
        assert (done_dir / "ok.gau").exists()
        assert (root / "running.log").exists()
        assert (root / "err.log").exists()


def test_errors():
    with tempfile.TemporaryDirectory(prefix="cck_test_errors_") as td:
        root = Path(td)
        (root / "real_err.log").write_text(
            "Convergence failure.\n Error termination via Lnk1e in l502.exe.\n"
        )
        (root / "real_err.chk").write_text("chk")
        # "Error on" must be excluded by bash-compatible rule
        (root / "err_on.log").write_text(
            "Error on Z-matrix card\n Error termination via Lnk1e.\n"
        )
        (root / "ok.log").write_text("Normal termination of Gaussian 16.\n")
        (root / "running.log").write_text("Cycle 1\nCycle 2\n")

        res = run_cck(root, ["errors", "-nt", "2"])
        assert "Total execution time:" in res.stdout, res.stdout

        err_dir = root / "errorJobs"
        assert (err_dir / "real_err.log").exists()
        assert (err_dir / "real_err.chk").exists()
        assert not (err_dir / "err_on.log").exists()
        assert (root / "err_on.log").exists()
        assert (root / "ok.log").exists()
        assert (root / "running.log").exists()


def test_pcm():
    with tempfile.TemporaryDirectory(prefix="cck_test_pcm_") as td:
        root = Path(td)
        (root / "pcm_fail.log").write_text(
            "PCM setup\n failed in PCMMkU\n Error termination.\n"
        )
        (root / "pcm_fail.chk").write_text("chk")
        (root / "normal.log").write_text("Normal termination of Gaussian 16.\n")

        res = run_cck(root, ["pcm", "-nt", "2"])
        assert "Total execution time:" in res.stdout, res.stdout

        pcm_dir = root / "PCMMkU"
        assert (pcm_dir / "pcm_fail.log").exists()
        assert (pcm_dir / "pcm_fail.chk").exists()
        assert (root / "normal.log").exists()


def test_imode_and_chunk_boundary():
    with tempfile.TemporaryDirectory(prefix="cck_test_imode_") as td:
        root = Path(td)
        # Positive frequencies only
        (root / "min.log").write_text(
            " Harmonic frequencies\n"
            " Frequencies --    15.2300                28.4100               102.5000\n"
            " Normal termination of Gaussian 16.\n"
        )
        # Imaginary frequency near end
        (root / "ts.log").write_text(
            " Harmonic frequencies\n"
            " Frequencies --   -42.1500                15.2300                28.4100\n"
            " Normal termination of Gaussian 16.\n"
        )
        (root / "ts.chk").write_text("chk")

        # Imaginary frequency deliberately straddling a 128 KB chunk boundary from EOF
        marker = " Frequencies --   -123.4500   50.0000   99.0000\n"
        # Place the marker so the 128 KB boundary from EOF cuts right through "Frequencies --"
        trailing = "X" * 79 + "\n"
        # 128 * 1024 = 131072 bytes; make trailing bytes ~ 131065 so boundary falls inside marker
        repeat_count = (131072 - 10) // len(trailing)
        tail_pad = trailing * repeat_count
        (root / "boundary_ts.log").write_text(
            "Header line\n" + marker + tail_pad
        )

        # No frequencies at all
        (root / "sp.log").write_text("SCF Done: E = -40.5\n" * 200)

        res = run_cck(root, ["imode", "-nt", "2"])
        assert "Total execution time:" in res.stdout, res.stdout

        im_dir = root / f"{root.name}-imaginary_freqs"
        assert (im_dir / "ts.log").exists()
        assert (im_dir / "ts.chk").exists()
        assert (im_dir / "boundary_ts.log").exists()
        assert (root / "min.log").exists()
        assert (root / "sp.log").exists()


def test_check_all_and_pcm_boundary():
    with tempfile.TemporaryDirectory(prefix="cck_test_all_") as td:
        root = Path(td)
        (root / "comp.log").write_text("Normal termination of Gaussian 16.\n")
        (root / "err.log").write_text("Error termination via Lnk1e.\n")
        (root / "run.log").write_text("SCF cycle 1\n" * 50)

        # PCM failure earlier in file, straddling 128 KB boundary from EOF, without Error in last 10 lines
        trailing = "Y" * 79 + "\n"
        repeat_count = (131072 - 8) // len(trailing)
        (root / "pcm_deep.log").write_text(
            "Start\n failed in PCMMkU\n" + trailing * repeat_count
        )

        res = run_cck(root, ["check", "-nt", "2"])
        assert "Total execution time:" in res.stdout, res.stdout

        assert (root / f"{root.name}-done" / "comp.log").exists()
        assert (root / "errorJobs" / "err.log").exists()
        assert (root / "PCMMkU" / "pcm_deep.log").exists()
        assert (root / "run.log").exists()


def main():
    test_done()
    test_errors()
    test_pcm()
    test_imode_and_chunk_boundary()
    test_check_all_and_pcm_boundary()
    print("All checker tests passed!")


if __name__ == "__main__":
    main()
