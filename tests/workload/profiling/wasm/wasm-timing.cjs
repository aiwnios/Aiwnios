'use strict';
// Diagnostic preload. Do not mix these measurements with uninstrumented timing.
const fs = require('node:fs');
const {isMainThread, threadId} = require('node:worker_threads');
if (isMainThread && process.env.AIWN_WASM_PROFILE_OUT) {
  const wasm = globalThis.WebAssembly;
  const NativeModule = wasm.Module;
  const records = [];
  const limit = 100000;
  let dropped = 0;
  let nextId = 0;
  const modules = new WeakMap();
  const t0 = process.hrtime.bigint();
  function now() { return Number(process.hrtime.bigint() - t0); }
  function scope() {
    // Capture outside each measured operation; sites can be renamed, so retain
    // the actual source frame as evidence and leave unknown calls unclassified.
    const caller = new Error().stack.split('\n')[3].trim();
    if (/aiwnLinkJitAt/.test(caller)) return ['worker-jit-link', caller];
    if (/aiwnLateLink/.test(caller)) return ['guest-jit-link', caller];
    if (/aiwnSetupCoreWorker/.test(caller)) return ['worker-hcrt-link', caller];
    if (/instantiateFromBytes|instantiateAsync/.test(caller)) return ['emscripten-runtime-load', caller];
    if (/aiwnLoadBundle|aiwnBootBundle|aiwnLinkBundleAsync/i.test(caller)) return ['hcrt-load', caller];
    return ['unknown', caller];
  }
  function start(op, arg, label) {
    return {op, id: ++nextId, scope: label[0], caller: label[1],
      input_bytes: ArrayBuffer.isView(arg) || arg instanceof ArrayBuffer ? arg.byteLength : null,
      module_id: arg instanceof NativeModule ? modules.get(arg) ?? null : null, t0_ns: now()};
  }
  function finish(rec, outcome, obj) {
    rec.elapsed_ns = now() - rec.t0_ns;
    rec.outcome = outcome;
    if (outcome === 'ok') {
      const mod = obj instanceof NativeModule ? obj : obj?.module;
      if (mod instanceof NativeModule && !modules.has(mod)) modules.set(mod, rec.id);
    }
    if (records.length < limit) records.push(rec);
    else dropped++;
  }
  for (const name of ['Module','Instance']) {
    wasm[name] = new Proxy(wasm[name], {
      construct(target, args, newTarget) {
        const rec = start(name, args[0], scope());
        try {
          const obj = Reflect.construct(target, args, newTarget);
          finish(rec, 'ok', obj);
          return obj;
        } catch (err) {
          finish(rec, 'error');
          throw err;
        }
      },
    });
  }
  for (const name of ['compile','compileStreaming','instantiate','instantiateStreaming']) {
    const orig = wasm[name];
    if (typeof orig !== 'function') continue;
    wasm[name] = function(...args) {
      const rec = start(name, args[0], scope());
      try {
        return orig.apply(this, args).then(
          obj => { finish(rec, 'ok', obj); return obj; },
          err => { finish(rec, 'error'); throw err; });
      } catch (err) {
        finish(rec, 'error');
        throw err;
      }
    };
  }
  process.on('exit', code => {
    fs.writeFileSync(process.env.AIWN_WASM_PROFILE_OUT, JSON.stringify({
      schema: 1, code, dropped, threadId, scope: 'main-thread-only',
      runtime: process.version, v8: process.versions.v8, arch: process.arch,
      webassembly: Object.getOwnPropertyNames(wasm), exec_argv: process.execArgv,
      events: records,
    }, null, 2) + '\n');
  });
}
