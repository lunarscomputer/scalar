//! Chudnovsky series with binary splitting — the algorithm, written once
//! against the [`crate::backend::BigIntBackend`] trait so every backend
//! runs exactly the same code.
//!
//! The Chudnovsky brothers' series
//!
//! ```text
//! 1/pi = 12 * sum_{k>=0} (-1)^k (6k)! (13591409 + 545140134 k)
//!              / ((3k)! (k!)^3 640320^(3k+3/2))
//! ```
//!
//! converges at about 14.18 decimal digits per term, faster than any
//! comparably simple alternative. Summing it naively term-by-term with
//! big rationals would pay for a huge common denominator per term;
//! binary splitting avoids that: over a range `[l, r)` of term indices
//! it returns integers `(P, Q, T)` such that the partial sum over the
//! range is `T / Q` (up to the shared constant factors), where leaves
//! for index `k` use
//!
//! ```text
//! p(k) = (6k-5)(2k-1)(6k-1)
//! q(k) = k^3 * 640320^3 / 24
//! t(k) = (13591409 + 545140134k) * p(k) * (-1)^k
//! ```
//!
//! and children combine as
//!
//! ```text
//! P = P_left * P_right
//! Q = Q_left * Q_right
//! T = T_left * Q_right + P_left * T_right
//! ```
//!
//! Combining is associative, so the range can be split into chunks
//! that are evaluated in parallel and then reduced pairwise (see
//! [`compute_pi_timed`]). Finally, at the target precision,
//!
//! ```text
//! pi = 426880 * sqrt(10005) * Q / T
//! ```
//!
//! with the square root and division taken at a scaled integer
//! precision (`digits + GUARD_DIGITS` decimal digits), after which the
//! guard digits are truncated. The term count is the ceiling of
//! `(digits + guard) / 14.1816...` plus a small margin, so the first
//! omitted term is below the guard precision.

use crate::backend::BigIntBackend;
use std::time::{Duration, Instant};

/// A binary-splitting node result `(P, Q, T)`: the partial sum over the
/// node's range is `T / Q` (up to shared constant factors).
type Split<B> = (
    <B as BigIntBackend>::Int,
    <B as BigIntBackend>::Int,
    <B as BigIntBackend>::Int,
);

/// Phase timers are no-ops on `wasm32-unknown-unknown`, where
/// `Instant::now()` panics (there is no clock). The WASM demo page
/// measures wall time in JavaScript instead.
fn start_timer() -> Option<Instant> {
    #[cfg(target_arch = "wasm32")]
    {
        None
    }
    #[cfg(not(target_arch = "wasm32"))]
    {
        Some(Instant::now())
    }
}

fn timer_elapsed(start: Option<Instant>) -> Duration {
    start.map(|t| t.elapsed()).unwrap_or_default()
}

/// Decimal digits gained per Chudnovsky term: log10(640320^3 / 1728).
pub const DIGITS_PER_TERM: f64 = 14.181647462725477;

/// Guard digits carried through the sqrt/division, then truncated.
/// 20 guard digits make a boundary error (guard digits being all 9s or
/// all 0s in exactly the wrong place) a ~10^-20-per-digit-count event,
/// and the correctness fixtures would catch any actual occurrence.
pub const GUARD_DIGITS: usize = 20;

/// 640320^3 / 24, the per-term `q(k)` multiplier.
const C: u64 = 10939058860032000;

/// Phase timings for one computation.
///
/// On multi-threaded native runs the final sqrt overlaps binary splitting,
/// so `sqrt_and_divide` is the critical-path tail after binary splitting
/// (any remaining sqrt wait plus the scaled division). The phases therefore
/// still sum to the wall time; sqrt work done during binary splitting is
/// not double-counted.
#[derive(Debug, Clone, Copy, Default)]
pub struct Timings {
    /// Binary splitting (P, Q, T) evaluation.
    pub binary_splitting: Duration,
    /// Final sqrt (overlapped when possible) + scaled division.
    pub sqrt_and_divide: Duration,
    /// Decimal conversion to the output string.
    pub decimal_conversion: Duration,
}

