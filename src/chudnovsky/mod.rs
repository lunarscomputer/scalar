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
///
/// The products for `T` are formed first (they need the unmodified
/// `P_l`/`Q_l`); the second is accumulated into the first in place so
/// its allocation is reused instead of allocating a fresh sum.
fn combine<B: BigIntBackend>(left: Split<B>, right: Split<B>) -> Split<B> {
    let (mut p_l, mut q_l, t_l) = left;
    let (p_r, q_r, t_r) = right;
    let mut t = B::mul(&t_l, &q_r);
    let t2 = B::mul(&p_l, &t_r);
    B::add_assign(&mut t, &t2);
    B::mul_assign(&mut p_l, &p_r);
    B::mul_assign(&mut q_l, &q_r);
    (p_l, q_l, t)
}

/// Ranges of at most this many terms are accumulated leaf-by-leaf
/// (see [`leaf_block`]) instead of recursing to single leaves.
const LEAF_BLOCK: u64 = 32;

/// Accumulate `[l, r)` by folding leaves in one at a time with
/// in-place small multiplications: `P`/`Q`/`T` only ever get multiplied
/// by the leaf's small factors (`(6k-5)`, `(2k-1)`, `(6k-1)`, `k`, `C`)
/// or by `p_before * t(k)` where `t(k)` still fits in `i128`. This
/// avoids three fresh BigInt allocations per leaf and a generic
/// multiplication (with scratch) per bottom-of-tree node. Returns
/// `None` if any `t(k)` overflows `i128` (only at >~100M digits), in
/// which case the caller falls back to generic leaf combines.
fn leaf_block<B: BigIntBackend>(l: u64, r: u64) -> Option<Split<B>> {
    let (mut p, mut q, mut t) = leaf::<B>(l);
    for k in (l + 1)..r {
        let ku = k as i128;
        let p_small = (6 * ku - 5)
            .checked_mul(2 * ku - 1)?
            .checked_mul(6 * ku - 1)?;
        let a = 13591409i128.checked_add(545140134i128.checked_mul(ku)?)?;
        let t_mag = a.checked_mul(p_small)?;
        let tk = if k % 2 == 1 { -t_mag } else { t_mag };
        // T = T*q(k) + P*t(k), with q(k) = k^3 * C applied as four
        // single-limb multiplications.
        B::mul_u64_inplace(&mut t, k);
        B::mul_u64_inplace(&mut t, k);
        B::mul_u64_inplace(&mut t, k);
        B::mul_u64_inplace(&mut t, C);
        let prod = B::mul(&p, &B::from_i128(tk));
        B::add_assign(&mut t, &prod);
        // P *= p(k) factors; Q *= q(k) factors.
        B::mul_u64_inplace(&mut p, 6 * k - 5);
        B::mul_u64_inplace(&mut p, 2 * k - 1);
        B::mul_u64_inplace(&mut p, 6 * k - 1);
        B::mul_u64_inplace(&mut q, k);
        B::mul_u64_inplace(&mut q, k);
        B::mul_u64_inplace(&mut q, k);
        B::mul_u64_inplace(&mut q, C);
    }
    Some((p, q, t))
}

/// Cumulative leaf bits for terms `[0, x)`: `sum_k (log2 p(k) + log2 q(k))`
/// with `p(k) ≈ 72k^3` and `q(k) = C·k^3`, i.e. a constant
/// `log2(72) + log2(C) ≈ 59.45` bits per term plus `6·log2(k!)`,
/// evaluated by Stirling's approximation. Only used through
/// [`split_mid`], so small relative errors just shift the split by a
/// term or two.
fn cum_bits(x: u64) -> f64 {
    if x <= 1 {
        return 0.0;
    }
    let n = (x - 1) as f64;
    const PER_TERM: f64 = 59.454; // log2(72) + log2(640320^3 / 24)
    let stirling =
        (n * n.ln() - n) / std::f64::consts::LN_2 + 0.5 * (2.0 * std::f64::consts::PI * n).log2();
    n * PER_TERM + 6.0 * stirling
}

