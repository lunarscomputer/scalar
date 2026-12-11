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
    /// binary-splitting subtrees can be computed on worker threads.
    type Int: Clone + Send;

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

    fn is_zero(a: &Self::Int) -> bool;
    /// Floor of the square root. `a` must be non-negative.
    fn sqrt(a: &Self::Int) -> Self::Int;
    /// Truncating (toward zero) division, `b != 0`.
    fn div(a: &Self::Int, b: &Self::Int) -> Self::Int;
    /// Exact `10^n`, computed efficiently (squaring / backend pow).
    fn pow10(n: usize) -> Self::Int;
    /// Exact decimal string; no separators.
    fn to_decimal_string(a: &Self::Int) -> String;
}

/// Names of every backend compiled into this build, in preference order
/// for the CLI default (fastest native first, pure-Rust baseline last).
pub fn available_backends() -> Vec<&'static str> {
    [
        #[cfg(feature = "rug")]
        rug_backend::RugBackend::name(),
        #[cfg(feature = "malachite")]
        malachite_backend::MalachiteBackend::name(),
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