impl Timings {
    pub fn total(&self) -> Duration {
        self.binary_splitting + self.sqrt_and_divide + self.decimal_conversion
    }
}

/// Number of series terms needed for `digits` decimal digits (+ guard).
pub fn term_count(digits: usize) -> u64 {
    if digits == 0 {
        return 1;
    }
    let total = digits + GUARD_DIGITS;
    ((total as f64) / DIGITS_PER_TERM).ceil() as u64 + 1
}

/// Leaf `(P, Q, T)` for a single term index `k`.
///
/// Fast path: for all feasible `k` every leaf value fits in `i128`
/// (`q(k) = k^3*C` stays below 2^127 for k up to ~2.6e7 terms, i.e.
/// ~370M digits; `t(k)` is the binding constraint at ~8e6 terms,
/// ~110M digits), so compute with checked `i128` arithmetic and
/// convert once. Beyond that, fall back to generic backend ops.
fn leaf<B: BigIntBackend>(k: u64) -> Split<B> {
    if k == 0 {
        return (B::one(), B::one(), B::from_u64(13591409));
    }
    let ku = k as i128;
    let fast = (|| -> Option<(i128, i128, i128)> {
        let p = (6 * ku - 5)
            .checked_mul(2 * ku - 1)?
            .checked_mul(6 * ku - 1)?;
        let q = ku
            .checked_mul(ku)?
            .checked_mul(ku)?
            .checked_mul(C as i128)?;
        let a = 13591409i128.checked_add(545140134i128.checked_mul(ku)?)?;
        let t = a.checked_mul(p)?;
        let t = if k % 2 == 1 { -t } else { t };
        Some((p, q, t))
    })();
    if let Some((p, q, t)) = fast {
        return (B::from_i128(p), B::from_i128(q), B::from_i128(t));
    }
    // Generic fallback (only reachable at >~100M digits today).
    let k_int = B::from_u64(k);
    let six_k = B::mul(&B::from_u64(6), &k_int);
    let p1 = B::sub(&six_k, &B::from_u64(5));
    let p2 = B::sub(&B::mul(&B::from_u64(2), &k_int), &B::one());
    let p3 = B::sub(&six_k, &B::one());
    let p = B::mul(&B::mul(&p1, &p2), &p3);
    let k3 = B::mul(&B::mul(&k_int.clone(), &k_int.clone()), &k_int);
    let q = B::mul(&k3, &B::from_u64(C));
    let a = B::add(
        &B::from_u64(13591409),
        &B::mul(&B::from_u64(545140134), &k_int),
    );
    let t0 = B::mul(&a, &p);
    let t = if k % 2 == 1 { B::neg(&t0) } else { t0 };
    (p, q, t)
}

/// Combine two adjacent ranges `[l, m)` and `[m, r)`.
fn combine<B: BigIntBackend>(left: Split<B>, right: Split<B>) -> Split<B> {
    let (p_l, q_l, t_l) = left;
    let (p_r, q_r, t_r) = right;
    let p = B::mul(&p_l, &p_r);
    let q = B::mul(&q_l, &q_r);
    let t = B::add(&B::mul(&t_l, &q_r), &B::mul(&p_l, &t_r));
    (p, q, t)
}

/// Sequential binary splitting over `[l, r)`.
fn bs<B: BigIntBackend>(l: u64, r: u64) -> Split<B> {
    debug_assert!(l < r);
    if r - l == 1 {
        return leaf::<B>(l);
    }
    let m = l + (r - l) / 2;
    let left = bs::<B>(l, m);
    let right = bs::<B>(m, r);
    combine::<B>(left, right)
}

