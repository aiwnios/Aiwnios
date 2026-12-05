/* AIWN MIR-WASM cooperative scheduler: one Worker, two saved WasmStates. */
'use strict';
onmessage = (event) => {
  const YIELD = 0x5949454c44n;
  try {
    const {bytes, memory, flags} = event.data;
    const table = new WebAssembly.Table({initial: 1, element: 'anyfunc'});
    const valid = WebAssembly.validate(bytes);
    new WebAssembly.Instance(new WebAssembly.Module(bytes), {
      env: {memory, __indirect_function_table: table,
        __aiwn_table_index: new WebAssembly.Global({value: 'i32', mutable: false}, table.length)}
    });
    const view = new DataView(memory.buffer);
    const base = view.getUint32(0, true);
    const contexts = [0x2000, 0x3000];
    const done = [false, false];
    const results = [];
    for (let turn = 0; turn < 8; turn++) {
      const task = turn & 1;
      view.setBigUint64(32, BigInt(contexts[task]), true);
      const result = table.get(base)(...Array(16).fill(0n));
      results.push(task + ':' + result.toString(16));
      Atomics.add(flags, task, 1);
      if (result !== YIELD)
        done[task] = true;
      else if (turn >= 6)
        throw new Error('task did not complete after three yields');
    }
    const magicCleared = contexts.every(p => view.getBigUint64(p, true) === 0n);
    const counts = [Atomics.load(flags, 0), Atomics.load(flags, 1)];
    const expected = [
      '0:5949454c44', '1:5949454c44',
      '0:5949454c44', '1:5949454c44',
      '0:5949454c44', '1:5949454c44', '0:4', '1:4'
    ];
    const ok = valid && done.every(Boolean) && magicCleared &&
      counts[0] === 4 && counts[1] === 4 &&
      results.length === expected.length && results.every((v, i) => v === expected[i]);
    Atomics.store(flags, 2, 1);
    Atomics.notify(flags, 2);
    postMessage({ok, valid, results, counts, magicCleared});
  } catch (error) {
    postMessage({ok: false, error: String(error), stack: error.stack});
  }
};
