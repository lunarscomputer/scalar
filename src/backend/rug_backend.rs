//! rug adapter (LGPL-3.0, GMP bindings).
//!
//! GMP provides FFT multiplication and subquadratic base conversion.
//! (In this repo's measurements malachite is nevertheless faster at
//! 1M–100M digits — see `bench/RESULTS.md` — so the CLI default prefers
//! malachite when both are compiled in.) It needs a C toolchain to
//! build: either system GMP headers
//! (`gmp-devel` / `libgmp-dev`) or `m4` + `gcc` so the bundled GMP
//! source in `gmp-mpfr-sys` can be compiled. See README "Building".
//!
//! rug arithmetic on references is lazy (`&a * &b` yields an
//! incomplete-computation value), so every op ends in `.complete()`.

use super::BigIntBackend;
use rug::ops::Pow;
use rug::{Complete, Integer};

pub struct RugBackend;

impl BigIntBackend for RugBackend {
    type Int = Integer;

    fn name() -> &'static str {
        "rug"
    }
    fn zero() -> Self::Int {
        Integer::from(0)
    }
    fn one() -> Self::Int {
        Integer::from(1)
    }
    fn from_u64(n: u64) -> Self::Int {
        Integer::from(n)
    }
    fn from_u128(n: u128) -> Self::Int {
        Integer::from(n)
    }
    fn from_i128(n: i128) -> Self::Int {
        Integer::from(n)
    }
    fn add(a: &Self::Int, b: &Self::Int) -> Self::Int {
        (a + b).complete()
    }
    fn sub(a: &Self::Int, b: &Self::Int) -> Self::Int {
        (a - b).complete()
    }
    fn mul(a: &Self::Int, b: &Self::Int) -> Self::Int {
        (a * b).complete()
    }
    fn neg(a: &Self::Int) -> Self::Int {
        (-a).complete()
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
        a.sqrt_ref().complete()
    }
    fn div(a: &Self::Int, b: &Self::Int) -> Self::Int {
        // rug's `/` for Integer is GMP truncating division.
        (a / b).complete()
    }
    fn divmod(a: &Self::Int, b: &Self::Int) -> (Self::Int, Self::Int) {
        // GMP `mpz_tdiv_qr`: truncating quotient and remainder whose
        // sign follows the dividend — exactly the trait contract.
        a.div_rem_ref(b).complete()
    }
    fn pow10(n: usize) -> Self::Int {
        Integer::from(10).pow(n as u32)
    }
    fn to_decimal_string(a: &Self::Int) -> String {
        a.to_string_radix(10)
    }
}
