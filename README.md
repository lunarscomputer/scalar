# Scalar — pi, fast and provably correct

Scalar computes pi to millions of decimal digits in about a second,
using the Chudnovsky series with binary splitting on top of a proven
big-integer library. The arithmetic heavy lifting (FFT multiplication,
integer sqrt, base conversion) is the backend's job; Scalar itself is
the algorithm, a thin backend abstraction, a CLI, a benchmark harness
and a WebAssembly demo — small enough to read in an afternoon.

```sh
cargo run --release --features rug -- 1000000   # 1M digits after the point
```

Prints `3.<one million digits> time_ms=<elapsed>`.

## How it works (the 2-minute version)

The Chudnovsky series converges at ~14.18 digits per term, so 1M
digits needs ~70,500 terms. Adding those terms one at a time as
rationals would be hopeless; **binary splitting** instead walks a
binary tree over the term range `[0, N)`. Each tree node returns three
big integers `(P, Q, T)` summarising its slice of the series (leaves
use `p(k) = (6k-5)(2k-1)(6k-1)`, `q(k) = k³·640320³/24`,
`t(k) = (13591409 + 545140134k)·p(k)·(-1)^k`); children combine with
`P = P₁P₂`, `Q = Q₁Q₂`, `T = T₁Q₂ + P₁T₂`. The big multiplications
happen on balanced operands — exactly what GMP/malachite FFT
multiplication is good at — and independent subtrees are embarrassingly
parallel. At the root, one scaled square root and division finishes:
`pi = 426880·√10005·Q/T`, carried at `digits + 20` guard digits and
truncated. The full derivation is in the comment at the top of
`src/chudnovsky/mod.rs`.

## Building

| You want | Command |
|---|---|
| Baseline (pure Rust, always works) | `cargo build --release` |
| Fast native (GMP via rug) | `cargo build --release --features rug` |
| Pure-Rust fast (malachite) | `cargo build --release --features malachite` |
| All backends (bench/CLI can switch at runtime) | `cargo build --release --features rug,malachite` |
| WebAssembly demo | `./wasm/build.sh` then serve `wasm/dist/` |

`rug` needs a C toolchain: either system GMP headers
(`gmp-devel` on Fedora, `libgmp-dev` on Debian/Ubuntu) **or** `m4` and
`gcc`, in which case `gmp-mpfr-sys` compiles the bundled GMP source.
Without either, use malachite — no C build at all.

## Usage

```sh
scalar <digits> [--backend rug|malachite|num-bigint] [--threads N] [--timings] [--json]
```

`<digits>` is the number of digits *after* the decimal point. Default
output is one line, `3.<digits> time_ms=<ms>`; `--timings` adds the
per-phase breakdown on stderr (binary splitting / sqrt+divide /
decimal conversion), `--json` emits a machine-readable object for the
bench harness. Defaults: fastest compiled-in backend (malachite first —
see the measurements below), thread count = physical cores where
detectable (else available parallelism).

## Backends and licences

The algorithm is written once against the small `BigIntBackend` trait
in `src/backend/mod.rs`; each adapter is a directory-mate
(`num_bigint_backend.rs`, `rug_backend.rs`, `malachite_backend.rs`).

| Backend | Licence | Pure Rust | Role |
|---|---|---|---|
| num-bigint | MIT or Apache-2.0 | Yes | Baseline. No FFT multiplication — correct everywhere, slow at 1M digits. Its native decimal conversion is quadratic, so the adapter adds a divide-and-conquer conversion. |
| malachite (`malachite-bigint`) | LGPL-3.0 | Yes | Fastest in our measurements and pure Rust; the WebAssembly backend. |
| rug (GMP) | LGPL-3.0 | No (C build) | Native GMP FFT multiply + subquadratic conversion; measured slower than malachite here (see Performance). |

**Licence caution (LGPL):** shipping a *static* binary or a WASM build
that links malachite/rug brings LGPL obligations (relinking/source
availability). The default build and the test suite use only
num-bigint (MIT/Apache-2.0); check the terms before redistributing a
linked build.

## Performance

