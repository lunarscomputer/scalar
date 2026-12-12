//! Thin CLI: `scalar <digits> [--backend NAME] [--threads N] [--timings] [--json]`.
//!
//! Default output (unchanged from v1) is a single line
//! `3.<digits> time_ms=<elapsed>` on stdout; `--timings` adds a phase
//! breakdown on stderr and `--json` emits a machine-readable object
//! (used by `bench/`) instead. The default backend is the fastest
//! compiled-in one in measurements (malachite, then rug, then
//! num-bigint); the default thread count is the physical core count
//! where detectable (hyperthread siblings share the AVX2 units the
//! FFT kernels saturate), else the available parallelism.

use crate::chudnovsky::{compute_pi_timed, Timings};
use std::time::Instant;

/// Compute `digits` decimal digits with a named backend (or the default).
/// Returns `(digit_string_without_point, timings, backend_name)`.
pub fn compute(
    digits: usize,
    backend: Option<&str>,
    threads: usize,
) -> Result<(String, Timings, &'static str), String> {
    let name = match backend {
        Some(n) => n.to_string(),
        None => default_backend()
            .ok_or_else(|| "no bigint backend compiled in".to_string())?
            .to_string(),
    };
    match name.as_str() {
        #[cfg(feature = "rug")]
        "rug" => {
            let (s, t) =
                compute_pi_timed::<crate::backend::rug_backend::RugBackend>(digits, threads);
            Ok((s, t, "rug"))
        }
        #[cfg(feature = "malachite")]
        "malachite" => {
            let (s, t) = compute_pi_timed::<crate::backend::malachite_backend::MalachiteBackend>(
                digits, threads,
            );
            Ok((s, t, "malachite"))
        }
        #[cfg(feature = "num-bigint")]
        "num-bigint" => {
            let (s, t) = compute_pi_timed::<crate::backend::num_bigint_backend::NumBigIntBackend>(
                digits, threads,
            );
            Ok((s, t, "num-bigint"))
        }
        other => Err(format!(
            "backend {other:?} is not compiled into this binary (available: {})",
            crate::backend::available_backends().join(", ")
        )),
    }
}

pub fn default_backend() -> Option<&'static str> {
    crate::backend::available_backends().first().copied()
}

pub fn default_threads() -> usize {
    let logical = std::thread::available_parallelism()
        .map(|n| n.get())
        .unwrap_or(1);
    #[cfg(target_os = "linux")]
    if let Some(physical) = physical_cores_linux() {
        return physical.min(logical).max(1);
    }
    logical
}

/// Physical core count on Linux from sysfs topology: the number of
/// distinct `(package id, core id)` pairs across online CPUs.
/// Hyperthread siblings share a core id, so this counts cores, not
/// logical processors. `None` on any read/parse surprise — callers
/// fall back to the logical count.
#[cfg(target_os = "linux")]
fn physical_cores_linux() -> Option<usize> {
    use std::collections::HashSet;
    let mut cores: HashSet<(u32, u32)> = HashSet::new();
    for entry in std::fs::read_dir("/sys/devices/system/cpu").ok()? {
        let Ok(entry) = entry else { continue };
        let name = entry.file_name();
        let Some(name) = name.to_str() else { continue };
        let Some(idx) = name.strip_prefix("cpu") else {
            continue;
        };
        if idx.is_empty() || !idx.bytes().all(|b| b.is_ascii_digit()) {
            continue;
        }
        let topo = entry.path().join("topology");
        let read_id = |file: &str| -> Option<u32> {
            std::fs::read_to_string(topo.join(file))
                .ok()?
                .trim()
                .parse()
                .ok()
        };
        // `package_id` is empty on some kernels/configurations; there
        // is then effectively one package, which is the `unwrap_or`.
        if let Some(core) = read_id("core_id") {
            cores.insert((read_id("package_id").unwrap_or(0), core));
        }
    }
    if cores.is_empty() {
        None
    } else {
        Some(cores.len())
    }
}

/// Historical helper: formatted one-line result at `digits` decimals
/// using the default backend, single-threaded.
pub fn run(digits: usize) -> String {
    let start = Instant::now();
    let (s, _, _) = compute(digits, None, 1).expect("a backend must be compiled in");
    let elapsed = start.elapsed();
    if digits >= 1 {
        format!("3.{} time_ms={}\n", &s[1..], elapsed.as_millis())
    } else {
        format!("{s} time_ms={}\n", elapsed.as_millis())
    }
}

