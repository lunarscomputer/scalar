//! malachite adapter (LGPL-3.0, pure Rust).
//!
//! Uses `malachite-bigint`, malachite's num-bigint-compatible `BigInt`:
//! same operator surface as num-bigint, but multiplication uses
//! malachite's fast algorithms (including FFT for large operands).
//! Pure Rust makes this the candidate backend for the WebAssembly
//! build, where rug/GMP is not an option.
//!
//! Decimal conversion uses the backend's native conversion for
//! single-threaded/small inputs; the multi-threaded divide-and-conquer
//! converter in `chudnovsky` (built on this adapter's `divmod`) handles
//! the large parallel case, where native conversion was the serial tail.

use super::BigIntBackend;
use malachite_bigint::BigInt;
use num_integer::Integer;
use num_traits::{One, Pow, Signed, Zero};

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
    fn mul_assign(a: &mut Self::Int, b: &Self::Int) {
        *a *= b;
    }
    fn add_assign(a: &mut Self::Int, b: &Self::Int) {
        *a += b;
    }
    fn mul_u64_inplace(a: &mut Self::Int, m: u64) {
        *a *= m;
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
    fn divmod(a: &Self::Int, b: &Self::Int) -> (Self::Int, Self::Int) {
        // `Integer::div_rem` (num-integer contract) is floored on
        // paper; normalise to the truncating pair this trait promises.
        // When the floored remainder already carries `a`'s sign (or is
        // zero) the pair is already truncating and nothing changes.
        let (mut q, mut r) = a.div_rem(b);
        if !r.is_zero() && r.is_negative() != a.is_negative() && a.is_negative() != b.is_negative()
        {
            q += BigInt::one();
            r -= b;
        }
        (q, r)
    }
    fn pow10(n: usize) -> Self::Int {
        BigInt::from(10u32).pow(n as u32)
    }
    fn to_decimal_string(a: &Self::Int) -> String {
        a.to_string()
    }
}
