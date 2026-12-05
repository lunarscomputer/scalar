# scalar

**An experiment in computing π.**

scalar is an experimental arbitrary-precision computation project built around a simple question: how far can we push the computation of π through carefully engineered arithmetic?

The project starts at the foundation: building a high-performance integer arithmetic engine from scratch, then using it to explore algorithms for computing π at increasingly large precision.

Written in modern C++, scalar is an ongoing exploration of numerical algorithms, multiplication strategies, memory management, and computational performance.

## The idea

Computing π to an enormous number of digits is not simply a matter of running a formula for longer.

At scale, the arithmetic itself becomes the problem.

Multiplication, memory allocation, intermediate values, recursion, and parallel execution all influence how efficiently a computation can progress. The algorithms chosen matter just as much as their implementation.

scalar approaches this from the ground up: rather than depending on an existing arbitrary-precision arithmetic library, it develops its own numerical foundation and optimizes it for the demands of large-scale computation.

## Mathematical foundation

The long-term goal is to implement high-precision π computation using the **Chudnovsky algorithm**, supported by binary splitting.

The intended computation pipeline is:

1. **Arbitrary-precision arithmetic** — represent and manipulate integers beyond native machine limits.
2. **Fast multiplication** — implement and optimize multiplication algorithms for increasingly large operands.
3. **Division and square roots** — expand the arithmetic engine to support the operations required by numerical computation.
4. **Binary splitting** — evaluate the Chudnovsky series efficiently.
5. **Parallel computation** — explore distributing independent subcomputations across CPU threads.
6. **Precision and verification** — validate results and measure actual computation throughput.

These are development goals, not claims of functionality already implemented.

## Arithmetic engine

The current foundation is a custom `BigInt` implementation.

It uses:

- C++20 and standard library containers.
- Little-endian 32-bit limbs.
- Base-\(2^{32}\) integer representation.
- Signed-magnitude arithmetic.
- Schoolbook multiplication for smaller operands.
- Recursive Karatsuba multiplication for larger operands.
- Recursive Toom-3 multiplication for large, balanced operands.
- NTT multiplication with two-prime CRT reconstruction at larger sizes.
- Compile-time configurable multiplication thresholds.

The current defaults use schoolbook through 96 limbs, Karatsuba through 1024
limbs, then Toom-3 for balanced products. NTT/CRT is implemented and covered
by differential tests, but remains disabled in the default build
(`SCALAR_NTT_THRESHOLD=0`): local runs on this CPU found it slower than Toom-3
at 8,192 and 16,384 limbs. Set `SCALAR_NTT_THRESHOLD` to experiment with the
NTT path. Toom's five products run on up to four workers in the
8,192–16,383-limb size window; this measured about 2.2× faster at 8,192 limbs
than sequential Toom on the current machine. Set
`SCALAR_PARALLEL_MULTIPLY_THRESHOLD=0` to disable it. Crossover values are
machine-dependent and should be measured before changing the defaults.

The implementation is designed to be developed and optimized independently of the eventual π computation layer.

## Multiplication and performance

Multiplication is one of the central performance concerns in arbitrary-precision computation.

scalar currently uses a hybrid multiplication strategy:

**Schoolbook multiplication**

The straightforward base-case algorithm, used when operands are below the Karatsuba threshold.

**Karatsuba multiplication**

A recursive multiplication algorithm that reduces the number of submultiplications from four to three.

**Toom-3 multiplication**

Splits operands into three parts, evaluates at five points, and interpolates
with signed arbitrary-precision intermediates. It is used for large balanced
operands.

The cutoffs are configurable through `SCALAR_KARATSUBA_THRESHOLD`,
`SCALAR_TOOM_THRESHOLD`, and `SCALAR_NTT_THRESHOLD`, allowing benchmarked
configurations without changing the arithmetic implementation.

The arithmetic layer also includes Knuth division, integer square root, GCD,
extended GCD, modular exponentiation, and decimal fixed-point operations.

## Computing π

The CLI computes π with Chudnovsky binary splitting and the custom `BigInt`
implementation:

```bash
./build/scalar pi --digits 1000 --progress --output pi.txt
./build/scalar pi --digits 10000 --parallel --progress
./build/scalar pi --algorithm agm --digits 1000
./build/scalar pi --algorithm master --digits 1000 --parallel
./build/scalar pi --digits 10 --round
./build/scalar verify-pi pi-reference.txt --digits 1000
```

`--digits` counts digits after the decimal point. Results are truncated by
default; `--round` rounds to nearest with ties away from zero. `verify-pi`
compares the requested prefix against a local
reference file. Chudnovsky uses binary splitting by default; Gauss–Legendre
AGM is available as an independent cross-check.

`--algorithm master` selects the automatic Chudnovsky pipeline: binary
splitting combines the series efficiently, and BigInt dispatch chooses
schoolbook, Karatsuba, Toom-3, or (when enabled and benchmarked) NTT
multiplication according to operand size. It accepts `--parallel`/`--thread`
for the Chudnovsky split and does not run the slower sequential AGM verifier.
Without `--parallel`, all multiplication work is single-threaded; with it,
splitting and eligible large products may use multiple workers.
Use `--algorithm agm` explicitly when you want the independent AGM comparison.