Headline target from the spec: **1,000,000 digits in ~1 s**
single-threaded on the author's i3. Measured on the author's Fedora
box (host `fedora`: Fedora Linux 45 x86_64, kernel 7.3.8-300.fc45,
Intel i3-10100 @ 3.60 GHz, 4 cores/8 threads — the i3 class the
target names; numbers are **not** comparable across machines) with
this repo's bench harness:

- **What the timer includes:** binary splitting + sqrt/divide +
  decimal conversion. It **excludes printing** — in the CLI the
  elapsed time is captured before the output is written (verified
  with a deliberately stalled stdout reader: wall time 4.45 s,
  reported `time_ms=438`). Excluding decimal conversion,
  malachite's 1M single-thread run would be ~332 ms instead of
  406 ms; the 1 s conclusion holds either way.
- **Parallel sqrt overlap:** on native runs with `--threads > 1`, the
  scaled sqrt starts on its own worker while binary splitting runs (it
  depends only on the digit count). With more than four threads,
  binary splitting yields one worker to the sqrt so the run still uses
  the requested count; with 2–4 threads the sqrt oversubscribes by one
  instead, because taking a worker from binary splitting costs more
  than the sqrt can hide. The parallel rows below predate this change;
  see the 2026-12-11 entry in `bench/RESULTS.md` for same-box
  before/after numbers. `--threads 1` remains strictly single-threaded.
- **Correctness of the full 1M:** diffed against external sources,
  not just our own fixture — identical to Peter Trüb's pi2e
  world-record digits (computed with y-cruncher) for all 1,000,001
  digits (SHA-256 `130203eb…e18`), and to the OEIS A000796 b-file
  prefix. See `fixtures/check_external.py` to reproduce.

| digits | backend | threads | total | binary splitting | sqrt+divide | decimal |
|---:|---|---:|---:|---:|---:|---:|
| 100,000 | malachite | 1 | 23 ms | 12 ms | 6 ms | 4 ms |
| 100,000 | rug | 1 | 24 ms | 13 ms | 6 ms | 3 ms |
| 100,000 | num-bigint | 1 | 144 ms | 25 ms | 103 ms | 14 ms |
| 1,000,000 | malachite | 1 | **406 ms** | 253 ms | 79 ms | 73 ms |
| 1,000,000 | rug | 1 | **528 ms** | 338 ms | 108 ms | 81 ms |
| 1,000,000 | num-bigint | 1 | 5,561 ms | 989 ms | 4,021 ms | 550 ms |
| 1,000,000 | malachite | 8 | 249–329 ms | 93–149 ms | ~80–106 ms | ~73 ms |
| 1,000,000 | rug | 8 | 331–349 ms | 132–138 ms | ~119–127 ms | ~82 ms |
| 1,000,000 | num-bigint | 8 | 5,215 ms | 547 ms | 4,122 ms | 545 ms |
| 10,000,000 | malachite | 8 | 4,421 ms | 2,065 ms | 1,224 ms | 1,130 ms |
| 100,000,000 | malachite | 8 | 72.5 s | 39.7 s | 16.0 s | 16.7 s |
| 100,000,000 | rug | 8 | 107.5 s | 56.3 s | 25.0 s | 26.2 s |

