#!/usr/bin/env python3
"""Diff Scalar's 1M digits against EXTERNAL second sources.

This is the check that the full 1,000,000 digits (not just the first
1,000) are right, against sources that owe nothing to this repo:

* pi2e world-record file (y-cruncher): Peter Trüb's 22.4-trillion-digit
  computation (y-cruncher 0.7.1, 2016). Download:
    curl -o pi_dec_1m.txt \\
      https://pi2e.ch/blog/wp-content/uploads/2017/03/pi_dec_1m.txt
  Format: "3." followed by 1,000,000 digits, no separators.

* OEIS A000796 b-file (decimal expansion of pi), 20,000 digits:
    curl -o b000796.txt https://oeis.org/A000796/b000796.txt
  Format: lines "n a(n)"; a(1) = 3.

Usage:
    python3 fixtures/check_external.py PI_DEC_1M [OEIS_BFILE] [CLI_OUTPUT]

Compares the normalized digit strings (no decimal point) against
fixtures/pi_1000000.txt, prints lengths and SHA-256s, and exits
non-zero on any mismatch.
"""

import hashlib
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIXTURE = (HERE / "pi_1000000.txt").read_text().strip()


def digest(s: str) -> str:
    return hashlib.sha256(s.encode()).hexdigest()


def check(name: str, candidate: str) -> bool:
    # Full-length sources must equal the fixture exactly; the OEIS
    # b-file (20,000 digits) must equal its prefix.
    full = len(candidate) == len(FIXTURE)
    matches = candidate == FIXTURE[: len(candidate)]
    ok = matches and (full or name.startswith("OEIS"))
    print(f"{name}: len={len(candidate)} sha256={digest(candidate)} match={ok}")
    return ok


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    ok = True
    print(f"fixture: len={len(FIXTURE)} sha256={digest(FIXTURE)}")

    pi2e = Path(sys.argv[1]).read_text().strip().replace(".", "")
    ok &= check("pi2e/y-cruncher 1M", pi2e)

    if len(sys.argv) > 2:
        oeis = "".join(
            line.split()[1]
            for line in Path(sys.argv[2]).read_text().splitlines()
            if line.strip() and line.split()[0].isdigit()
        )
        ok &= check("OEIS A000796 b-file", oeis)

    if len(sys.argv) > 3:
        cli = Path(sys.argv[3]).read_text().strip().split()[0].replace(".", "")
        ok &= check("CLI output 1M", cli)

    print("ALL MATCH" if ok else "MISMATCH FOUND")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
