# Reference digits (fixtures)

Independent reference values for pi, generated **once** by
`generate_reference.py` — a small, standalone Python implementation of
Chudnovsky binary splitting using Python's built-in big integers. It
shares no code with the Rust implementation, so digit-for-digit
agreement between Scalar and these files is meaningful cross-validation
(the same role mpmath/GMP/y-cruncher reference output plays).

| file | digits after the point | SHA-256 of the digit string |
|---|---|---|
| `pi_1000.txt` | 1,000 (the hardcoded first-1,000-digits unit test) | see `checksums.sha256` |
| `pi_10000.txt` | 10,000 (default-test cross-check, all backends) | see `checksums.sha256` |
| `pi_100000.txt` | 100,000 (`--ignored` heavy test) | see `checksums.sha256` |
| `pi_1000000.txt` | 1,000,000 (`--ignored` heavy test, bench gate) | see `checksums.sha256` |

File format: the digit string **without** a decimal point — `"3"`
followed by N digits — plus a trailing newline. The SHA-256 is over
that digit string (newline excluded), matching what the WASM demo page
displays.

Regenerate (takes ~30 s for the 1M file on the author's machine):

```sh
python3 fixtures/generate_reference.py 1000 10000 100000 1000000
```

## External second source (full 1M diff)

The 1M fixture was also diffed against sources outside this repo —
`check_external.py` in this directory reproduces it:

- `pi_dec_1m.txt` from pi2e.ch (Peter Trüb's 22.4-trillion-digit
  world-record dataset, computed with y-cruncher): **all 1,000,001
  digits identical** (SHA-256 `130203eb…e18`).
- OEIS A000796 b-file (`oeis.org/A000796/b000796.txt`, 20,000 digits):
  identical prefix.

```sh
curl -o /tmp/pi_dec_1m.txt https://pi2e.ch/blog/wp-content/uploads/2017/03/pi_dec_1m.txt
curl -o /tmp/b000796.txt  https://oeis.org/A000796/b000796.txt
python3 fixtures/check_external.py /tmp/pi_dec_1m.txt /tmp/b000796.txt
```

Correctness rules from the spec that use these fixtures:

- Every backend must produce identical output on every fixture
  (`cargo test`, and `--ignored` for 100k/1M).
- A failing correctness test blocks all optimization work.