/// Split `[l, r)` at the term where cumulative leaf bits halve, so the
/// two halves' `(P, Q, T)` have near-equal bit lengths and the combine
/// multiplications are balanced. Splitting by term count instead puts
/// ~17–25% more bits in the right half (the `log k` growth), which the
/// FFT multiplies pay for as padding on the larger operand.
fn split_mid(l: u64, r: u64) -> u64 {
    debug_assert!(l + 1 < r);
    let target = 0.5 * (cum_bits(l) + cum_bits(r));
    let (mut lo, mut hi) = (l + 1, r - 1);
    while lo < hi {
        let mid = lo + (hi - lo) / 2;
        if cum_bits(mid) < target {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    lo.clamp(l + 1, r - 1)
}

/// Sequential binary splitting over `[l, r)`.
fn bs<B: BigIntBackend>(l: u64, r: u64) -> Split<B> {
    debug_assert!(l < r);
    if r - l == 1 {
        return leaf::<B>(l);
    }
    if r - l <= LEAF_BLOCK {
        if let Some(acc) = leaf_block::<B>(l, r) {
            return acc;
        }
        // Generic fallback for the (huge-`k`) overflow case.
        let mut acc = leaf::<B>(l);
        for k in (l + 1)..r {
            acc = combine::<B>(acc, leaf::<B>(k));
        }
        return acc;
    }
    let m = split_mid(l, r);
    let left = bs::<B>(l, m);
    let right = bs::<B>(m, r);
    combine::<B>(left, right)
}

/// Worker pool for parallel phases on native targets. On
/// wasm32-unknown-unknown there are no threads and rayon is not even
/// linked; the dummy type keeps signatures uniform and every parallel
/// path falls back to its sequential form there.
#[cfg(not(target_arch = "wasm32"))]
type Pool = rayon::ThreadPool;
#[cfg(target_arch = "wasm32")]
struct Pool;

/// Combine two adjacent ranges, fanning the four independent
/// multiplications (`P`, `Q`, and both `T` products) out over the pool
/// when the range is large enough for the top-of-tree latency to
/// matter. Near the root a single sequential combine is ~1/3 of the
/// whole parallel binary-splitting phase (four FFT multiplies of
/// half-size operands) while every other worker idles at the join;
/// at the leaves the fan-out overhead would dominate, hence the
/// range threshold. `range_terms` is the combine's term count, a
/// serviceable proxy for operand size (bits grow ~linearly in it).
fn combine_par<B: BigIntBackend>(
    left: Split<B>,
    right: Split<B>,
    range_terms: u64,
    _pool: Option<&Pool>,
) -> Split<B>
where
    B::Int: Send,
{
    #[cfg(not(target_arch = "wasm32"))]
    if _pool.is_some() && range_terms >= 2048 {
        let (p_l, q_l, t_l) = left;
        let (p_r, q_r, t_r) = right;
        let ((p, q), (t1, t2)) = rayon::join(
            || (B::mul(&p_l, &p_r), B::mul(&q_l, &q_r)),
            || (B::mul(&t_l, &q_r), B::mul(&p_l, &t_r)),
        );
        let mut t = t1;
        B::add_assign(&mut t, &t2);
        return (p, q, t);
    }
    let _ = range_terms;
    combine::<B>(left, right)
}

/// Grain size for parallel binary splitting: ranges of at most this
/// many terms run the sequential recursion. Sized so there are a few
/// dozen stealable tasks per worker — enough for the work-stealing
/// scheduler to balance the (size-growing) right-hand ranges, few
/// enough that task overhead is negligible against millisecond-plus
/// subtree computations.
fn par_grain(terms: u64, threads: usize) -> u64 {
    let denom = (threads as u64).saturating_mul(16).max(1);
    (terms / denom).clamp(256, 4096)
}

/// Work-stealing binary splitting: recursively split the range at
/// [`split_mid`], evaluate the halves under `rayon::join` (the pool
/// decides what actually runs concurrently and steals the larger
/// right-hand subtrees to idle workers), and combine — in parallel
/// at the top levels via [`combine_par`]. Unlike the previous
/// static-chunk + level-synchronous reduction, a combine starts the
/// moment its two halves are ready and no barrier idles workers
/// while the largest chunks finish.
fn bs_par<B: BigIntBackend>(l: u64, r: u64, grain: u64, pool: Option<&Pool>) -> Split<B>
where
    B::Int: Send,
{
    if r - l <= grain {
        return bs::<B>(l, r);
    }
    let m = split_mid(l, r);
    #[cfg(not(target_arch = "wasm32"))]
    if pool.is_some() {
        let (left, right) = rayon::join(
            || bs_par::<B>(l, m, grain, pool),
            || bs_par::<B>(m, r, grain, pool),
        );
        return combine_par::<B>(left, right, r - l, pool);
    }
    let left = bs_par::<B>(l, m, grain, pool);
    let right = bs_par::<B>(m, r, grain, pool);
    combine_par::<B>(left, right, r - l, pool)
}

/// Below this many decimal digits, the backend's native conversion
/// beats any divide-and-conquer overhead.
const DECIMAL_PAR_THRESHOLD: usize = 8192;

/// Divide-and-conquer leaves convert natively at or below this size.
const DECIMAL_LEAF_DIGITS: usize = 4096;

type Pow10Cache<B> =
    std::sync::Arc<std::sync::Mutex<std::collections::HashMap<usize, <B as BigIntBackend>::Int>>>;

fn pow10_cached<B: BigIntBackend>(cache: &Pow10Cache<B>, digits: usize) -> B::Int
where
    B::Int: Clone + Send,
{
    if let Some(p) = cache.lock().unwrap().get(&digits) {
        return p.clone();
    }
    let p = B::pow10(digits);
    cache.lock().unwrap().insert(digits, p.clone());
    p
}

/// Recursive core of [`decimal_string_parallel`]: `n` has at most
/// `digits` decimal digits; returns its zero-padded `digits`-length
/// rendering. Each internal node is one `divmod` by the cached
/// `10^(digits/2)`; the two halves are independent and run under
/// `rayon::join` when a pool is present.
fn decimal_conv_rec<B: BigIntBackend>(
    n: B::Int,
    digits: usize,
    cache: &Pow10Cache<B>,
    pool: Option<&Pool>,
) -> String
where
    B::Int: Clone + Send,
{
    if digits <= DECIMAL_LEAF_DIGITS || pool.is_none() {
        let s = B::to_decimal_string(&n);
        if s.len() < digits {
            let mut out = "0".repeat(digits - s.len());
            out.push_str(&s);
            out
        } else {
            s
        }
    } else {
        let right_digits = digits - digits / 2;
        let left_digits = digits - right_digits;
        let divisor = pow10_cached::<B>(cache, right_digits);
        let (q, r) = B::divmod(&n, &divisor);
        #[cfg(not(target_arch = "wasm32"))]
        if pool.is_some() {
            let (left, right) = rayon::join(
                || decimal_conv_rec::<B>(q, left_digits, cache, pool),
                || decimal_conv_rec::<B>(r, right_digits, cache, pool),
            );
            let mut out = left;
            out.push_str(&right);
            return out;
        }
        let mut out = decimal_conv_rec::<B>(q, left_digits, cache, pool);
        out.push_str(&decimal_conv_rec::<B>(r, right_digits, cache, pool));
        out
    }
}

/// Parallel divide-and-conquer decimal conversion of a non-negative
/// `value` known to have exactly `expected_digits` decimal digits
/// (the pi result: `digits + 1`). Falls back to the backend's native
/// conversion for small inputs, missing pools (single-threaded /
/// wasm), or implausible lengths. Measured against the malachite
/// native conversion on dense same-size integers: ~40% faster at
/// 1M digits, ~30% at 10M — the sequential D&C form is slower than
/// native, so parallelism is the point.
fn decimal_string_parallel<B: BigIntBackend>(
    value: B::Int,
    expected_digits: usize,
    pool: Option<&Pool>,
) -> String
where
    B::Int: Clone + Send,
{
    if pool.is_none() || expected_digits < DECIMAL_PAR_THRESHOLD {
        return B::to_decimal_string(&value);
    }
    let cache: Pow10Cache<B> =
        std::sync::Arc::new(std::sync::Mutex::new(std::collections::HashMap::new()));
    #[cfg(not(target_arch = "wasm32"))]
    {
        if let Some(pool) = pool {
            return pool
                .install(|| decimal_conv_rec::<B>(value, expected_digits, &cache, Some(pool)));
        }
    }
    decimal_conv_rec::<B>(value, expected_digits, &cache, pool)
}

/// Evaluate `(P, Q, T)` over `[0, terms)` using up to `threads`
/// workers from `pool` (a work-stealing [`bs_par`] tree; see its docs
/// for why this replaced the static-chunk + level-synchronous
/// reduction, which left workers idle at every barrier and ran the
/// root combine single-threaded).
fn binary_splitting<B: BigIntBackend>(terms: u64, threads: usize, pool: Option<&Pool>) -> Split<B>
where
    B::Int: Send,
{
    // Small jobs and single-threaded runs take the plain recursive
    // path; scheduling overhead would dominate otherwise. The wasm32
    // target has no pool, so it always takes this path too.
    let threads = if cfg!(target_arch = "wasm32") {
        1
    } else {
        threads
    };
    if threads <= 1 || terms < 1024 || pool.is_none() {
        return bs::<B>(0, terms);
    }
    let grain = par_grain(terms, threads);
    #[cfg(not(target_arch = "wasm32"))]
    if let Some(pool) = pool {
        return pool.install(|| bs_par::<B>(0, terms, grain, Some(pool)));
    }
    bs_par::<B>(0, terms, grain, pool)
}

/// `426880 * floor(sqrt(10005) * 10^total)`, the constant factor in
/// `pi = 426880 * sqrt(10005) * Q / T`.
///
/// It depends only on `total`, not on the series, so multi-threaded
/// native runs compute it on a worker thread while binary splitting runs.
fn scaled_factor<B: BigIntBackend>(total: usize) -> B::Int {
    let scale = B::pow10(total);
    let mut scaled = B::mul(&scale, &scale);
    B::mul_u64_inplace(&mut scaled, 10005);
    let mut factor = B::sqrt(&scaled);
    B::mul_u64_inplace(&mut factor, 426880);
    factor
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

    // One persistent pool for both parallel phases (binary splitting
    // and decimal conversion). Built per call so the requested thread
    // count is honoured even when a process computes pi repeatedly
    // with different counts (tests, the bench harness); the build
    // cost is negligible next to the >=1024-term jobs that use it.
    // A failed build (resource limits) degrades to sequential work.
    #[cfg(not(target_arch = "wasm32"))]
    let pool: Option<Pool> = if bs_threads > 1 && terms >= 1024 {
        rayon::ThreadPoolBuilder::new()
            .num_threads(bs_threads)
            .build()
            .ok()
    } else {
        None
    };
    #[cfg(target_arch = "wasm32")]
    let pool: Option<Pool> = None;

    let run = |timings: &mut Timings| -> String {
        std::thread::scope(|scope| {
            let factor_handle = if overlap {
                Some(scope.spawn(|| scaled_factor::<B>(total)))
            } else {
                None
            };

            let t0 = start_timer();
            let (_p, q, t) = binary_splitting::<B>(terms, bs_threads, pool.as_ref());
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
            // pi_digits is non-negative with exactly digits+1 decimal
            // digits, which is exactly what the parallel converter needs.
            let s = decimal_string_parallel::<B>(pi_digits, digits + 1, pool.as_ref());
            timings.decimal_conversion = timer_elapsed(t2);
            s
        })
    };

    // Run the whole computation inside the pool so the `rayon::join`s
    // in binary splitting and decimal conversion execute on pool
    // workers. (Both helpers also `install` defensively, which is a
    // no-op when already on a pool thread.)
    #[cfg(not(target_arch = "wasm32"))]
    let s = match &pool {
        Some(pool) => pool.install(|| run(&mut timings)),
        None => run(&mut timings),
    };
    #[cfg(target_arch = "wasm32")]
    let s = run(&mut timings);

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
            // 50k digits (~3.5k terms) is above both parallel thresholds
            // (pool binary splitting at >=1024 terms, parallel decimal
            // conversion at >=8192 digits), so this exercises the rayon
            // tree, parallel combines, and parallel conversion — not
            // just the sequential fallbacks.
            let seq = compute_pi::<B>(50000);
            // 4 threads exercises the sqrt-oversubscribe path; 8 exercises
            // the path where binary splitting yields a worker to the sqrt.
            let par4 = compute_pi_timed::<B>(50000, 4).0;
            let par8 = compute_pi_timed::<B>(50000, 8).0;
            assert_eq!(seq, par4);
            assert_eq!(seq, par8);
            assert_eq!(par4, fixture(100000)[..50001].to_string());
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
