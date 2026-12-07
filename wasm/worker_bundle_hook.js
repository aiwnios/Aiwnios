/* Post-JS hook for sharing the compiled AOT HCRT WebAssembly.Module with
 * Emscripten pthread workers.  Loaded via --post-js so both PThread (main
 * thread) and self.onmessage (worker) are already defined. */
if (ENVIRONMENT_IS_PTHREAD) {
  const origOnMessage = self.onmessage;
  const wrappedOnMessage = function(e) {
    if (e && e.data && e.data.cmd === 'aiwnBundle') {
      Module.aiwnBundleModule = e.data.module;
      return;
    }
    const r = origOnMessage(e);
    /* Emscripten's cmd == 1 handler runs startWorker(), which resets
     * self.onmessage = origOnMessage; restore our wrapper immediately. */
    if (e && e.data && e.data.cmd === 1 && self.onmessage === origOnMessage)
      self.onmessage = wrappedOnMessage;
    return r;
  };
  self.onmessage = wrappedOnMessage;
} else if (typeof PThread !== 'undefined') {
  const sendBundle = (w, mod) => {
    try { w.postMessage({cmd: 'aiwnBundle', module: mod}); } catch (e) {}
  };
  Module.aiwnShareBundleModule = function(mod) {
    Module.aiwnBundleModule = mod;
    for (const w of PThread.unusedWorkers) sendBundle(w, mod);
    for (const w of Object.values(PThread.pthreads)) sendBundle(w, mod);
  };
  const origLoad = PThread.loadWasmModuleToWorker;
  PThread.loadWasmModuleToWorker = function(worker) {
    const p = origLoad.call(this, worker);
    if (Module.aiwnBundleModule)
      p.then(() => sendBundle(worker, Module.aiwnBundleModule));
    return p;
  };
}
