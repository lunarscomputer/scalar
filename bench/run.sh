#!/usr/bin/env bash
# Run the benchmark harness and append a dated entry to bench/RESULTS.md.
# Usage: ./bench/run.sh [--digits 1000,10000,100000,1000000] [--threads 1] [--repeat 1]
set -euo pipefail

here="$(cd "$(dirname "$0")/.." && pwd)"
cd "$here"

dirty=""
[ -n "$(git status --porcelain 2>/dev/null)" ] && dirty=" (+ uncommitted working-tree changes)"
{
  echo ""
  echo "## $(date -Is) — commit $(git rev-parse --short HEAD 2>/dev/null || echo unknown)$dirty"
  echo ""
  echo "- CPU: $(lscpu 2>/dev/null | grep -m1 'Model name:' | sed 's/Model name:[[:space:]]*//' || uname -m)"
  echo "- OS: $(grep -m1 '^PRETTY_NAME=' /etc/os-release 2>/dev/null | cut -d= -f2- | tr -d '"' || uname -s) ($(uname -m)), kernel $(uname -r)"
  echo "- Threads: see the per-row column (bench --threads, default 1 here unless forwarded)"
  echo "- Features: rug,malachite,num-bigint (whatever is compiled in; unavailable backends are skipped)"
  echo ""
  cargo run --release --quiet --features rug,malachite --bin bench -- "$@"
} >> bench/RESULTS.md

tail -20 bench/RESULTS.md