/// Pairwise (tree) reduction of chunk results, in order. Tree order
/// keeps operand sizes balanced, unlike a left fold whose accumulator
/// is always the largest operand. With `threads > 1` each level's
/// combines run in parallel (the combines within a level are
/// independent); a sequential reduction was measured to cap the
/// parallel speedup because the top reduction levels are large
/// multiplications done one at a time (see bench/RESULTS.md).
fn reduce_chunks<B: BigIntBackend>(mut chunks: Vec<Split<B>>, threads: usize) -> Split<B>
where
    B::Int: Send,
{
    assert!(!chunks.is_empty());
    while chunks.len() > 1 {
        // No worker threads on wasm32-unknown-unknown.
        let threads = if cfg!(target_arch = "wasm32") {
            1
        } else {
            threads
        };
        if threads > 1 && chunks.len() >= 4 {
            let mut pairs: Vec<(Split<B>, Split<B>)> = Vec::new();
            let mut iter = chunks.into_iter();
            let mut leftover = None;
            while let Some(left) = iter.next() {
                match iter.next() {
                    Some(right) => pairs.push((left, right)),
                    None => leftover = Some(left),
                }
            }
            let mut next: Vec<Split<B>> = std::thread::scope(|scope| {
                let handles: Vec<_> = pairs
                    .into_iter()
                    .map(|(l, r)| scope.spawn(move || combine::<B>(l, r)))
                    .collect();
                handles
                    .into_iter()
                    .map(|h| h.join().expect("reduction worker panicked"))
                    .collect()
            });
            if let Some(item) = leftover {
                next.push(item);
            }
            chunks = next;
        } else {
            let mut next = Vec::with_capacity(chunks.len() / 2 + 1);
            let mut iter = chunks.into_iter();
            while let Some(left) = iter.next() {
                match iter.next() {
                    Some(right) => next.push(combine::<B>(left, right)),
                    None => next.push(left),
                }
            }
            chunks = next;
        }
    }
    chunks.pop().unwrap()
}

/// Evaluate `(P, Q, T)` over `[0, terms)` using up to `threads` worker
/// threads. The range is cut into chunks (at least two per thread, for
/// load balance); each chunk is an independent binary-splitting tree.
fn binary_splitting<B: BigIntBackend>(terms: u64, threads: usize) -> Split<B>
where
    B::Int: Send,
{
    // Small jobs and single-threaded runs take the plain recursive path;
    // thread spawn overhead would dominate otherwise. The wasm32 target
    // has no threads, so it always takes this path too.
    let threads = if cfg!(target_arch = "wasm32") {
        1
    } else {
        threads
    };
    if threads <= 1 || terms < 1024 {
        return bs::<B>(0, terms);
    }
    let chunk_count = (threads * 2).min(terms as usize);
    let chunk_size = terms.div_ceil(chunk_count as u64);
    let mut bounds = Vec::new();
    let mut start = 0u64;
    while start < terms {
        let end = (start + chunk_size).min(terms);
        bounds.push((start, end));
        start = end;
    }
    let chunks: Vec<Split<B>> = std::thread::scope(|scope| {
        let handles: Vec<_> = bounds
            .into_iter()
            .map(|(l, r)| scope.spawn(move || bs::<B>(l, r)))
            .collect();
        handles
            .into_iter()
            .map(|h| h.join().expect("binary-splitting worker panicked"))
            .collect()
    });
    reduce_chunks::<B>(chunks, threads)
}

/// `426880 * floor(sqrt(10005) * 10^total)`, the constant factor in
/// `pi = 426880 * sqrt(10005) * Q / T`.
///
/// It depends only on `total`, not on the series, so multi-threaded
/// native runs compute it on a worker thread while binary splitting runs.
fn scaled_factor<B: BigIntBackend>(total: usize) -> B::Int {
    let scale = B::pow10(total);
    let scale2 = B::mul(&scale, &scale);
    let sqrt_scaled = B::sqrt(&B::mul(&B::from_u64(10005), &scale2));
    B::mul(&B::from_u64(426880), &sqrt_scaled)
}

