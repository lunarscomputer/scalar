#!/usr/bin/env bash
# Build the WebAssembly demo into wasm/dist/ (M4 in the build spec).
#   ./wasm/build.sh
#   python3 -m http.server --directory wasm/dist 8000
#   # open http://localhost:8000
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"

rustup target add wasm32-unknown-unknown 2>/dev/null || true
cargo build --release --target wasm32-unknown-unknown --manifest-path "$here/Cargo.toml"

mkdir -p "$here/dist"
cp "$here/target/wasm32-unknown-unknown/release/scalar_wasm.wasm" "$here/dist/scalar_wasm.wasm"
cp "$here/index.html" "$here/main.js" "$here/worker.js" "$here/dist/"

echo "Built wasm/dist/. Serve it with:"
echo "  python3 -m http.server --directory $here/dist 8000"
