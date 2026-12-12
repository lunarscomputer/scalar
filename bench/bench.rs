//! Repeatable benchmark harness (M0/M2 in the build spec).
//!
//! Runs the *same* Chudnovsky code on every compiled-in backend at
//! each requested digit count, verifies that all backends (and the
//! independent Python fixture, when present) agree digit-for-digit,
//! and prints a Markdown table with per-phase timings.
//!
//! Usage:
//!   cargo run --release --features rug,malachite --bin bench -- \
//!       [--digits 1000,10000,100000,1000000] [--threads 1] [--repeat 3]
//!
//! A failing verification exits non-zero and blocks the table, per the
//! spec's correctness rules. Results are recorded in bench/RESULTS.md.

use scalar_pi::cli::compute;
use std::time::{Duration, Instant};

fn median(mut v: Vec<Duration>) -> Duration {
    v.sort();
    let n = v.len();
    if n == 0 {
        return Duration::ZERO;
    }
    if n % 2 == 1 {
        v[n / 2]
    } else {
        (v[n / 2 - 1] + v[n / 2]) / 2
    }
}

fn fixture_path(digits: usize) -> std::path::PathBuf {
    std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("fixtures")
        .join(format!("pi_{digits}.txt"))
}

fn usage() -> &'static str {
    "usage: bench [--digits 1000,10000,...] [--backends rug,malachite,num-bigint] [--threads N] [--repeat N]"
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let mut sizes: Vec<usize> = vec![1000, 10000, 100000, 1000000];
    let mut backends: Vec<String> = scalar_pi::backend::available_backends()
        .iter()
        .map(|s| s.to_string())
        .collect();
    let mut threads: usize = 1;
    // Median of 5 by default: single runs on frequency-scaling CPUs
    // vary by ±30% (see bench/RESULTS.md), which swamps the few-percent
    // effects most optimizations target. Pass --repeat 1 for a quick
    // smoke number.
    let mut repeat: usize = 5;

    let mut i = 1usize;
    while i < args.len() {
        let parse_list = |v: &str| -> Vec<String> { v.split(',').map(str::to_string).collect() };
        match args[i].as_str() {
            "--help" | "-h" => {
                println!("{}", usage());
                return;
            }
            "--digits" => {
                i += 1;
                sizes = parse_list(&args[i])
                    .iter()
                    .map(|s| s.parse().expect("--digits values must be numbers"))
                    .collect();
            }
            "--backends" => {
                i += 1;
                backends = parse_list(&args[i]);
            }
            "--threads" => {
                i += 1;
                threads = args[i].parse().expect("--threads must be a number");
            }
            "--repeat" => {
                i += 1;
                repeat = args[i].parse().expect("--repeat must be a number");
            }
            other => {
                eprintln!("unknown argument {other}\n{}", usage());
                std::process::exit(2);
            }
        }
        i += 1;
    }

    println!("| digits | backend | threads | median total (ms) | binary splitting (ms) | sqrt+divide (ms) | decimal conversion (ms) | verified |");
    println!("|---:|---|---:|---:|---:|---:|---:|:---:|");

    let mut all_ok = true;
    for &digits in &sizes {
        let fixture = std::fs::read_to_string(fixture_path(digits))
            .ok()
            .map(|s| s.trim().to_string());
        let mut reference: Option<String> = fixture.clone();
        for backend in &backends {
            let mut totals = Vec::new();
            let mut bs_v = Vec::new();
            let mut sd_v = Vec::new();
            let mut dc_v = Vec::new();
            let mut result: Option<String> = None;
            let mut unavailable = false;
            for _ in 0..repeat {
                let start = Instant::now();
                match compute(digits, Some(backend), threads) {
                    Ok((s, timings, _)) => {
                        totals.push(start.elapsed());
                        bs_v.push(timings.binary_splitting);
                        sd_v.push(timings.sqrt_and_divide);
                        dc_v.push(timings.decimal_conversion);
                        result = Some(s);
                    }
                    Err(e) => {
                        eprintln!("skipping backend {backend} at {digits} digits: {e}");
                        unavailable = true;
                        break;
                    }
                }
            }
            if unavailable {
                continue;
            }
            let result = result.unwrap();
            // With a fixture, every backend is checked against independent
            // digits. Without one, the first backend becomes the baseline
            // and the rest are checked against it; the baseline row itself
            // is not independently verified, so it must not say "yes".
            let verified = match &reference {
                None => {
                    reference = Some(result.clone());
                    None
                }
                Some(r) => Some(*r == result),
            };
            if verified == Some(false) {
                all_ok = false;
            }
            println!(
                "| {} | {} | {} | {} | {} | {} | {} | {} |",
                digits,
                backend,
                threads,
                median(totals).as_millis(),
                median(bs_v).as_millis(),
                median(sd_v).as_millis(),
                median(dc_v).as_millis(),
                match verified {
                    Some(true) => "yes",
                    Some(false) => "NO",
                    None => "baseline",
                },
            );
        }
    }
    if !all_ok {
        eprintln!("FAIL: backend outputs disagree (see table)");
        std::process::exit(1);
    }
}
