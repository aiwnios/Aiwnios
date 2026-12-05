/* Return-twice SetJmp -> Yield -> LongJmp continuation regression. */
'use strict';
onmessage = (event) => {
  const YIELD = 0x5949454c44n, LONGJMP = 0x4c4f4e474a4d50n;
  try {
    const {bytes, memory, flags} = event.data;
    const table = new WebAssembly.Table({initial: 1, element: 'anyfunc'});
    const valid = WebAssembly.validate(bytes);
    new WebAssembly.Instance(new WebAssembly.Module(bytes), {
      env: {memory, __indirect_function_table: table,
        __aiwn_table_index: new WebAssembly.Global({value: 'i32', mutable: false}, table.length)}
    });
    const view = new DataView(memory.buffer);
    const base = view.getUint32(0, true), state = 0x2000;
    view.setBigUint64(32, BigInt(state), true);
    const results = [];
    for (let call = 0; call < 3; call++) {
      const result = table.get(base)(...Array(16).fill(0n));
      results.push(result.toString(16));
      postMessage({progress: true, call, result: result.toString(16), pc: view.getBigUint64(state + 8, true).toString(16)});
      Atomics.add(flags, 0, 1);
      if (call === 0) view.setBigUint64(32, 0x3000n, true);
      if (call === 1) view.setBigUint64(32, 0x2000n, true);
      if (call === 0 && result !== YIELD) throw new Error('initial SetJmp did not yield');
      if (call === 1 && result !== LONGJMP) throw new Error('LongJmp did not reach host');
      if (call === 1 && (view.getBigUint64(state + 16, true) !== 1n ||
                         view.getBigUint64(state + 32, true) !== 1n ||
                         view.getBigUint64(state + 8, true) !== 5n ||
                         view.getBigUint64(state + 24, true) !== 0x100000n ||
                         view.getBigUint64(state + 40, true) !== 0x100000n))
        throw new Error('continuation function/pc/resume/frame payload missing: pc=' +
          view.getBigUint64(state + 8, true) + ' resume=' + view.getBigUint64(state + 32, true) +
          ' rbp=' + view.getBigUint64(state + 24, true).toString(16) +
          ' frame-top=' + view.getBigUint64(state + 40, true).toString(16));
      if (call === 2 && result !== 10n)
        throw new Error('SetJmp did not return twice: final=' + result + ' resume-local=' +
          view.getBigUint64(0x4000, true) + ' state-pc=' + view.getBigUint64(state + 8, true) +
          ' prior=' + results.join(','));
    }
    const magicCleared = view.getBigUint64(state, true) === 0n;
    const count = Atomics.load(flags, 0);
    const snapshot = [2, 3].map(i => view.getBigUint64(state + i * 8, true).toString(16));
    const debugLayout = snapshot[0] === '1' && snapshot[1] === '100000';
    const ok = valid && magicCleared && debugLayout && count === 3 && results.join(',') ===
      ['5949454c44', '4c4f4e474a4d50', 'a'].join(',');
    Atomics.store(flags, 1, 1);
    Atomics.notify(flags, 1);
    postMessage({ok, valid, results, count, magicCleared, debugLayout, snapshot});
  } catch (error) {
    postMessage({ok: false, error: String(error), stack: error.stack});
  }
};
