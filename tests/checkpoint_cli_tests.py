#!/usr/bin/env python3
"""End-to-end CLI tests for Scalar checkpointing, resume and atomic output."""

import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

KNOWN_PI_PREFIX = (
    "3.14159265358979323846264338327950288419716939937510"
    "58209749445923078164062862089986280348253421170679"
)


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    sys.exit(1)


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} SCALAR_BINARY", file=sys.stderr)
        return 2

    scalar = str(Path(sys.argv[1]).resolve())
    if not Path(scalar).is_file():
        fail(f"scalar binary not found: {scalar}")

    def run(args, timeout=120):
        return subprocess.run(
            [scalar] + args,
            capture_output=True,
            text=True,
            timeout=timeout,
            cwd=tmp,
        )

    def collect(process, label):
        try:
            return process.communicate(timeout=120)
        except subprocess.TimeoutExpired:
            process.kill()
            process.communicate()
            fail(f"{label} exceeded the hard 120-second limit and was terminated")

    with tempfile.TemporaryDirectory(prefix="scalar-cli-tests-") as tmp:
        root = Path(tmp)

        # -----------------------------------------------------------------
        # 1. Normal computation and atomic output.
        # -----------------------------------------------------------------
        normal = root / "normal.txt"
        result = run(["pi", "--digits", "2000", "--output", str(normal), "--progress"])
        if result.returncode != 0:
            fail(f"normal computation failed: {result.stderr}")
        text = normal.read_text().strip()
        if not text.startswith(KNOWN_PI_PREFIX):
            fail("normal output does not start with the known pi prefix")
        if len(text) != 2 + 2000:
            fail(f"normal output has unexpected length {len(text)}")
        if (root / "normal.txt.tmp").exists():
            fail("temporary output file was left behind after success")

        # -----------------------------------------------------------------
        # 2. Interrupted computation creates a checkpoint.
        # -----------------------------------------------------------------
        digits = 200000
        interrupted_out = root / "interrupted.txt"
        checkpoint = root / "interrupted.txt.ckpt"

        process = subprocess.Popen(
            [
                scalar,
                "pi",
                "--digits",
                str(digits),
                "--output",
                str(interrupted_out),
                "--checkpoint-path",
                str(checkpoint),
                "--checkpoint-interval",
                "1",
                "--progress",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            cwd=tmp,
        )
        # Wait for the first persisted chunk rather than relying on a fixed
        # delay; optimized builds may finish small runs before that delay.
        deadline = time.monotonic() + 10
        while not checkpoint.is_file() and process.poll() is None:
            if time.monotonic() >= deadline:
                process.kill()
                process.communicate()
                fail("interrupted run did not write its first checkpoint in time")
            time.sleep(0.005)
        if process.poll() is not None:
            _, stderr = collect(process, "interrupted Chudnovsky run")
            fail(f"computation finished before interruption: {stderr}")
        process.send_signal(signal.SIGINT)
        _, stderr = collect(process, "interrupted Chudnovsky run")

        if process.returncode != 3:
            fail(f"interrupted run exited with {process.returncode}, expected 3: {stderr}")
        if "computation interrupted" not in stderr:
            fail(f"interrupted run did not report interruption: {stderr}")
        if "checkpoint saved at" not in stderr:
            fail(f"interrupted run did not report a saved checkpoint: {stderr}")
        if not checkpoint.is_file() or checkpoint.stat().st_size == 0:
            fail("interrupted run did not create a non-empty checkpoint")
        if interrupted_out.exists():
            fail("interrupted run must not leave a final output file")

        # Keep a copy for the incompatibility tests below.
        incompatible_checkpoint = root / "valid-config.ckpt"
        shutil.copyfile(checkpoint, incompatible_checkpoint)

        # -----------------------------------------------------------------
        # 3. Fresh reference result for numerical equality.
        # -----------------------------------------------------------------
        fresh = root / "fresh.txt"
        result = run(["pi", "--digits", str(digits), "--output", str(fresh)])
        if result.returncode != 0:
            fail(f"fresh reference computation failed: {result.stderr}")

        # -----------------------------------------------------------------
        # 4. Successful resume from the checkpoint.
        # -----------------------------------------------------------------
        result = run(
            [
                "pi",
                "--digits",
                str(digits),
                "--output",
                str(interrupted_out),
                "--checkpoint-path",
                str(checkpoint),
                "--checkpoint-interval",
                "8",
                "--progress",
                "--resume",
            ]
        )
        if result.returncode != 0:
            fail(f"resume failed: {result.stderr}")
        if "Resumed from checkpoint" not in result.stderr:
            fail(f"resume did not report loading the checkpoint: {result.stderr}")
        if interrupted_out.read_text() != fresh.read_text():
            fail("resumed result differs from uninterrupted result")
        if checkpoint.exists():
            fail("checkpoint was not removed after successful resume")

        # -----------------------------------------------------------------
        # 5. Corrupted checkpoint handling and existing-output preservation.
        # -----------------------------------------------------------------
        corrupt = root / "corrupt.ckpt"
        corrupt.write_text("this is not a checkpoint")
        preserved = root / "preserved.txt"
        preserved.write_text("KEEP-ME")
        result = run(
            [
                "pi",
                "--digits",
                "1000",
                "--output",
                str(preserved),
                "--checkpoint-path",
                str(corrupt),
                "--resume",
            ]
        )
        if result.returncode != 2:
            fail(f"corrupted checkpoint exited with {result.returncode}, expected 2")
        if "invalid or corrupted" not in result.stderr:
            fail(f"corrupted checkpoint was not reported clearly: {result.stderr}")
        if preserved.read_text() != "KEEP-ME":
            fail("existing output file was modified after a failed run")

        # -----------------------------------------------------------------
        # 6. Incompatible precision/configuration handling.
        # -----------------------------------------------------------------
        other_digits = digits // 2
        incompatible_out = root / "incompatible.txt"
        incompatible_out.write_text("KEEP-ME")
        result = run(
            [
                "pi",
                "--digits",
                str(other_digits),
                "--output",
                str(incompatible_out),
                "--checkpoint-path",
                str(incompatible_checkpoint),
                "--resume",
            ]
        )
        if result.returncode != 2:
            fail(f"incompatible precision exited with {result.returncode}, expected 2")
        if "incompatible" not in result.stderr:
            fail(f"incompatible precision was not reported clearly: {result.stderr}")
        if incompatible_out.read_text() != "KEEP-ME":
            fail("output file changed after incompatible-precision failure")

        parallel_out = root / "parallel-incompatible.txt"
        parallel_out.write_text("KEEP-ME")
        result = run(
            [
                "pi",
                "--digits",
                str(digits),
                "--output",
                str(parallel_out),
                "--checkpoint-path",
                str(incompatible_checkpoint),
                "--resume",
                "--parallel",
            ]
        )
        if result.returncode != 2:
            fail(f"incompatible parallel config exited with {result.returncode}, expected 2")
        if "incompatible" not in result.stderr:
            fail(f"incompatible parallel config was not reported clearly: {result.stderr}")
        if parallel_out.read_text() != "KEEP-ME":
            fail("output file changed after incompatible-config failure")

        # -----------------------------------------------------------------
        # 6b. A plain run (no --resume) ignores a leftover checkpoint.
        # -----------------------------------------------------------------
        plain_out = root / "plain.txt"
        result = run(
            [
                "pi",
                "--digits",
                str(other_digits),
                "--output",
                str(plain_out),
                "--checkpoint-path",
                str(incompatible_checkpoint),
                "--checkpoint-interval",
                "8",
                "--progress",
            ]
        )
        if result.returncode != 0:
            fail(f"plain run with a leftover checkpoint failed: {result.stderr}")
        if "Resumed from checkpoint" in result.stderr:
            fail("plain run without --resume unexpectedly resumed")
        if not plain_out.is_file():
            fail("plain run did not produce output")
        if not plain_out.read_text().startswith(KNOWN_PI_PREFIX):
            fail("plain run output is not pi")
        if incompatible_checkpoint.exists():
            fail("plain run did not clean up its checkpoint on success")

        # -----------------------------------------------------------------
        # 7. Master mode runs the Chudnovsky pipeline with parallel support.
        master_out = root / "master.txt"
        result = run(
            [
                "pi",
                "--algorithm",
                "master",
                "--digits",
                "200",
                "--parallel",
                "--output",
                str(master_out),
            ]
        )
        if result.returncode != 0:
            fail(f"parallel master computation failed: {result.stderr}")
        if not master_out.read_text().startswith(KNOWN_PI_PREFIX):
            fail("master output does not start with known pi digits")

        rounded_master = root / "master-rounded.txt"
        result = run(
            [
                "pi",
                "--algorithm",
                "master",
                "--digits",
                "20",
                "--round",
                "--output",
                str(rounded_master),
            ]
        )
        if result.returncode != 0:
            fail(f"rounded master computation failed: {result.stderr}")

        # Interrupt a Master run and confirm its Chudnovsky checkpoint resumes.
        master_resume_out = root / "master-resumed.txt"
        master_checkpoint = root / "master-resume.ckpt"
        process = subprocess.Popen(
            [
                scalar,
                "pi",
                "--algorithm",
                "master",
                "--digits",
                str(digits),
                "--output",
                str(master_resume_out),
                "--checkpoint-path",
                str(master_checkpoint),
                "--checkpoint-interval",
                "1",
                "--progress",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            cwd=tmp,
        )
        deadline = time.monotonic() + 10
        while not master_checkpoint.is_file() and process.poll() is None:
            if time.monotonic() >= deadline:
                process.kill()
                process.communicate()
                fail("master run did not write its first checkpoint in time")
            time.sleep(0.005)
        if process.poll() is not None:
            _, stderr = collect(process, "interrupted master run")
            fail(f"master computation finished before interruption: {stderr}")
        process.send_signal(signal.SIGTERM)
        _, stderr = collect(process, "interrupted master run")
        if process.returncode != 3:
            fail(f"master interrupt exited with {process.returncode}, expected 3: {stderr}")
        if "checkpoint saved at" not in stderr or not master_checkpoint.is_file():
            fail(f"master interrupt did not save a checkpoint: {stderr}")

        result = run(
            [
                "pi",
                "--algorithm",
                "master",
                "--digits",
                str(digits),
                "--output",
                str(master_resume_out),
                "--checkpoint-path",
                str(master_checkpoint),
                "--checkpoint-interval",
                "1",
                "--progress",
                "--resume",
            ],
            timeout=120,
        )
        if result.returncode != 0:
            fail(f"master resume failed: {result.stderr}")
        if "Resumed from checkpoint" not in result.stderr:
            fail(f"master resume did not report loading its checkpoint: {result.stderr}")
        if master_resume_out.read_text() != fresh.read_text():
            fail("resumed master result differs from the uninterrupted result")
        if master_checkpoint.exists():
            fail("master checkpoint was not removed after success")

        # 8. Existing verifier CLI still works.
        # -----------------------------------------------------------------
        sentinel_checkpoint = root / "scalar-checkpoint.ckpt"
        sentinel_checkpoint.write_bytes(b"preserve-me")
        result = run(["verify-pi", str(fresh), "--digits", str(digits)])
        if result.returncode != 0:
            fail(f"verify-pi regression failed: {result.stderr}")
        if sentinel_checkpoint.read_bytes() != b"preserve-me":
            fail("verify-pi modified the default checkpoint path")
        rounded = run(["verify-pi", str(fresh), "--digits", "3", "--round"])
        if rounded.returncode != 0:
            fail(f"verify-pi --round failed when rounding up: {rounded.stderr}")

        print("Checkpoint CLI tests passed.")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