Performance experiments currently examine:

- Multiplication latency across operand sizes.
- Karatsuba threshold selection.
- Allocation count and cumulative allocation traffic.
- Peak temporary memory.
- Recursive intermediate values.
- Opportunities for reusable scratch memory.

The objective is not simply to produce more digits. It is to understand and improve the computational cost of producing them.

## Correctness and verification

Performance is meaningless if the arithmetic is wrong.

scalar includes unit tests, randomized stress tests, and an independent Python verification workflow.

The test coverage includes:

- Positive and negative integer arithmetic.
- Randomized multiplication.
- Unequal operand lengths.
- Zero and internal-zero limbs.
- Maximum-value limb patterns.
- Large multiplication results.
- Algebraic identities and edge cases.
- Cross-verification against Python's arbitrary-precision integers.

Benchmark outputs are independently checked rather than trusted solely because the C++ implementation produced them.

## Architecture

The project is organized around a small C++ core:

```text
scalar/
├── include/
│   └── bigint.hpp
├── src/
│   ├── bigint.cpp
│   └── main.cpp
├── tests/
│   ├── bigint_tests.cpp
│   ├── bigint_stress.cpp
│   ├── karatsuba_bench.cpp
│   ├── alloc_profile.cpp
│   └── verify_karatsuba.py
├── CMakeLists.txt
└── README.md
```

The arithmetic implementation is separated from its executable, tests, and performance experiments.

## Technology

| Component | Technology |
|---|---|
| Language | C++20 |
| Build system | CMake |
| Compiler | GCC / compatible C++20 compiler |
| Integer representation | Custom base-\(2^{32}\) BigInt |
| Multiplication | Schoolbook + Karatsuba |
| Verification | Python arbitrary-precision integers |
| Testing | CTest |
| Optimization | Compiler optimizations and architecture-specific tuning |

There are no external arbitrary-precision arithmetic dependencies.

## Building

### Requirements

- A C++20-compatible compiler.
- CMake 3.20 or newer.
- Python 3 for independent multiplication verification.

### Compile

```bash
git clone https://github.com/augustmoon/scalar.git --depth=1
cd scalar

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
```

### Run tests

```bash
ctest --test-dir build --output-on-failure
```

### Verify multiplication

```bash
python3 tests/verify_karatsuba.py
```

### Benchmark multiplication

```bash
./build/karatsuba-bench
```

To measure the experimental NTT path, configure a separate build with
`-DSCALAR_NTT_THRESHOLD=8192` and run its `multiply-bench` target.

Release builds use aggressive compiler optimization and native architecture tuning where configured.

## Development roadmap

scalar is an ongoing experiment. Its development is organized around expanding the arithmetic foundation before introducing increasingly expensive numerical algorithms.

**Arithmetic**

- [x] Arbitrary-precision signed integers.
- [x] Schoolbook multiplication.
- [x] Recursive Karatsuba multiplication.
- [x] Toom-3 multiplication.
- [x] Configurable multiplication threshold.
- [x] Randomized and edge-case multiplication testing.
- [x] Division.
- [x] Integer square root.
- [x] GCD, extended GCD, and modular exponentiation.
- [x] NTT multiplication and CRT reconstruction.
- [ ] FFT multiplication.
- [ ] Further multiplication optimization.

**Memory and performance**

- [x] Multiplication benchmarks.
- [x] Threshold benchmarking.
- [x] Allocation profiling.
- [x] Reusable scratch-memory workspace for recursive multiplication.
- [ ] Reduced temporary allocation overhead.
- [x] Larger-scale performance profiling through 16,384 limbs.
- [x] Four-worker Toom multiplication in a benchmarked size window.

**π computation**

- [x] Decimal fixed-point arithmetic infrastructure with truncation and rounding.
- [x] Chudnovsky algorithm.
- [x] Binary splitting.
- [x] Gauss–Legendre AGM comparison algorithm.
- [x] Optional four-worker parallel binary splitting.
- [x] CLI precision selection, progress, output files, and reference-prefix verification.
- [x] Known-digit and exact reference-prefix verification.
- [x] 100,000-digit generation smoke run; sequential and parallel output matched.
- [ ] Million-digit reference run and larger-scale generation profiling.

## Design philosophy

**Build the foundation. Measure the cost. Improve the algorithm.**

scalar is intentionally being developed from the arithmetic layer upward. Each optimization should be measurable, each mathematical operation should be verifiable, and performance improvements should be demonstrated rather than assumed.

The project prioritizes correctness, reproducibility, and understanding the underlying computation over premature complexity.

## Licensing

scalar is licensed under the [MIT License](LICENSE).

The MIT License permits use, modification, distribution, and commercial use, provided that the copyright and license notice are included with copies or substantial portions of the software.

---

**π is a constant. Computing it is an engineering problem.**

scalar is an experiment in finding out how far we can take it.