So the headline target is met **single-threaded** by both fast
backends (malachite is the fastest here — 0.41 s — and pure Rust),
10M digits take ~4.4 s parallel, and the 100M stretch goal completes
in ~73 s parallel with malachite and rug agreeing digit-for-digit.
Honest losers: num-bigint is **13.7× slower at 1M** — 5,561 ms vs
malachite's 406 ms, both *totals* including decimal conversion,
single-threaded, same machine and binary (a later spot run at
423 ms gives 13.1×). *Why* is more interesting than the ratio: its
binary splitting is fine (989 ms), but its sqrt+divide phase is
4,021 ms (72% of its runtime). The **sqrt is now overlapped with
binary splitting** on multi-threaded runs, so the parallel rows in
the table are pre-overlap history; the **division remains a serial
tail**. Overlap is not a cure for num-bigint: its sqrt is ~3.1 s
versus ~0.6 s of binary splitting, so most of the sqrt still sits on
the critical path (the pre-overlap 8-thread row showed binary
splitting 989→547 ms while sqrt+divide stayed at ~4.1 s; sampling
`/proc` during the run saw up to 12 threads for the parallel phase).
A sub-step micro-profile at 1M-digit sizes
shows where its phase goes: **sqrt ≈ 3.1 s** (malachite 27 ms, rug
30 ms), division ≈ 259 ms (38/51 ms), the rest pow10/multiplies
≈ 265 ms. The likely cause is the backend arithmetic families —
the spec already notes num-bigint has **no FFT multiplication**,
while GMP/malachite use FFT-class multiplication with the fast
Newton/reciprocal sqrt and division built on it; that mechanism is
the plausible explanation consistent with the profile, not a claim
about either library's internals beyond it. Decimal conversion is
not the bottleneck at 1M for any backend (num-bigint's adapter uses
a divide-and-conquer conversion to keep it that way); it becomes
visible at 10M+ but stays behind binary splitting.

Methodology, phase breakdowns and the full dated log — including
where each backend loses — live in [`bench/RESULTS.md`](bench/RESULTS.md).
`./bench/run.sh` reproduces and appends a new entry (same code on
every backend, verified digit-for-digit against the fixtures before
any number is printed).

## Correctness

Trust, but verify — cheaply:

- The first 1,000 digits are hardcoded as a unit test
  (`fixtures/pi_1000.txt`, included by `src/chudnovsky/mod.rs`).
- 10k / 100k / 1M digits are checked against reference files generated
  **independently** by `fixtures/generate_reference.py` (plain Python
  big integers, no shared code with the Rust side).
- Every compiled backend must produce identical output on every
  fixture; the bench harness enforces this before printing timings.
- A failing correctness test blocks optimization work.

```sh
cargo test --release                                  # 1k + 10k, all backends compiled in
cargo test --release --features rug,malachite -- --ignored   # + 100k & 1M gate
```

## WebAssembly demo

`./wasm/build.sh` compiles the malachite build to
`wasm32-unknown-unknown` (hand-rolled 20-line ABI, no wasm-bindgen)
and assembles `wasm/dist/` with a tiny page: pick a digit count, watch
the live timer while a Web Worker computes, then the digits stream in
and a SHA-256 is shown for comparison with `fixtures/checksums.sha256`.
(Binary splitting is all-or-nothing, so digits appear when the
computation finishes and are revealed progressively — the page says
so.) Serve it with `python3 -m http.server --directory wasm/dist`.

## Layout

```
src/backend/     trait + one adapter per library (num-bigint, rug, malachite)
src/chudnovsky/  binary splitting, written once against the trait
src/cli/         scalar <digits> prints digits and timing
src/main.rs      thin binary entry point
bench/           repeatable benchmark harness (bench.rs) + RESULTS.md log
fixtures/        reference digits, checksums, independent generator
wasm/            WebAssembly demo (crate, page, build script)
```

## License

Scalar's own source is licensed under either of [MIT](LICENSE-MIT) or
[Apache-2.0](LICENSE-APACHE), at your option. The optional `rug` and
`malachite` backends link LGPL-3.0 libraries; see
[Backends and licences](#backends-and-licences) above before
redistributing a build that includes them.

## Status against the build spec

- [x] **M0** Harness — CLI, bench runner, reference fixtures.
- [x] **M1** Correct on a library — Chudnovsky + binary splitting at
  1k/10k/100k/1M against independent fixtures.
- [x] **M2** Backend comparison — same code on every candidate;
  table above and in `bench/RESULTS.md`.
- [x] **M3** Parallelism — independent subtrees on multiple threads
  (measured in the bench log).
- [x] **M4** WebAssembly demo — worker-computed page with live timer.
- [ ] **M5** Product layer — deliberately not started: the spec gives
  it its own spec once M4 ships.
- [ ] Optional Scalar Core track (from-scratch bigint) — not started,
  per spec only after M4 and only if it can get close to the M2 winner.
