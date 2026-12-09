// Web Worker: loads the WASM module, computes pi, posts the digit
// string back. Running it here keeps the demo page's timer responsive
// while the (blocking) WASM computation runs.

let instancePromise = null;

async function loadInstance() {
  if (!instancePromise) {
    instancePromise = (async () => {
      const response = await fetch(new URL("scalar_wasm.wasm", self.location.href));
      if (!response.ok) throw new Error(`HTTP ${response.status} loading scalar_wasm.wasm`);
      const bytes = await response.arrayBuffer();
      const { instance } = await WebAssembly.instantiate(bytes, {});
      return instance;
    })();
  }
  return instancePromise;
}

self.onmessage = async (event) => {
  const { digits } = event.data;
  const started = performance.now();
  try {
    const instance = await loadInstance();
    const ptr = instance.exports.scalar_pi_digits(digits);
    if (!ptr) throw new Error("scalar_pi_digits returned null");
    // Read memory only after the call returns: the buffer may have
    // detached/grown during computation.
    const view = new DataView(instance.exports.memory.buffer);
    const len = view.getUint32(ptr, true);
    const bytes = new Uint8Array(instance.exports.memory.buffer, ptr + 4, len);
    const text = new TextDecoder().decode(bytes);
    instance.exports.scalar_pi_free(ptr);
    self.postMessage({ ok: true, digits: text, elapsedMs: performance.now() - started });
  } catch (err) {
    self.postMessage({ ok: false, error: String(err && err.message ? err.message : err) });
  }
};