fn usage(program: &str) -> String {
    format!(
        "usage: {program} <digits> [--backend rug|malachite|num-bigint] [--threads N] [--timings] [--json]\n\
         available backends: {}\n\
         <digits> is the number of digits after the decimal point",
        crate::backend::available_backends().join(", ")
    )
}

pub fn main_from_args() {
    let args: Vec<String> = std::env::args().collect();
    let mut digits: Option<usize> = None;
    let mut backend: Option<String> = None;
    let mut threads: Option<usize> = None;
    let mut timings_flag = false;
    let mut json = false;

    let mut i = 1usize;
    while i < args.len() {
        match args[i].as_str() {
            "--help" | "-h" => {
                println!("{}", usage(&args[0]));
                return;
            }
            "--timings" => timings_flag = true,
            "--json" => json = true,
            "--backend" => {
                i += 1;
                match args.get(i) {
                    // A backend name is a bare word; refusing a leading `-`
                    // catches `--backend --json` instead of treating the
                    // next flag as a backend.
                    Some(value) if !value.starts_with('-') => {
                        backend = Some(value.clone());
                    }
                    _ => {
                        eprintln!("--backend needs a value\n{}", usage(&args[0]));
                        std::process::exit(2);
                    }
                }
            }
            "--threads" => {
                i += 1;
                match args.get(i).and_then(|v| v.parse::<usize>().ok()) {
                    Some(value) if value >= 1 => threads = Some(value),
                    _ => {
                        eprintln!("--threads needs a positive integer\n{}", usage(&args[0]));
                        std::process::exit(2);
                    }
                }
            }
            other if !other.starts_with('-') && digits.is_none() => match other.parse::<usize>() {
                Ok(v) => digits = Some(v),
                Err(_) => {
                    eprintln!("invalid digits: {other}\n{}", usage(&args[0]));
                    std::process::exit(2);
                }
            },
            other => {
                eprintln!("unknown argument: {other}\n{}", usage(&args[0]));
                std::process::exit(2);
            }
        }
        i += 1;
    }

    let Some(digits) = digits else {
        eprintln!("{}", usage(&args[0]));
        std::process::exit(2);
    };
    let threads = threads.unwrap_or_else(default_threads);

    let start = Instant::now();
    let (s, timings, backend_name) = match compute(digits, backend.as_deref(), threads) {
        Ok(v) => v,
        Err(e) => {
            eprintln!("{e}");
            std::process::exit(2);
        }
    };
    let elapsed = start.elapsed();

    if json {
        println!(
            "{{\"digits\":{},\"backend\":\"{}\",\"threads\":{},\"time_ms\":{},\
             \"binary_splitting_ms\":{},\"sqrt_and_divide_ms\":{},\"decimal_conversion_ms\":{}}}",
            digits,
            backend_name,
            threads,
            elapsed.as_millis(),
            timings.binary_splitting.as_millis(),
            timings.sqrt_and_divide.as_millis(),
            timings.decimal_conversion.as_millis(),
        );
        return;
    }
    if timings_flag {
        eprintln!(
            "backend={} threads={} bs_ms={} sqrt_div_ms={} decimal_ms={} total_ms={}",
            backend_name,
            threads,
            timings.binary_splitting.as_millis(),
            timings.sqrt_and_divide.as_millis(),
            timings.decimal_conversion.as_millis(),
            elapsed.as_millis(),
        );
    }
    if digits == 0 {
        println!("3 time_ms={}", elapsed.as_millis());
    } else {
        println!("3.{} time_ms={}", &s[1..], elapsed.as_millis());
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn default_threads_is_sane() {
        let logical = std::thread::available_parallelism()
            .map(|n| n.get())
            .unwrap_or(1);
        let d = default_threads();
        assert!(
            d >= 1 && d <= logical,
            "default_threads={d} logical={logical}"
        );
    }

    #[test]
    fn run_formats_point_after_first_digit() {
        assert!(run(10).starts_with("3.1415926535 time_ms="), "{}", run(10));
        assert!(run(0).starts_with("3 time_ms="));
    }

    #[test]
    fn compute_dispatches_and_rejects_unknown_backends() {
        let (s, timings, name) = compute(100, None, 1).unwrap();
        assert!(["rug", "malachite", "num-bigint"].contains(&name));
        assert_eq!(s.len(), 101);
        assert!(s.starts_with("31415926535"));
        let _ = timings;
        assert!(compute(100, Some("nope"), 1).is_err());
    }
}