/// Compute pi to `digits` digits *after* the decimal point.
///
/// Returns the digit string without a decimal point: `"3"` followed by
/// exactly `digits` digits (so `compute_pi::<_>(0) == "3"` and the
/// result length is always `digits + 1`).
pub fn compute_pi<B: BigIntBackend>(digits: usize) -> String
where
    B::Int: Send,
{
    compute_pi_timed::<B>(digits, 1).0
}

/// Like [`compute_pi`], with up to `threads` workers and phase timings.
pub fn compute_pi_timed<B: BigIntBackend>(digits: usize, threads: usize) -> (String, Timings)
where
    B::Int: Send,
{
    if digits == 0 {
        return ("3".to_string(), Timings::default());
    }
    let mut timings = Timings::default();
    let terms = term_count(digits);
    let total = digits + GUARD_DIGITS;

    // The scaled sqrt is independent of the series, so on native
    // multi-threaded runs start it alongside binary splitting. `threads == 1`
    // stays truly single-threaded, and wasm32 has no worker threads.
    let overlap = threads > 1 && !cfg!(target_arch = "wasm32");
    // When the sqrt gets its own worker and there are enough threads to
    // spare, give binary splitting one fewer so the run does not
    // oversubscribe the requested thread count. With only 2–4 threads,
    // taking one away from binary splitting costs more than the sqrt can
    // hide, so let the sqrt oversubscribe by one instead.
    let bs_threads = if overlap && threads > 4 {
        threads - 1
    } else {
        threads
    };

    let s = std::thread::scope(|scope| {
        let factor_handle = if overlap {
            Some(scope.spawn(|| scaled_factor::<B>(total)))
        } else {
            None
        };

        let t0 = start_timer();
        let (_p, q, t) = binary_splitting::<B>(terms, bs_threads);
        timings.binary_splitting = timer_elapsed(t0);

        // Critical path after binary splitting: wait for the sqrt worker
        // (if it is still running), then do the final multiply/divide.
        // Sqrt work that already overlapped with binary splitting is not
        // double-counted, so the phase timings still sum to the wall time.
        let t1 = start_timer();
        let factor = match factor_handle {
            Some(handle) => handle.join().expect("sqrt worker panicked"),
            None => scaled_factor::<B>(total),
        };
        // pi * 10^total = 426880 * sqrt(10005 * 10^(2*total)) * Q / T
        let numerator = B::mul(&factor, &q);
        let pi_scaled = B::div(&numerator, &t);
        let pi_digits = B::div(&pi_scaled, &B::pow10(GUARD_DIGITS));
        timings.sqrt_and_divide = timer_elapsed(t1);

        let t2 = start_timer();
        let s = B::to_decimal_string(&pi_digits);
        timings.decimal_conversion = timer_elapsed(t2);
        s
    });

    // pi_scaled has exactly digits+1 decimal digits for digits >= 1, but
    // pad defensively so the length contract can never be violated.
    let s = if s.len() < digits + 1 {
        format!("{}{}", "0".repeat(digits + 1 - s.len()), s)
    } else {
        s
    };
    debug_assert_eq!(s.len(), digits + 1);
    (s, timings)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::backend::BigIntBackend;

    /// The first 1,000 decimal digits of pi (plus the leading `3`),
    /// hardcoded as a fixture (see fixtures/README.md in the repo root
    /// of this file's tree: generated once by the independent Python
    /// implementation in `fixtures/generate_reference.py`, and matching
    /// the well-known published digits).
    const PI_1000: &str = include_str!("../../fixtures/pi_1000.txt");

    fn fixture(digits: usize) -> String {
        let path = format!("fixtures/pi_{digits}.txt");
        std::fs::read_to_string(&path)
            .unwrap_or_else(|e| panic!("read {path}: {e}"))
            .trim()
            .to_string()
    }

    #[test]
    fn term_count_scales() {
        assert_eq!(term_count(0), 1);
        // 1000 digits needs >= 70 terms (1000 / 14.18 = 70.5).
        assert!(term_count(1000) >= 71);
        assert!(term_count(1_000_000) > term_count(100_000));
    }

    #[test]
    fn leaf_matches_spec_formulas() {
        #[cfg(feature = "num-bigint")]
        {
            use crate::backend::num_bigint_backend::NumBigIntBackend as B;
            // k = 0 leaf is special-cased in the series.
            let (p, q, t) = leaf::<B>(0);
            assert_eq!(
                (
                    B::to_decimal_string(&p),
                    B::to_decimal_string(&q),
                    B::to_decimal_string(&t)
                ),
                ("1".into(), "1".into(), "13591409".into())
            );
            // k = 1, computed by hand from the spec formulas.
            let (p, q, t) = leaf::<B>(1);
            // p = (1)(1)(5) = 5; q = 640320^3/24; t = -(13591409+545140134)*5
            assert_eq!(B::to_decimal_string(&p), "5");
            assert_eq!(B::to_decimal_string(&q), "10939058860032000");
            assert_eq!(B::to_decimal_string(&t), "-2793657715"); // -(13591409+545140134)*5
        }
    }

    #[test]
    fn binary_splitting_matches_naive_product() {
        // For a small range, P/Q/T must equal the direct product/sum
        // built leaf by leaf — this pins down `combine` independently
        // of the final pi value.
        #[cfg(feature = "num-bigint")]
        {
            use crate::backend::num_bigint_backend::NumBigIntBackend as B;
            let (p, q, t) = bs::<B>(0, 8);
            // T = sum_k t(k) * prod(p(j), j<k) * prod(q(j), j>k), by
            // unfolding the combine recurrence (left terms gain a
            // factor Q_right, right terms gain a factor P_left).
            let mut prod_p = B::one();
            let mut prod_q = B::one();
            for k in 0..8u64 {
                let (pk, qk, _) = leaf::<B>(k);
                prod_p = B::mul(&prod_p, &pk);
                prod_q = B::mul(&prod_q, &qk);
            }
            let mut sum_t = B::zero();
            let mut p_prefix = B::one();
            // Suffix products q(k+1)*...*q(7): recomputed per term (k < 8).
            for k in 0..8u64 {
                let (_, _, tk) = leaf::<B>(k);
                let mut q_suffix = B::one();
                for j in (k + 1)..8u64 {
                    let (_, qj, _) = leaf::<B>(j);
                    q_suffix = B::mul(&q_suffix, &qj);
                }
                let term = B::mul(&B::mul(&tk, &p_prefix), &q_suffix);
                sum_t = B::add(&sum_t, &term);
                let (pk, _, _) = leaf::<B>(k);
                p_prefix = B::mul(&p_prefix, &pk);
            }
            let sum_t_over_q = sum_t;
            assert_eq!(B::to_decimal_string(&p), B::to_decimal_string(&prod_p));
            assert_eq!(B::to_decimal_string(&q), B::to_decimal_string(&prod_q));
            assert_eq!(
                B::to_decimal_string(&t),
                B::to_decimal_string(&sum_t_over_q)
            );
        }
    }

    #[test]
    fn small_digits() {
        #[cfg(feature = "num-bigint")]
        {
            use crate::backend::num_bigint_backend::NumBigIntBackend as B;
            assert_eq!(compute_pi::<B>(0), "3");
            assert!(compute_pi::<B>(1).starts_with("31"));
            assert!(compute_pi::<B>(10).starts_with("31415926535"));
            assert_eq!(compute_pi::<B>(100).len(), 101);
        }
    }

    #[test]
    fn first_1000_digits() {
        let expected = PI_1000.trim();
        assert_eq!(expected.len(), 1001);
        #[cfg(feature = "num-bigint")]
        {
            use crate::backend::num_bigint_backend::NumBigIntBackend as B;
            assert_eq!(compute_pi::<B>(1000), expected);
        }
        #[cfg(feature = "rug")]
        {
            use crate::backend::rug_backend::RugBackend as B;
            assert_eq!(compute_pi::<B>(1000), expected);
        }
        #[cfg(feature = "malachite")]
        {
            use crate::backend::malachite_backend::MalachiteBackend as B;
            assert_eq!(compute_pi::<B>(1000), expected);
        }
    }

    #[test]
    fn digits_10000_match_fixture_all_backends() {
        // Cross-check against the independent Python fixture, on every
        // compiled backend (spec correctness rule: identical output).
        let expected = fixture(10000);
        #[cfg(feature = "num-bigint")]
        {
            use crate::backend::num_bigint_backend::NumBigIntBackend as B;
            assert_eq!(compute_pi::<B>(10000), expected, "num-bigint");
        }
        #[cfg(feature = "rug")]
        {
            use crate::backend::rug_backend::RugBackend as B;
            assert_eq!(compute_pi::<B>(10000), expected, "rug");
        }
        #[cfg(feature = "malachite")]
        {
            use crate::backend::malachite_backend::MalachiteBackend as B;
            assert_eq!(compute_pi::<B>(10000), expected, "malachite");
        }
    }

    #[test]
    fn parallel_matches_sequential() {
        #[cfg(all(feature = "num-bigint", not(target_arch = "wasm32")))]
        {
            use crate::backend::num_bigint_backend::NumBigIntBackend as B;
            let seq = compute_pi::<B>(5000);
            // 4 threads exercises the sqrt-oversubscribe path; 8 exercises
            // the path where binary splitting yields a worker to the sqrt.
            let par4 = compute_pi_timed::<B>(5000, 4).0;
            let par8 = compute_pi_timed::<B>(5000, 8).0;
            assert_eq!(seq, par4);
            assert_eq!(seq, par8);
            assert_eq!(par4, fixture(10000)[..5001].to_string());
        }
    }

    /// Heavy correctness gate: 100k digits against the Python fixture.
    /// Run with `cargo test --release -- --ignored`.
    #[test]
    #[ignore = "heavy: 100k digits, run explicitly"]
    fn digits_100000_match_fixture_all_backends() {
        let expected = fixture(100000);
        #[cfg(feature = "num-bigint")]
        {
            use crate::backend::num_bigint_backend::NumBigIntBackend as B;
            assert_eq!(compute_pi::<B>(100000), expected, "num-bigint");
        }
        #[cfg(feature = "rug")]
        {
            use crate::backend::rug_backend::RugBackend as B;
            assert_eq!(compute_pi::<B>(100000), expected, "rug");
        }
        #[cfg(feature = "malachite")]
        {
            use crate::backend::malachite_backend::MalachiteBackend as B;
            assert_eq!(compute_pi::<B>(100000), expected, "malachite");
        }
    }

    /// Heavy correctness gate: 1M digits against the Python fixture.
    /// Run with `cargo test --release -- --ignored` (slow on num-bigint).
    #[test]
    #[ignore = "heavy: 1M digits, run explicitly"]
    fn digits_1000000_match_fixture_all_backends() {
        let expected = fixture(1000000);
        #[cfg(feature = "rug")]
        {
            use crate::backend::rug_backend::RugBackend as B;
            assert_eq!(compute_pi::<B>(1000000), expected, "rug");
        }
        #[cfg(feature = "malachite")]
        {
            use crate::backend::malachite_backend::MalachiteBackend as B;
            assert_eq!(compute_pi::<B>(1000000), expected, "malachite");
        }
        #[cfg(feature = "num-bigint")]
        {
            use crate::backend::num_bigint_backend::NumBigIntBackend as B;
            assert_eq!(compute_pi::<B>(1000000), expected, "num-bigint");
        }
    }
}
