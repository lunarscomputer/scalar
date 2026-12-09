//! WebAssembly entry points for the Scalar demo page.
//!
//! Minimal hand-rolled ABI (no wasm-bindgen dependency, so the build
//! is a single `cargo build --target wasm32-unknown-unknown`):
//!
//! * `scalar_pi_digits(decimals: u32) -> *mut u8` computes pi to
//!   `decimals` digits after the decimal point and returns a pointer
//!   to a leaked buffer laid out as
//!   `[len: u32 little-endian][digit bytes][0]`, where the digit bytes
//!   are `"3"` followed by `decimals` digits (no decimal point).
//! * `scalar_pi_free(ptr)` releases that buffer.
//!
//! Computation is a single binary-splitting pass (the algorithm is
//! all-or-nothing: no digit is final until the sqrt/divide at the
//! end). The demo page therefore computes in a Web Worker and then
//! streams the resulting digits into view progressively; the README
//! says this plainly rather than implying per-digit streaming from
//! the algorithm itself.

use scalar_pi::backend::malachite_backend::MalachiteBackend;
use scalar_pi::chudnovsky::compute_pi_timed;

/// Compute pi digits. See the module docs for the buffer layout.
#[no_mangle]
pub extern "C" fn scalar_pi_digits(decimals: u32) -> *mut u8 {
    let (digits, _timings) = compute_pi_timed::<MalachiteBackend>(decimals as usize, 1);
    let bytes = digits.into_bytes();
    let mut buffer = Vec::with_capacity(4 + bytes.len() + 1);
    buffer.extend_from_slice(&(bytes.len() as u32).to_le_bytes());
    buffer.extend_from_slice(&bytes);
    buffer.push(0);
    Box::leak(buffer.into_boxed_slice()).as_mut_ptr()
}

/// Release a buffer returned by [`scalar_pi_digits`].
#[no_mangle]
pub unsafe extern "C" fn scalar_pi_free(ptr: *mut u8) {
    if ptr.is_null() {
        return;
    }
    let len = u32::from_le_bytes(std::ptr::read(ptr as *const [u8; 4])) as usize;
    let slice = std::slice::from_raw_parts_mut(ptr, 4 + len + 1);
    drop(Box::from_raw(slice as *mut [u8]));
}
