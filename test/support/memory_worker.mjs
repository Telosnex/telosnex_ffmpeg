// Test only: observe the real runtime's linear memory, including growth
// from inside Wasm. Report capacity through displayWidth on probe results.
let memory;
for (const key of ['instantiate', 'instantiateStreaming']) {
  const instantiate = WebAssembly[key];
  if (!instantiate) continue;
  WebAssembly[key] = async (...args) => {
    const result = await instantiate(...args);
    memory = Object.values((result.instance ?? result).exports)
        .find(value => value instanceof WebAssembly.Memory);
    return result;
  };
}
const send = self.postMessage.bind(self);
self.postMessage = (message, transfer) => {
  if (message.result?.displayWidth !== undefined) {
    message.result.displayWidth = memory?.buffer.byteLength ?? 0;
  }
  send(message, transfer);
};
const early = [];
self.onmessage = event => early.push(event);
await import('../packages/telosnex_ffmpeg/web/telosnex_ffmpeg_worker.mjs');
for (const event of early) self.onmessage(event);
