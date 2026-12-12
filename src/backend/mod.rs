//! Big-integer backend abstraction.
//!
//! Binary splitting only needs a small set of big-integer operations:
//! add, subtract, multiply, negate, integer square root, truncating
//! division, `10^n`, and decimal conversion. This trait captures exactly
//! those operations so backends can be swapped (and benchmarked against
//! each other) without touching the algorithm in [`crate::chudnovsky`].
//!
//! Contracts every adapter must honour (all are covered by tests):
//! * `div` truncates toward zero (like Rust's `/` on integers, GMP, and
//!   num-bigint). Adapters whose primitive division floors must adjust.
//!   `divmod` is the truncating pair `(a / b, a - (a / b) * b)` in one pass.
//! * `sqrt` is the floor of the square root; the argument is non-negative.
//! * `pow10(n)` is exact: `10^n`.
//! * `to_decimal_string` returns the exact decimal representation with no
//!   separators, `-` for negative values, `"0"` for zero. It may use a
//!   divide-and-conquer conversion when the backend's native conversion
//!   is quadratic (see the num-bigint adapter).

#[cfg(feature = "malachite")]
pub mod malachite_backend;
#[cfg(feature = "num-bigint")]
pub mod num_bigint_backend;
#[cfg(feature = "rug")]
pub mod rug_backend;

pub trait BigIntBackend {
    /// The backend's integer type. `Send` is required so independent
    /// binary-splitting subtrees can be computed on worker threads,
    /// and `Sync` so a combine's four multiplications can share its
    /// operands across pool workers (all three backend integer types
    /// are `Sync`: concurrent reads never mutate the source).
    type Int: Clone + Send + Sync;

    /// Short backend name for CLI/bench output (`"rug"`, `"malachite"`, ...).
    fn name() -> &'static str;

    fn zero() -> Self::Int;
    fn one() -> Self::Int;
    fn from_u64(n: u64) -> Self::Int;
    fn from_u128(n: u128) -> Self::Int;
    fn from_i128(n: i128) -> Self::Int;

    fn add(a: &Self::Int, b: &Self::Int) -> Self::Int;
    fn sub(a: &Self::Int, b: &Self::Int) -> Self::Int;
    fn mul(a: &Self::Int, b: &Self::Int) -> Self::Int;
    fn neg(a: &Self::Int) -> Self::Int;

    /// In-place `a *= b`. Backends should override to reuse `a`'s
    /// allocation where their primitive allows it (GMP especially);
    /// the default allocates a fresh product, like [`mul`](Self::mul).
    fn mul_assign(a: &mut Self::Int, b: &Self::Int) {
        *a = Self::mul(a, b);
    }
    /// In-place `a += b`. See [`mul_assign`](Self::mul_assign).
    fn add_assign(a: &mut Self::Int, b: &Self::Int) {
        *a = Self::add(a, b);
    }
    /// In-place `a *= m` for a single-limb multiplier. The bottom of
    /// the binary-splitting tree multiplies by many such small factors
    /// (the leaf factors `(6k-5)`, `(2k-1)`, …); a per-limb loop avoids
    /// the allocation and scratch overhead of a generic multiplication
    /// by a freshly built one-limb `Int`.
    fn mul_u64_inplace(a: &mut Self::Int, m: u64) {
        Self::mul_assign(a, &Self::from_u64(m));
    }

    fn is_zero(a: &Self::Int) -> bool;
    /// Floor of the square root. `a` must be non-negative.
    fn sqrt(a: &Self::Int) -> Self::Int;
    /// Truncating (toward zero) division, `b != 0`.
    fn div(a: &Self::Int, b: &Self::Int) -> Self::Int;
    /// Truncating division and remainder in a single division pass:
    /// `(q, r)` with `q` as in [`div`](Self::div) and `r = a - q*b`
    /// (so `r` is zero or has `a`'s sign). The default costs one
    /// division plus a multiply/subtract; backends override with their
    /// native divmod (GMP `tdiv_qr`, malachite/num-bigint magnitude
    /// divmod) because the divide-and-conquer decimal conversion does
    /// a divmod at every recursion node.
    fn divmod(a: &Self::Int, b: &Self::Int) -> (Self::Int, Self::Int) {
        let q = Self::div(a, b);
        let r = Self::sub(a, &Self::mul(&q, b));
        (q, r)
    }
    /// Exact `10^n`, computed efficiently (squaring / backend pow).
    fn pow10(n: usize) -> Self::Int;
    /// Exact decimal string; no separators.
    fn to_decimal_string(a: &Self::Int) -> String;
}

