//! num-bigint adapter (MIT/Apache-2.0, pure Rust).
//!
//! This is the baseline backend: correct and dependency-free, but
//! num-bigint has no FFT multiplication, so it is expected to lose at
//! large digit counts. See `bench/RESULTS.md` for measured numbers.
//!
//! Its native decimal conversion is quadratic (repeated chunk
//! division), which dominates at 1M digits, so [`BigIntBackend::to_decimal_string`]
//! is overridden with a divide-and-conquer conversion: split the
//! magnitude at half its decimal digits, convert each half recursively,
//! and zero-pad the right half. Cost is a handful of large divisions
//! (the same class of operation binary splitting already pays for),
//! instead of O(n^2) small divisions.

use super::BigIntBackend;
use num_bigint::{BigInt as NBig, BigUint, Sign};
use num_traits::{One, Pow, Zero};

pub struct NumBigIntBackend;

impl BigIntBackend for NumBigIntBackend {
    type Int = NBig;

    fn name() -> &'static str {
        "num-bigint"
    }
    fn zero() -> Self::Int {
        NBig::zero()
    }
    fn one() -> Self::Int {
        NBig::one()
    }
    fn from_u64(n: u64) -> Self::Int {
        NBig::from(n)
    }
    fn from_u128(n: u128) -> Self::Int {
        NBig::from(n)
    }
    fn from_i128(n: i128) -> Self::Int {
        NBig::from(n)
    }
    fn add(a: &Self::Int, b: &Self::Int) -> Self::Int {
        a + b
    }
    fn sub(a: &Self::Int, b: &Self::Int) -> Self::Int {
        a - b
    }
    fn mul(a: &Self::Int, b: &Self::Int) -> Self::Int {
        a * b
    }
    fn neg(a: &Self::Int) -> Self::Int {
        -a
    }
    fn is_zero(a: &Self::Int) -> bool {
        a.is_zero()
    }
    fn sqrt(a: &Self::Int) -> Self::Int {
        a.sqrt()
    }
    fn div(a: &Self::Int, b: &Self::Int) -> Self::Int {
        a / b
    }
    fn pow10(n: usize) -> Self::Int {
        // Exponentiation by squaring in the backend, *not* a loop of
        // single multiplications by 10 (that is O(digits^2) limb ops;
        // it was the first bottleneck found at 100k+ digits).
        NBig::from(10u32).pow(n as u32)
    }
    fn to_decimal_string(a: &Self::Int) -> String {
        let (sign, magnitude) = (a.sign(), a.magnitude().clone());
        if magnitude.is_zero() {
            return "0".to_string();
        }
        let body = magnitude_to_decimal(&magnitude);
        if sign == Sign::Minus {
            format!("-{body}")
        } else {
            body
        }
    }
}

/// Below this many decimal digits the backend's native conversion is
/// cheaper than the recursion overhead; above it, divide-and-conquer wins.
const DC_THRESHOLD_DIGITS: usize = 4096;

fn magnitude_to_decimal(n: &BigUint) -> String {
    // Estimate decimal digits from the bit length: digits ~= bits * log10(2).
    let bits = n.bits();
    let est_digits = (bits as f64 * std::f64::consts::LOG10_2) as usize + 1;
    if est_digits <= DC_THRESHOLD_DIGITS {
        return n.to_string();
    }
    let half = est_digits / 2;
    let divisor = BigUint::from(10u32).pow(half as u32);
    let quotient = n / &divisor;
    let remainder = n % &divisor;
    let mut out = magnitude_to_decimal(&quotient);
    let right = magnitude_to_decimal(&remainder);
    // The right half represents exactly `half` decimal digits.
    if right.len() < half {
        out.push_str(&"0".repeat(half - right.len()));
    }
    out.push_str(&right);
    out
}

#[cfg(test)]
mod tests {
    #[test]
    fn dc_conversion_matches_native() {
        use super::*;
        // Compare D&C against num-bigint's own conversion on structured
        // values (including internal zero runs the padding must restore).
        for digits in [5000usize, 10000, 12345] {
            let n = NBig::from(10u32).pow(digits as u32) + NBig::from(987654321u64);
            assert_eq!(
                NumBigIntBackend::to_decimal_string(&n),
                n.to_string(),
                "digits={digits}"
            );
            let just_below = NBig::from(10u32).pow(digits as u32) - NBig::one();
            assert_eq!(
                NumBigIntBackend::to_decimal_string(&just_below),
                just_below.to_string(),
                "digits={digits} (all nines)"
            );
        }
    }
}
