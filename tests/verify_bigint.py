#!/usr/bin/env python3
"""Deterministic differential verification of scalar's BigInt oracle.

The C++ executable reads one operation per line and writes one result per
line.  Python's built-in arbitrary-precision integers provide an independent
oracle.  No C++ arithmetic result is trusted without comparison.
"""

from __future__ import annotations

import argparse
import math
import random
import subprocess
import sys
from dataclasses import dataclass

if hasattr(sys, "set_int_max_str_digits"):
    sys.set_int_max_str_digits(0)

LIMB_BITS = 32


@dataclass
class Case:
    line: str
    operation: str
    operands: tuple[int, ...]
    expected: object


def trunc_div(a: int, b: int) -> tuple[int, int]:
    """Truncating division matching scalar's documented semantics."""
    q = abs(a) // abs(b)
    if (a < 0) != (b < 0):
        q = -q
    r = a - q * b
    return q, r


def bits_for(limbs: int) -> int:
    return limbs * LIMB_BITS


def dense(rng: random.Random, limbs: int) -> int:
    if limbs == 0:
        return 0
    bits = bits_for(limbs)
    return rng.getrandbits(bits) | (1 << (bits - 1))


def all_ones(limbs: int) -> int:
    if limbs == 0:
        return 0
    return (1 << bits_for(limbs)) - 1


def sparse(limbs: int) -> int:
    if limbs == 0:
        return 0
    return (1 << (bits_for(limbs) - 1)) | 1


def alternating(limbs: int) -> int:
    if limbs == 0:
        return 0
    bits = bits_for(limbs)
    value = 0
    for bit in range(bits - 1, -1, -1):
        if bit % 2 == (bits - 1) % 2:
            value |= 1 << bit
    return value


def short(value: int, limit: int = 160) -> str:
    text = str(value)
    if len(text) <= limit:
        return text
    return f"{text[:limit]}...({len(text)} digits)"


def add_case(cases: list[Case], line: str, operation: str,
             operands: tuple[int, ...], expected: object) -> None:
    cases.append(Case(line, operation, operands, expected))