/// Names of every backend compiled into this build, in preference order
/// for the CLI default. Malachite first: it is the fastest backend in
/// every measurement in `bench/RESULTS.md` (1M/10M/100M digits, single-
/// and multi-threaded), ahead of rug/GMP, with the num-bigint pure-Rust
/// baseline last.
pub fn available_backends() -> Vec<&'static str> {
    [
        #[cfg(feature = "malachite")]
        malachite_backend::MalachiteBackend::name(),
        #[cfg(feature = "rug")]
        rug_backend::RugBackend::name(),
        #[cfg(feature = "num-bigint")]
        num_bigint_backend::NumBigIntBackend::name(),
    ]
    .to_vec()
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Backend contract tests, instantiated per compiled backend below.
    pub(crate) fn contract<B: BigIntBackend>() {
        // Basic arithmetic on values too large for u64.
        let a = B::from_u64(1_000_000_007);
        let b = B::from_u64(998_244_353);
        assert_eq!(B::to_decimal_string(&B::mul(&a, &b)), "998244359987710471");
        assert_eq!(B::to_decimal_string(&B::add(&a, &b)), "1998244360");
        assert_eq!(B::to_decimal_string(&B::sub(&a, &b)), "1755654");
        assert_eq!(B::to_decimal_string(&B::neg(&b)), "-998244353");

        // Zero / one / wide conversions.
        assert!(B::is_zero(&B::zero()));
        assert!(!B::is_zero(&B::one()));
        assert_eq!(B::to_decimal_string(&B::one()), "1");
        assert_eq!(B::to_decimal_string(&B::zero()), "0");
        let big: u128 = 340_282_366_920_938_463_463_374_607_431_768_211_455;
        assert_eq!(B::to_decimal_string(&B::from_u128(big)), big.to_string());
        assert_eq!(B::to_decimal_string(&B::from_i128(-1)), "-1");

        // pow10 must be exact, not a repeated-multiply approximation.
        assert_eq!(B::to_decimal_string(&B::pow10(0)), "1");
        assert_eq!(B::to_decimal_string(&B::pow10(20)), "100000000000000000000");

        // Integer sqrt is the floor.
        let n = B::pow10(18);
        assert_eq!(B::to_decimal_string(&B::sqrt(&n)), "1000000000");
        let m = B::add(&n, &B::one());
        assert_eq!(B::to_decimal_string(&B::sqrt(&m)), "1000000000");

        // Division truncates toward zero, including for negatives.
        let neg7 = B::neg(&B::from_u64(7));
        assert_eq!(
            B::to_decimal_string(&B::div(&B::from_u64(1000), &B::from_u64(7))),
            "142"
        );
        assert_eq!(B::to_decimal_string(&B::div(&neg7, &B::from_u64(2))), "-3");
        assert_eq!(B::to_decimal_string(&B::div(&B::from_u64(7), &neg7)), "-1");
        // Truncation toward zero (floor division would give -1 here).
        assert_eq!(
            B::to_decimal_string(&B::div(&B::from_u64(7), &B::neg(&B::from_u64(13)))),
            "0"
        );

        // divmod: one-pass truncating (quotient, remainder); the
        // remainder is zero or carries the dividend's sign.
        let (q, r) = B::divmod(&B::from_u64(1000), &B::from_u64(7));
        assert_eq!(B::to_decimal_string(&q), "142");
        assert_eq!(B::to_decimal_string(&r), "6");
        let (q, r) = B::divmod(&neg7, &B::from_u64(2));
        assert_eq!(B::to_decimal_string(&q), "-3");
        assert_eq!(B::to_decimal_string(&r), "-1");
        let (q, r) = B::divmod(&B::from_u64(7), &neg7);
        assert_eq!(B::to_decimal_string(&q), "-1");
        assert_eq!(B::to_decimal_string(&r), "0");
        let (q, r) = B::divmod(&B::from_u64(7), &B::neg(&B::from_u64(13)));
        assert_eq!(B::to_decimal_string(&q), "0");
        assert_eq!(B::to_decimal_string(&r), "7");

        // In-place ops agree with the allocating ones.
        let big = B::pow10(30);
        let mut acc = B::from_u64(12345);
        B::mul_u64_inplace(&mut acc, 1_000_000_007);
        assert_eq!(
            B::to_decimal_string(&acc),
            B::to_decimal_string(&B::mul(&B::from_u64(12345), &B::from_u64(1_000_000_007)))
        );
        B::mul_assign(&mut acc, &big);
        assert_eq!(
            B::to_decimal_string(&acc),
            B::to_decimal_string(&B::mul(
                &B::mul(&B::from_u64(12345), &B::from_u64(1_000_000_007)),
                &big
            ))
        );
        B::add_assign(&mut acc, &B::one());
        assert!(B::to_decimal_string(&acc).ends_with('1'));
        let mut neg_acc = B::neg(&B::from_u64(999));
        B::mul_u64_inplace(&mut neg_acc, 123);
        assert_eq!(B::to_decimal_string(&neg_acc), "-122877");
    }

    #[test]
    fn contract_num_bigint() {
        #[cfg(feature = "num-bigint")]
        contract::<num_bigint_backend::NumBigIntBackend>();
    }

    #[test]
    fn contract_rug() {
        #[cfg(feature = "rug")]
        contract::<rug_backend::RugBackend>();
    }

    #[test]
    fn contract_malachite() {
        #[cfg(feature = "malachite")]
        contract::<malachite_backend::MalachiteBackend>();
    }

    #[test]
    fn decimal_conversion_roundtrip_large() {
        // 10^5000 + 12345 must survive a decimal round-trip through every
        // backend's `to_decimal_string` (exercises any D&C conversion).
        #[cfg(feature = "num-bigint")]
        {
            use num_bigint_backend::NumBigIntBackend as B;
            let n = B::add(&B::pow10(5000), &B::from_u64(12345));
            let s = B::to_decimal_string(&n);
            assert_eq!(s.len(), 5001);
            assert!(s.starts_with('1'));
            assert!(s.ends_with("12345"));
            assert!(s[1..4996].chars().all(|c| c == '0'));
        }
        #[cfg(feature = "rug")]
        {
            use rug_backend::RugBackend as B;
            let n = B::add(&B::pow10(5000), &B::from_u64(12345));
            let s = B::to_decimal_string(&n);
            assert_eq!(s.len(), 5001);
            assert!(s.ends_with("12345"));
        }
        #[cfg(feature = "malachite")]
        {
            use malachite_backend::MalachiteBackend as B;
            let n = B::add(&B::pow10(5000), &B::from_u64(12345));
            let s = B::to_decimal_string(&n);
            assert_eq!(s.len(), 5001);
            assert!(s.ends_with("12345"));
        }
    }
}
