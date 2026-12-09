//! malachite adapter (LGPL-3.0, pure Rust).
//!
//! Uses `malachite-bigint`, malachite's num-bigint-compatible `BigInt`:
//! same operator surface as num-bigint, but multiplication uses
//! malachite's fast algorithms (including FFT for large operands).
//! Pure Rust makes this the candidate backend for the WebAssembly
//! build, where rug/GMP is not an option.
//!
//! Decimal conversion initially uses the backend's native conversion;
//! `bench/RESULTS.md` records whether it is a bottleneck at 1M digits
//! (if it is, this adapter gets the same divide-and-conquer treatment
//! as the num-bigint adapter — see the spec).

use super::BigIntBackend;
use malachite_bigint::BigInt;
use num_traits::{One, Pow, Zero};

pub struct MalachiteBackend;

impl BigIntBackend for MalachiteBackend {
    type Int = BigInt;

    fn name() -> &'static str {
        "malachite"
    }
    fn zero() -> Self::Int {
        BigInt::zero()
    }
    fn one() -> Self::Int {
        BigInt::one()
    }
    fn from_u64(n: u64) -> Self::Int {
        BigInt::from(n)
    }
    fn from_u128(n: u128) -> Self::Int {
        BigInt::from(n)
    }
    fn from_i128(n: i128) -> Self::Int {
        BigInt::from(n)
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
        // malachite-bigint's `/` mirrors num-bigint (truncating);
        // the backend contract test pins this down for negatives.
        a / b
    }
    fn pow10(n: usize) -> Self::Int {
        BigInt::from(10u32).pow(n as u32)
    }
    fn to_decimal_string(a: &Self::Int) -> String {
        a.to_string()
    }
}
