// Demo page controller: runs the WASM computation in a Worker, shows
// a live elapsed timer while it runs, then streams the computed
// digits into view in chunks and, once complete, shows the SHA-256
// of the digit string and the exact compute time measured in the
// worker. (Binary splitting is all-or-nothing — see wasm/src/lib.rs —
// so "streaming" here is the progressive display of the finished
// result, stated honestly on the page itself.)

const worker = new Worker(new URL("worker.js", import.meta.url), { type: "classic" });

const digitsInput = document.getElementById("digits");
const computeBtn = document.getElementById("compute");
const timerEl = document.getElementById("timer");
const statusEl = document.getElementById("status");
const outputEl = document.getElementById("output");
const metaEl = document.getElementById("meta");
const copyBtn = document.getElementById("copy");

let fullDigits = "";
let revealed = 0;
let timerFrame = null;
let startedAt = 0;

function tickTimer() {
  const ms = performance.now() - startedAt;
  timerEl.textContent = `${(ms / 1000).toFixed(2)} s`;
  timerFrame = requestAnimationFrame(tickTimer);
}

function stopTimer() {
  if (timerFrame !== null) cancelAnimationFrame(timerFrame);
  timerFrame = null;
}

function revealNextChunk() {
  if (revealed >= fullDigits.length) return;
  const next = Math.min(fullDigits.length, revealed + 4000);
  // Insert the decimal point after the leading "3".
  const chunk = fullDigits.slice(revealed, next);
  outputEl.textContent += revealed === 0 ? `3.${chunk.slice(1)}` : chunk;
  revealed = next;
  requestAnimationFrame(revealNextChunk);
}

async function sha256Hex(text) {
  const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(text));
  return [...new Uint8Array(digest)].map((b) => b.toString(16).padStart(2, "0")).join("");
}

computeBtn.addEventListener("click", () => {
  const digits = Number.parseInt(digitsInput.value, 10);
  if (!Number.isInteger(digits) || digits < 1 || digits > 1000000) {
    statusEl.textContent = "Enter a whole number of digits between 1 and 1,000,000.";
    return;
  }
  fullDigits = "";
  revealed = 0;
  outputEl.textContent = "";
  metaEl.textContent = "";
  copyBtn.disabled = true;
  computeBtn.disabled = true;
  statusEl.textContent = "Computing in WebAssembly (malachite backend, single thread)…";
  startedAt = performance.now();
  stopTimer();
  tickTimer();
  worker.postMessage({ digits });
});

worker.onmessage = async (event) => {
  stopTimer();
  computeBtn.disabled = false;
  const data = event.data;
  if (!data.ok) {
    timerEl.textContent = "error";
    statusEl.textContent = `WebAssembly computation failed: ${data.error}`;
    return;
  }
  fullDigits = data.digits;
  statusEl.textContent = "Computed — streaming digits:";
  timerEl.textContent = `${(data.elapsedMs / 1000).toFixed(3)} s (compute)`;
  revealNextChunk();
  const hash = await sha256Hex(fullDigits);
  metaEl.textContent =
    `${fullDigits.length - 1} digits after the point · ` +
    `compute ${(data.elapsedMs / 1000).toFixed(3)} s · sha256 ${hash}`;
  copyBtn.disabled = false;
};

copyBtn.addEventListener("click", async () => {
  if (!fullDigits) return;
  await navigator.clipboard.writeText(`3.${fullDigits.slice(1)}`);
  statusEl.textContent = "Copied to clipboard.";
});