def build_cases(seed: int, quick: bool) -> list[Case]:
    rng = random.Random(seed)
    cases: list[Case] = []

    sizes = [1, 2, 3, 4, 8, 16, 32, 64, 96, 128, 256, 512, 1024]
    if not quick:
        sizes.append(2048)

    shapes = [
        ("dense", lambda n: dense(rng, n)),
        ("ones", all_ones),
        ("sparse", sparse),
        ("alternating", alternating),
    ]

    # Multiplication, addition, subtraction, and division at many sizes.
    for limbs in sizes:
        for shape_a, make_a in shapes:
            for shape_b, make_b in shapes:
                if quick and shape_a != "dense" and shape_b != "dense":
                    continue
                a = make_a(limbs)
                b = make_b(limbs)

                for sign_a, sign_b in ((1, 1), (-1, 1), (-1, -1)):
                    sa = sign_a * a
                    sb = sign_b * b

                    add_case(
                        cases, f"add {sa} {sb}", "add", (sa, sb), sa + sb
                    )
                    add_case(
                        cases, f"sub {sa} {sb}", "sub", (sa, sb), sa - sb
                    )
                    add_case(
                        cases, f"mul {sa} {sb}", "mul", (sa, sb), sa * sb
                    )

                q, r = trunc_div(a, b)
                add_case(
                    cases, f"divmod {a} {b}", "divmod", (a, b), (q, r)
                )
                q, r = trunc_div(-a, b)
                add_case(
                    cases, f"divmod {-a} {b}", "divmod", (-a, b), (q, r)
                )
                q, r = trunc_div(a, -b)
                add_case(
                    cases, f"divmod {a} {-b}", "divmod", (a, -b), (q, r)
                )

    # Deliberately unbalanced operand pairs, including the chunked path.
    unbalanced = [
        (1, 2048), (2, 2048), (3, 512), (7, 1000),
        (16, 2048), (37, 1024), (95, 96), (96, 97),
        (100, 2000), (511, 512), (512, 2048),
        (1, 2049), (64, 2049), (2049, 2049),
        (1000, 100), (2048, 16), (2048, 1),
    ]
    for small, large in unbalanced:
        a = dense(rng, large)
        b = dense(rng, small)
        add_case(cases, f"mul {a} {b}", "mul", (a, b), a * b)
        add_case(cases, f"mul {-a} {b}", "mul", (-a, b), (-a) * b)
        q, r = trunc_div(a, b)
        add_case(cases, f"divmod {a} {b}", "divmod", (a, b), (q, r))

    # Values around limb boundaries and powers of two.
    boundary = [0, 1, 2, 3, 0xFFFFFFFF, 0x100000000,
                0xFFFFFFFFFFFFFFFF, 1 << 63, (1 << 64) - 1]
    for a in boundary:
        for b in boundary:
            if b == 0:
                continue
            add_case(cases, f"add {a} {b}", "add", (a, b), a + b)
            add_case(cases, f"sub {a} {b}", "sub", (a, b), a - b)
            add_case(cases, f"mul {a} {b}", "mul", (a, b), a * b)
            q, r = trunc_div(a, b)
            add_case(cases, f"divmod {a} {b}", "divmod", (a, b), (q, r))
            add_case(cases, f"cmp {a} {b}", "cmp", (a, b),
                     (a > b) - (a < b))

    # Signed shifts, including negative operands and floor semantics.
    shift_inputs = [0, 1, -1, 7, -7, 8, -8, 31, -31,
                    dense(rng, 1), -dense(rng, 1),
                    dense(rng, 8), -dense(rng, 8),
                    dense(rng, 64), -dense(rng, 64),
                    dense(rng, 256), -dense(rng, 256)]
    shifts = [0, 1, 2, 31, 32, 33, 63, 64, 127, 1000]
    for value in shift_inputs:
        for shift in shifts:
            add_case(cases, f"shl {value} {shift}", "shl",
                     (value, shift), value << shift)
            add_case(cases, f"shr {value} {shift}", "shr",
                     (value, shift), value >> shift)

    # Exponentiation.
    pow_bases = [0, 1, -1, 2, -2, 3, 10, -10,
                 (1 << 64), dense(rng, 4), -all_ones(4),
                 dense(rng, 16), -dense(rng, 16)]
    pow_exponents = [0, 1, 2, 3, 5, 17]
    for base in pow_bases:
        for exponent in pow_exponents:
            add_case(cases, f"pow {base} {exponent}", "pow",
                     (base, exponent), pow(base, exponent))

    # Integer square root, including non-squares and perfect squares.
    sqrt_inputs: list[int] = []
    for limbs in [1, 2, 3, 4, 8, 16, 32, 64, 128, 256, 512, 1024]:
        sqrt_inputs.extend([
            dense(rng, limbs),
            all_ones(limbs),
            sparse(limbs),
        ])
        root = dense(rng, max(1, limbs // 2))
        sqrt_inputs.append(root * root)
        sqrt_inputs.append(root * root - 1 if root > 0 else 0)

    # Reciprocal-path threshold boundaries and the recursive 65537-bit seed.
    for root in [1 << 2046, 1 << 2047, 1 << 2048, 1 << 32768]:
        square = root * root
        sqrt_inputs.extend([square - 1, square, square + 1])
    sqrt_inputs.append(all_ones(2049))
    for value in sqrt_inputs:
        add_case(cases, f"isqrt {value}", "isqrt", (value,),
                 math.isqrt(value))

    # Small-integer operations.
    small_values = [0, 1, 2, 3, 1000, 999_999_999, 1_000_000_000,
                    0x7FFFFFFF, 0x80000000, 0xFFFFFFFF]
    small_inputs = [0, 1, -1, 2, -2, 0xFFFFFFFF, -0xFFFFFFFF,
                    dense(rng, 1), -dense(rng, 1),
                    dense(rng, 8), -dense(rng, 8),
                    dense(rng, 256), -dense(rng, 256)]
    for value in small_inputs:
        for small in small_values:
            add_case(cases, f"add_small {value} {small}", "add_small",
                     (value, small), value + small)
            add_case(cases, f"sub_small {value} {small}", "sub_small",
                     (value, small), value - small)
            add_case(cases, f"mul_small {value} {small}", "mul_small",
                     (value, small), value * small)

            if small != 0:
                q, _ = trunc_div(value, small)
                remainder = abs(value) % small
                add_case(cases, f"div_small {value} {small}", "div_small",
                         (value, small), (q, remainder))
                add_case(cases, f"mod_small {value} {small}", "mod_small",
                         (value, small), remainder)

    # Bit inspection.
    bit_inputs = [0, 1, -1, 2, -2, 0xFFFFFFFF,
                  dense(rng, 8), -dense(rng, 8),
                  dense(rng, 256), -dense(rng, 256)]
    for value in bit_inputs:
        add_case(cases, f"bitlength {value}", "bitlength", (value,),
                 abs(value).bit_length())
        add_case(cases, f"tz {value}", "tz", (value,),
                 (abs(value) & -abs(value)).bit_length() - 1
                 if value else 0)
        for index in [0, 1, 31, 32, 63, 64, 255, 256, 1000]:
            add_case(cases, f"bit {value} {index}", "bit", (value, index),
                     1 if (abs(value) >> index) & 1 else 0)

    # Decimal parsing/formatting round trips, including sign/zero forms.
    roundtrip_inputs = [
        "0", "-0", "+0", "000000000000000000000", "00000123",
        "-00000123", "+00000123", str((1 << 64) - 1),
        str(-(1 << 64)), str(dense(rng, 1)), str(-dense(rng, 1)),
        str(dense(rng, 8)), str(-dense(rng, 8)),
        str(dense(rng, 512)), str(-dense(rng, 512)),
        "9" * 2000, "-" + "9" * 2000,
    ]
    # Cross the decimal divide-and-conquer formatting threshold (> 1.2M digits
    # with the default 65536-limb reciprocal-division cutoff).
    long_roundtrip = "9" * 1_300_000
    add_case(cases, f"roundtrip {long_roundtrip}", "roundtrip", (),
             long_roundtrip)
    for text in roundtrip_inputs:
        add_case(cases, f"roundtrip {text}", "roundtrip", (),
                 str(int(text)))

    # Fixed-width conversions at the exact boundaries.
    int64_inputs = [
        0, 1, -1, 42, -42,
        2**31 - 1, -(2**31), 2**32 - 1, -(2**32),
        2**63 - 1, -(2**63),
    ]
    for value in int64_inputs:
        add_case(cases, f"int64 {value}", "int64", (value,), value)

    uint64_inputs = [
        0, 1, 42, 2**31 - 1, 2**32 - 1, 2**63 - 1, 2**64 - 1,
    ]
    for value in uint64_inputs:
        add_case(cases, f"uint64 {value}", "uint64", (value,), value)

    return cases


def verify(oracle: str, cases: list[Case], seed: int) -> int:
    process = subprocess.run(
        [oracle],
        input="\n".join(case.line for case in cases) + "\n",
        capture_output=True,
        text=True,
        check=False,
    )

    if process.returncode != 0:
        print(f"FAIL: oracle exited with status {process.returncode}")
        print(process.stderr)
        return 1

    lines = process.stdout.splitlines()

    if len(lines) != len(cases):
        print(f"FAIL: expected {len(cases)} output lines, got {len(lines)}")
        print("oracle stderr:", process.stderr)
        return 1

    for index, (case, line) in enumerate(zip(cases, lines)):
        fields = line.split()
        operation = case.operation

        try:
            if operation == "divmod":
                if len(fields) != 2:
                    raise ValueError("expected quotient and remainder")
                actual = (int(fields[0]), int(fields[1]))
            elif operation == "div_small":
                if len(fields) != 2:
                    raise ValueError("expected quotient and remainder")
                actual = (int(fields[0]), int(fields[1]))
            elif operation in ("cmp", "bitlength", "tz", "bit", "mod_small"):
                actual = int(fields[0])
            elif operation == "roundtrip":
                actual = fields[0]
            else:
                actual = int(fields[0])
        except (ValueError, IndexError):
            print(f"FAIL at case {index}: malformed output: {line!r}")
            print(f"input: {case.line}")
            return 1

        if actual != case.expected:
            print(f"FAIL at case {index} (seed={seed:#x})")
            print(f"operation: {operation}")
            print(f"input: {case.line[:400]}")
            if isinstance(case.expected, tuple):
                print(f"expected: {tuple(short(v) for v in case.expected)}")
                print(f"actual:   {tuple(short(v) for v in actual)}")
            else:
                print(f"expected: {short(case.expected)}")
                print(f"actual:   {short(actual)}")
            return 1

    print(f"PASS: {len(cases)} differential cases (seed={seed:#x})")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("oracle", help="path to the bigint-oracle executable")
    parser.add_argument("--seed", default="0x51A1A2")
    parser.add_argument("--quick", action="store_true",
                        help="skip the largest operand sizes")
    args = parser.parse_args()

    seed = int(args.seed, 0)
    cases = build_cases(seed, args.quick)
    return verify(args.oracle, cases, seed)


if __name__ == "__main__":
    raise SystemExit(main())
