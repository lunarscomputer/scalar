#!/usr/bin/env python3
"""Generate reference pi digits INDEPENDENTLY of the Rust code.

This is a straightforward Python (arbitrary-precision builtins) binary-
splitting Chudnovsky implementation, written directly from the formulas
in the spec. It is intentionally a separate code path from the Rust
implementation so that agreement between them is meaningful evidence of
correctness (see fixtures/README.md for provenance and checksums).

Usage: python3 fixtures/generate_reference.py [DECIMALS ...]
Writes fixtures/pi_<DECIMALS>.txt  (digit string without the decimal
point: "3" followed by DECIMALS digits) and refreshes
fixtures/checksums.sha256 for the sizes it generated.
"""

import hashlib
import math
import sys
from pathlib import Path

sys.set_int_max_str_digits(2_000_000)  # pi_1000000 needs 1,000,001 digits

HERE = Path(__file__).resolve().parent
DIGITS_PER_TERM = 14.181647462725477  # log10(640320^3 / 1728) ~= 14.1816
GUARD_DIGITS = 20


def bs(lo: int, hi: int):
    """(P, Q, T) for terms [lo, hi) by binary splitting."""
    if hi - lo == 1:
        if lo == 0:
            return (1, 1, 13591409)
        p = (6 * lo - 5) * (2 * lo - 1) * (6 * lo - 1)
        q = (lo ** 3) * (640320 ** 3) // 24
        t = p * (13591409 + 545140134 * lo)
        if lo % 2:
            t = -t
        return (p, q, t)
    mid = (lo + hi) // 2
    p_left, q_left, t_left = bs(lo, mid)
    p_right, q_right, t_right = bs(mid, hi)
    return (
        p_left * p_right,
        q_left * q_right,
        t_left * q_right + p_left * t_right,
    )


def pi_digits(decimals: int) -> str:
    """Digit string (no point) with `decimals` digits after the point."""
    if decimals == 0:
        return "3"
    total = decimals + GUARD_DIGITS
    terms = int(math.ceil(total / DIGITS_PER_TERM)) + 1
    _, q, t = bs(0, terms)
    scale = 10 ** total
    sqrt10005_scaled = math.isqrt(10005 * scale * scale)
    pi_scaled = 426880 * sqrt10005_scaled * q // t
    digits = str(pi_scaled // 10 ** GUARD_DIGITS)
    assert len(digits) == decimals + 1, (len(digits), decimals)
    return digits


def main() -> int:
    sizes = [int(a) for a in sys.argv[1:]] or [1000, 10000, 100000]
    checksums = {}
    existing = HERE / "checksums.sha256"
    if existing.exists():
        for line in existing.read_text().splitlines():
            if line.strip():
                name, digest = line.split()
                checksums[name] = digest
    for decimals in sizes:
        digits = pi_digits(decimals)
        name = f"pi_{decimals}.txt"
        (HERE / name).write_text(digits + "\n")
        digest = hashlib.sha256(digits.encode()).hexdigest()
        checksums[name] = digest
        print(f"{name}: {decimals + 1} chars sha256={digest}")
    ordered = sorted(checksums, key=lambda n: int(n.removeprefix("pi_").removesuffix(".txt")))
    existing.write_text("".join(f"{n}  {checksums[n]}\n" for n in ordered))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
