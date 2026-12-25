/* AIWN links the AOT image as one module. JIT code is linked into the same
 * function table as it is compiled. */

/* Emscripten's JS API needs Number for i32/f32/f64 parameters and BigInt for
 * i64 parameters.  MIR's uniform bit-pattern ABI deliberately knows nothing
 * about libc's signatures, so recover the main module's table signature map
 * from its binary instead of special-casing individual C functions. */
function aiwnWasmReader(bytes) {
  const data = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
  let at = 8;
  const u32 = () => {
    let value = 0, shift = 0, byte;
    do {
      byte = data[at++];
      value += (byte & 0x7f) * 2 ** shift;
      shift += 7;
    } while (byte & 0x80);
    return value;
  };
  const i64 = () => {
    let value = 0n, shift = 0n, byte;
    do {
      byte = data[at++];
      value |= BigInt(byte & 0x7f) << shift;
      shift += 7n;
    } while (byte & 0x80);
    if (shift < 64n && (byte & 0x40)) value |= -1n << shift;
    return value;
  };
  const limits = () => {
    const flags = u32();
    u32();
    if (flags & 1) u32();
  };
  const types = [], functions = [], tableTypes = [];
  while (at < data.length) {
    const id = data[at++], size = u32(), end = at + size;
    if (id === 1) {
      for (let n = u32(); n--;) {
        if (data[at++] !== 0x60) throw new Error('AIWN invalid main function type');
        const params = [], results = [];
        for (let n = u32(); n--;) params.push(data[at++]);
        for (let n = u32(); n--;) results.push(data[at++]);
        types.push({params, results});
      }
    } else if (id === 2) {
      for (let n = u32(); n--;) {
        let nameLen = u32();
        at += nameLen;
        nameLen = u32();
        at += nameLen;
        const kind = data[at++];
        if (kind === 0) functions.push(u32());
        else if (kind === 1) { at++; limits(); }
        else if (kind === 2) limits();
        else if (kind === 3) at += 2;
        else if (kind === 4) { u32(); u32(); }
        else throw new Error('AIWN unknown main import kind ' + kind);
      }
    } else if (id === 3) {
      for (let n = u32(); n--;) functions.push(u32());
    } else if (id === 9) {
      for (let n = u32(); n--;) {
        const flags = u32();
        /* The memory64 Emscripten table has one active, function-index segment.
           Other segment forms are not needed by this module, but reject them
           explicitly rather than silently assigning wrong host signatures. */
        if (flags !== 0) throw new Error('AIWN unsupported main element form ' + flags);
        const opcode = data[at++];
        let base;
        if (opcode === 0x41) base = Number(BigInt.asUintN(32, i64()));
        else if (opcode === 0x42) base = Number(i64());
        else throw new Error('AIWN invalid main table offset');
        if (data[at++] !== 0x0b) throw new Error('AIWN invalid main table expression');
        const count = u32();
        for (let i = 0; i < count; i++) tableTypes[base + i] = functions[u32()];
      }
    }
    at = end;
  }
  return {types, tableTypes};
}

/* Pthread workers are handed the compiled module through postMessage and
 * Emscripten instantiates it synchronously in the worker.  Our async fetch
 * path would leave wasmExports unassigned when CMD_RUN arrives, so leave any
 * worker on the stock path (it has no need for the host signature reader).
 * Detect a worker by its global scope, NOT Emscripten's 'em-pthread' name: the
 * clock pthread renames itself to 'aiwn-clock' and the UI thread to 'aiwn-main'. */
const aiwnIsNode =
  typeof process === 'object' && typeof process.versions === 'object' &&
  typeof process.versions.node === 'string';
if (aiwnIsNode && typeof globalThis.self === 'undefined')
  globalThis.self = globalThis;
const aiwnIsWorker =
  (typeof WorkerGlobalScope !== 'undefined' && self instanceof WorkerGlobalScope) ||
  (aiwnIsNode && !require('worker_threads').isMainThread);
/* ?threads=0 keeps the old single-core path for crash bisection. */
Module.aiwnThreadsEnabled = !/(?:^|[?&])threads=0(?:[&#]|$)/.test(
    typeof location !== 'undefined' ? location.search : '');
Module.aiwnThreadName = function() { return globalThis.name; };
if (!aiwnIsWorker) {
  const preRun = Module.preRun;
  Module.preRun = typeof preRun === 'function' ? [preRun] : (preRun || []);
  Module.preRun.push(() => {
    FS.mkdir('/persist');
    if (typeof indexedDB !== 'undefined') {
      FS.mount(IDBFS, {autoPersist: true}, '/persist');
      addRunDependency('aiwn-persist');
      FS.syncfs(true, error => {
        if (error) console.error('Aiwnios could not load /persist:', error);
        removeRunDependency('aiwn-persist');
      });
    }
  });
}
if (!aiwnIsWorker) Module.instantiateWasm = function(imports, successCallback) {
  const path = locateFile('aiwnios.wasm');
  const instantiateFromBytes = bytes => {
    Module.aiwnHostSignatureInfo = aiwnWasmReader(new Uint8Array(bytes));
    return WebAssembly.instantiate(bytes, imports);
  };
  const promise = aiwnIsNode
    ? require('fs').promises.readFile(path).then(buf =>
        instantiateFromBytes(buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.byteLength)))
    : fetch(path, {credentials: 'same-origin'}).then(response => {
        if (!response.ok) throw new Error('AIWN wasm fetch failed: ' + response.status);
        if (typeof WebAssembly.instantiateStreaming === 'function') {
          /* Stream-compile the original Response (enabling V8's persistent disk
           * code cache) while scanning a clone in parallel for host signatures. */
          const clone = response.clone();
          const sigDone = clone.arrayBuffer().then(bytes => {
            Module.aiwnHostSignatureInfo = aiwnWasmReader(new Uint8Array(bytes));
          });
          return WebAssembly.instantiateStreaming(response, imports)
            .then(result => sigDone.then(() => result))
            .catch(() => clone.arrayBuffer().then(instantiateFromBytes));
        }
        return response.arrayBuffer().then(instantiateFromBytes);
      });
  promise
    /* Pass the compiled Module too: Emscripten posts it to pthread workers so
     * they can instantiate synchronously.  Dropping it left workers with an
     * undefined wasmModule. */
    .then(result => successCallback(result.instance, result.module))
    .catch(error => {
      console.error(error && error.stack ? error.stack : error);
      throw error;
    });
  return {};
};

Module.aiwnCodeIndices = new Set();
Module.aiwnModuleNames = new Map();
/* JSPI task stacks: each CTask owns an independent wasm stack.  A yielding
 * task parks here (its stack frozen inside AiwnWasmParkAndWake); the task that
 * the scheduler picks is resumed by resolving its parked promise, or started
 * for the first time through its entry point. */
Module.aiwnParked = new Map();
/* Owner task of the wasm segment currently executing on this thread.
 * Set at task start (aiwnStartTask) and at wake-resume (aiwnWake queues
 * the assignment ahead of the segment resume microtask); nested FFI/JIT
 * segments inherit it.  Park records snapshot it alongside the HolyC Fs
 * self value; aiwnWake matches either identity, because the HolyC Fs
 * value passed by TaskContextRestore can point at a different (e.g.
 * just-killed) task after Yield's scan mutated Fs. */
Module.aiwnSegOwner = 0;
Module.aiwnParkSeq = 0;
/* Which TempleOS core owns a parked JSPI stack.  A pthread worker must not
 * resume a task whose stack lives on the main thread (and vice versa): the
 * parked map and the wasm table are per worker. */
Module.aiwnParkedCore = new Map();
Module.aiwnTaskEntry = new Map();
Module.aiwnStarted = new Set();
Module.aiwnPromiseCache = new Map();
Module.aiwnWake = function(task) {
  const key = Number(task);
  /* Parked stacks are LIFO per HolyC-self key: a task can have several
   * segments suspended at yields (its own entry segment plus nested
   * FFI/JIT segments entered on its behalf).  The innermost must resume
   * first; overwriting a single resolver would lose the outer segment
   * forever.  Each record also carries its JS segment-owner identity:
   * wake prefers an exact HolyC-self match, then falls back to the
   * newest record whose owner matches -- either identity being right is
   * enough to resume the segment. */
  let rec = null;
  const stack = Module.aiwnParked.get(key);
  if (stack && stack.length) {
    rec = stack.pop();
    if (!stack.length) {
      Module.aiwnParked.delete(key);
      Module.aiwnParkedCore.delete(key);
    }
  } else {
    let bestSeq = -1, bestKey = 0, bestIdx = -1;
    for (const [k, st] of Module.aiwnParked) {
      for (let i = st.length - 1; i >= 0; i--) {
        if (st[i].owner === key && st[i].seq > bestSeq) {
          bestSeq = st[i].seq;
          rec = st[i];
          bestKey = k;
          bestIdx = i;
        }
      }
    }
    if (rec) {
      const st = Module.aiwnParked.get(bestKey);
      st.splice(bestIdx, 1);
      if (!st.length) {
        Module.aiwnParked.delete(bestKey);
        Module.aiwnParkedCore.delete(bestKey);
      }
    }
  }
  if (!rec) {
    return false;
  }
  /* The resumed task's scheduler frame restores Fs and reads its wake flags. */
  /* Restore this segment's owner ahead of its resume microtask (FIFO
   * ordering keeps multi-wake turns correct: owner-set, resume, owner-set,
   * resume). */
  queueMicrotask(() => { Module.aiwnSegOwner = rec.owner || rec.me; });
  rec.resolve(0n);
  return true;
};
/* Worker wake pump: resume every parked segment owned by core cc, and cancel
 * any idle worker self-yield timer immediately so MPAwake() never stalls 25 ms. */
Module.aiwnIdleWake = null;
Module.aiwnWakeCore = function(cc) {
  let woken = false;
  const idle = Module.aiwnIdleWake;
  if (idle && idle.core === cc) {
    Module.aiwnIdleWake = null;
    clearTimeout(idle.timer);
    woken = true;
    queueMicrotask(() => { Module.aiwnSegOwner = idle.owner; });
    idle.resolve(0n);
  }
  for (const [k, st] of [...Module.aiwnParked]) {
    for (let i = st.length - 1; i >= 0; i--) {
      const rec = st[i];
      if (rec.core !== cc)
        continue;
      st.splice(i, 1);
      woken = true;
      queueMicrotask(() => { Module.aiwnSegOwner = rec.owner || rec.me; });
      rec.resolve(0n);
    }
    if (!st.length) {
      Module.aiwnParked.delete(k);
      Module.aiwnParkedCore.delete(k);
    }
  }
  return woken;
};
/* Wake one newest parked segment on core cc (used when a spawned task exits
 * without explicitly yielding back, preventing a core-wide deadlock). */
Module.aiwnWakeOneOnCore = function(cc) {
  let bestRec = null, bestKey = 0, bestIdx = -1, bestSeq = -1;
  for (const [k, st] of Module.aiwnParked) {
    for (let i = st.length - 1; i >= 0; i--) {
      const rec = st[i];
      if (rec.core === cc && rec.seq > bestSeq) {
        bestSeq = rec.seq; bestRec = rec; bestKey = k; bestIdx = i;
      }
    }
  }
  if (!bestRec) return false;
  const st = Module.aiwnParked.get(bestKey);
  st.splice(bestIdx, 1);
  if (!st.length) {
    Module.aiwnParked.delete(bestKey);
    Module.aiwnParkedCore.delete(bestKey);
  }
  queueMicrotask(() => { Module.aiwnSegOwner = bestRec.owner || bestRec.me; });
  bestRec.resolve(0n);
  return true;
};
/* Per-task frame-top cell for generated bundle frames. */
Module.aiwnFrameCell = function() {
  return BigInt(wasmExports['AiwnWasmFrameCell']());
};

/* The bundle's Suspending task-switch import.  Parking happens on the JS
 * side so the suspended wasm stack has no JS adapter frame inside it. */
Module.aiwnWasmYield = function(self, next) {
  if (!aiwnIsWorker && wasmExports && wasmExports['AiwnWasmTouchYield']) {
    try { wasmExports['AiwnWasmTouchYield'](); } catch (e) {}
  }
  const me = Number(self);
  const nx = Number(next);
  /* The park record carries both identities (HolyC self arg + JS segment
   * owner snapshot); aiwnWake matches either. */
  /* Idle seth tasks on a worker need a scheduler tick, but a 2 ms tick let
   * the extra wasm stack starve the UI renderer on a two-core host. */
  /* Self-yield: the scheduler found no other runnable task.  Native just
   * continues in place; suspending a JSPI stack here would pay a promise and
   * a microtask checkpoint for a no-op.  Only skip when the target is already
   * a known task (a freshly spawned task still needs its entry started). */
  if (nx === me) {
    /* A seth task with no other runnable task yields to itself.  On the main
       thread that is a no-op; in a core worker, hand the worker's event loop
       a short tick so the pthread does not spin at 100% CPU and MPAwake()
       from the UI thread can be serviced.  This task is by definition
       already running (it is the one calling Yield), so it counts as
       started even when its entry was entered from C (core1 seth) rather
       than via aiwnStartTask -- without this, self-yield fell through to
       park+immediate-wake and pegged the worker at 100% CPU. */
    Module.aiwnStarted.add(me);
    /* Throttle idle self-yields on both threads (1 ms main, 25 ms worker):
     * returning synchronously lets a Sleep(1) spin burn a core in
     * microtasks and starve the browser event loop.  On workers, register
     * the timer in aiwnIdleWake so MPAwake() cancels it immediately. */
    const isCoreWorker = aiwnIsWorker && Module.aiwnCore > 0;
    const delay = isCoreWorker ? 25 : 1;
    return new Promise(resolve => {
      const rec = {resolve, owner: me, core: isCoreWorker ? Module.aiwnCore : 0, timer: 0};
      rec.timer = setTimeout(() => {
        if (Module.aiwnIdleWake === rec) Module.aiwnIdleWake = null;
        Module.aiwnSegOwner = me;
        resolve(0n);
      }, delay);
      if (isCoreWorker) Module.aiwnIdleWake = rec;
    });
  }
  /* Cross-core switch: the next task belongs to another pthread's JSPI
   * map and wasm table, so this thread cannot start or wake it.  Mirror
   * the C AiwnWasmYield guard (the bundle's direct import bypasses C):
   * bump the owner's shared wake word and keep running.  The owner's own
   * yield/start path picks the task up. */
  let selfCore = aiwnIsWorker ? (Module.aiwnCore || 0) : 0;
  if (nx && Module.aiwnThreadsEnabled && wasmExports &&
      wasmExports['AiwnWasmTaskCore']) {
    try {
      if (wasmExports['AiwnWasmCurrentCore'])
        selfCore = Number(wasmExports['AiwnWasmCurrentCore']());
    } catch (e) {}
    let nextCore = selfCore;
    try {
      const tc2 = wasmExports['AiwnWasmTaskCore2'];
      nextCore = Number(tc2 ? tc2(BigInt(nx))
                             : wasmExports['AiwnWasmTaskCore'](BigInt(nx)));
    } catch (e) { nextCore = selfCore; }
    if (nextCore < 0 && wasmMemory) {
      /* No owner-table entry (e.g. a seth task entered from C): fall back
       * to the task's own Gs->num (CTask.gs at +2328, CCPU.num at +8). */
      try {
        const dv = new DataView(wasmMemory.buffer);
        const gs = Number(dv.getBigInt64(nx + 2328, true));
        if (gs) nextCore = Number(dv.getBigInt64(gs + 8, true));
      } catch (e) {}
    }
    // guard matches AIWN_WASM_MAX_CORES (128); previously `< 2` starved cores 2..15.
    if (nextCore !== selfCore && nextCore >= 0 && nextCore < 128) {
      try {
        const wa = Number(wasmExports['AiwnWasmCoreWakeAddress']());
        const wv = new BigInt64Array(wasmMemory.buffer, wa + nextCore * 8, 1);
        Atomics.add(wv, 0, 1n);
        Atomics.notify(wv, 0, 1);
      } catch (e) {}
      /* Throttle: the scan picks the foreign task again next Yield;
       * returning synchronously spins at full speed bumping the wake word. */
      const owner0 = Module.aiwnSegOwner || me;
      return new Promise(resolve => setTimeout(() => {
        Module.aiwnSegOwner = owner0;
        resolve(0n);
      }, 1));
    }
  }
  /* Never leave `me` permanently parked if `nx` cannot be woken or started
   * (e.g., nx == 0, nx is already active/exiting, or has no entry).  Defer
   * aiwnStartTask to a microtask so `me` finishes returning `parked` to V8
   * JSPI before `nx` starts executing. */
  const owner0 = Module.aiwnSegOwner || me;
  const parkCore = Module.aiwnThreadsEnabled ? selfCore : 0;
  let rec = null;
  const parked = new Promise(resolve => {
    rec = {resolve, me, owner: Module.aiwnSegOwner || 0,
           core: parkCore, seq: ++Module.aiwnParkSeq};
    const stack = Module.aiwnParked.get(me);
    if (stack) stack.push(rec);
    else Module.aiwnParked.set(me, [rec]);
    Module.aiwnParkedCore.set(me, rec.core);
  });
  let handedOff = false;
  if (nx) {
    if (Module.aiwnWake(nx)) {
      handedOff = true;
    } else if (!Module.aiwnStarted.has(nx) && Module.aiwnTaskEntry.has(nx)) {
      handedOff = true;
      queueMicrotask(() => {
        if (!Module.aiwnStartTask(nx))
          Module.aiwnWake(me);
      });
    }
  }
  if (!handedOff) {
    /* Unpark `me` and hand the browser a 1 ms turn before resuming `me`. */
    const st = Module.aiwnParked.get(me);
    if (st) {
      const idx = st.indexOf(rec);
      if (idx >= 0) st.splice(idx, 1);
      if (!st.length) {
        Module.aiwnParked.delete(me);
        Module.aiwnParkedCore.delete(me);
      }
    }
    return new Promise(resolve => setTimeout(() => {
      Module.aiwnSegOwner = owner0;
      resolve(0n);
    }, 1));
  }
  return parked;
};
Module.aiwnStartTask = function(task) {
  const key = Number(task);
  if (Module.aiwnStarted.has(key))
    return false;
  const entry = Module.aiwnTaskEntry.get(key);
  if (entry === undefined) {
    console.log('NOSTART task=0x' + key.toString(16) + ' entries=' +
                Module.aiwnTaskEntry.size);
    return false;
  }
  /* A spawned task runs as itself, exactly like native Spawn.  The entry is
   * a bundle function with the uniform 16xi64 ABI; supply all slots (V8
   * throws on omitted i64 args). */
  wasmExports['AiwnWasmSetFsTask'](BigInt(key));
  Module.aiwnStarted.add(key);
  const prevOwner = Module.aiwnSegOwner;
  Module.aiwnSegOwner = key;
  const started = Module.aiwnPromiseWrap(entry)(...Array(16).fill(0n));
  const selfCore = aiwnIsWorker ? (Module.aiwnCore || 0) : 0;
  const onExit = () => {
    Module.aiwnStarted.delete(key);
    if (Module.aiwnSegOwner === key)
      Module.aiwnSegOwner = prevOwner;
    /* If this task finished without yielding back, resume another parked
     * task on this core so the core never stalls with runnable tasks parked. */
    if (Module.aiwnParked.size > 0)
      Module.aiwnWakeOneOnCore(Module.aiwnThreadsEnabled ? selfCore : 0);
  };
  if (started && typeof started.then === 'function') {
    started.then(onExit, e => {
      /* Snapshot ABI at linear offsets 8/16 holds the last caught frame's
       * (state, HolyC exception code) -- read it before other segments
       * overwrite it, so a dead task at least names its throw. */
      let snap = '';
      try {
        const dv = new DataView(wasmMemory.buffer);
        const code = dv.getBigInt64(16, true);
        let c = code, str = '';
        for (let i = 0; i < 8; i++) {
          const b = Number(c & 255n);
          if (b >= 32 && b < 127) str += String.fromCharCode(b);
          c >>= 8n;
        }
        snap = ' snapState=0x' + dv.getBigInt64(8, true).toString(16) +
               ' snapCode=0x' + (code & 0xffffffffn).toString(16) +
               (str ? ' "' + str + '"' : '');
      } catch (e2) {}
      console.error('AIWN task stack failed task=0x' + key.toString(16) +
                    ': ' + (e && e.stack ? e.stack : e) + snap);
      /* A HolyC throw that escapes its segment (e.g. thrown across a
       * nested-segment boundary, where catch_ref cannot see it) rejects
       * the entry promise.  Restart the task segment fresh (bounded):
       * the CTask struct and its doc/heaps survive, so this is strictly
       * better than a permanently dead task. */
      Module.aiwnTaskRestarts = Module.aiwnTaskRestarts || new Map();
      const restarts = (Module.aiwnTaskRestarts.get(key) || 0) + 1;
      Module.aiwnTaskRestarts.set(key, restarts);
      Module.aiwnStarted.delete(key);
      Module.aiwnParked.delete(key);
      Module.aiwnParkedCore.delete(key);
      if (Module.aiwnSegOwner === key)
        Module.aiwnSegOwner = prevOwner;
      if (restarts <= 3 && Module.aiwnTaskEntry.has(key)) {
        console.error('AIWN restarting task 0x' + key.toString(16) +
                      ' (attempt ' + restarts + ')');
        queueMicrotask(() => Module.aiwnStartTask(key));
      } else if (Module.aiwnParked.size > 0) {
        Module.aiwnWakeOneOnCore(Module.aiwnThreadsEnabled ? selfCore : 0);
      }
    });
  } else {
    onExit();
  }
  return true;
};
/* JS->wasm entries that may suspend have to be promise-capable; a suspension
 * can only cross a WebAssembly.promising frame. */
/* EXPERIMENT: promising every FFI callee may allocate a stack segment per
   call.  ?nopromising bypasses the wrapper for the load-time initializers. */
Module.aiwnPromisingAll = !(typeof location !== 'undefined' &&
                            /[?&]nopromising/.test(location.search));
Module.aiwnPromiseWrap = function(index) {
  const key = Number(index);
  let wrapped = Module.aiwnPromiseCache.get(key);
  if (!wrapped) {
    const raw = wasmTable.get(BigInt(key));
    if (typeof raw !== 'function') {
      /* Unresolved extern slot: native takes the SIGSEGV->throw path; wasm
         has no signals, so treat it as the DoNothing no-op. */
      wrapped = () => 0n;
    } else if (Module.aiwnPromisingAll) {
      wrapped = WebAssembly.promising(raw);
    } else {
      wrapped = raw;
    }
    Module.aiwnPromiseCache.set(key, wrapped);
  }
  return wrapped;
};
Module.aiwnIsCodePtr = function(ptr) {
  const p = Number(ptr);
  if (Module.aiwnCodeIndices.has(p)) return true;
  const b = Module.aiwnBundleRange;
  return !!b && p >= b[0] && p < b[0] + b[1];
};

/* Shared table/aux/bundle helpers used by main thread, core workers, and JIT.
 * memory64/table64: some engines expose lengths as BigInt, so do arithmetic
 * in Numbers and pass whichever form grow() accepts. */
function aiwnGrowTable(need) {
  const have = Number(wasmTable.length);
  if (have < need) {
    const delta = need - have;
    try { wasmTable.grow(delta); } catch (e) { wasmTable.grow(BigInt(delta)); }
  }
}
function aiwnEnsureSharedAux() {
  /* Aux state lives in its own 32-bit memory so nothing the generated code
     does to the program heap can corrupt it. */
  if (!Module.aiwnScratch)
    Module.aiwnScratch = new WebAssembly.Memory({initial: 1, maximum: 1});
  /* One exception tag for every module: tags are compared by identity, so a
     per-module tag would prevent a longjmp thrown in one module from being
     caught by a setjmp frame in another. */
  if (!Module.aiwnExnTag)
    Module.aiwnExnTag = new WebAssembly.Tag({parameters: ['i64', 'i64']});
}
function aiwnMakeBundleEnv(base) {
  aiwnEnsureSharedAux();
  const resumeState = new WebAssembly.Global({value: 'i64', mutable: true}, 0n);
  const tableIndex = new WebAssembly.Global({value: 'i32', mutable: false}, base);
  const yieldIndex = new WebAssembly.Global(
      {value: 'i64', mutable: false},
      BigInt(wasmExports['AiwnWasmYieldWrapperIndex']()));
  const env = {env: {
    memory: wasmMemory,
    __indirect_function_table: wasmTable,
    __aiwn_table_index: tableIndex,
    __stack_pointer: wasmExports['__stack_pointer'],
    __aiwn_scratch: Module.aiwnScratch,
    __aiwn_ffi: wasmExports['AiwnWasmFfiTrampoline'],
    __aiwn_ffi_suspend: new WebAssembly.Suspending(Module.aiwnFfiCallSuspend),
    __aiwn_yield: new WebAssembly.Suspending(Module.aiwnWasmYield),
    __aiwn_frame_cell: wasmExports['AiwnWasmFrameCell'],
    __aiwn_task_switch: wasmExports['AiwnWasmTaskSwitch'],
    __aiwn_exn_tag: Module.aiwnExnTag,
    __aiwn_resume_state: resumeState,
    __aiwn_jit_call: new WebAssembly.Suspending(Module.aiwnJitCall),
    __aiwn_yield_index: yieldIndex
  }};
  return {env, resumeState};
}
function aiwnFinishBundle(instance, base, nfuncs) {
  Module.aiwnBundle = instance;
  Module.aiwnBundleEnd = base + nfuncs;
  Module.aiwnBundleRange = [base, nfuncs];
  if (instance.exports.__aiwn_bundle_end) {
    try { instance.exports.__aiwn_bundle_end.value = BigInt(Module.aiwnBundleEnd); }
    catch (e) {}
  }
}

/* Instantiate the AOT image's single bundle module.  Its active element
   segment installs all functions at `base`; its passive data segment is
   initialized once by the main thread via `__aiwn_init_data` (memory.init +
   data.drop) so pthread workers can instantiate the same compiled
   WebAssembly.Module without overwriting resolved symbol slots. */
/* Async: Chrome forbids synchronous compilation/instantiation of modules over
   8 MB on the main thread.  This is called from C through EM_ASYNC_JS and the
   whole call chain is inside the JSPI-exported EMMainLoop, so the await
   suspends the wasm stack correctly. */
Module.aiwnLinkBundleAsync = async function(pendingPtr, pendingSize, dataBase,
                                            dataLen, base, nfuncs) {
  pendingPtr = Number(pendingPtr);
  pendingSize = Number(pendingSize);
  dataBase = Number(dataBase);
  dataLen = Number(dataLen);
  base = Number(base);
  nfuncs = Number(nfuncs);
  if (!pendingSize) throw new Error('AIWN empty AOT bundle');
  const bytes = Module.HEAPU8.slice(pendingPtr, pendingPtr + pendingSize);
  const need = base + nfuncs;
  aiwnGrowTable(need);
  if (Number(wasmTable.length) !== need)
    throw new Error('AIWN bundle base ' + base + ' collides with table ' +
                    wasmTable.length);
  const dataEnd = dataBase + dataLen;
  if (wasmMemory.buffer.byteLength < dataEnd) {
    const pages = Math.ceil((dataEnd - wasmMemory.buffer.byteLength) / 65536);
    try { wasmMemory.grow(pages); } catch (e) { wasmMemory.grow(BigInt(pages)); }
  }
  const {env, resumeState} = aiwnMakeBundleEnv(base);
  Module.aiwnResumeState = resumeState;
  Module.aiwnBundleRange = [base, nfuncs];
  if (typeof Module.onAiwnStage === 'function')
    Module.onAiwnStage('Compiling ' + nfuncs + ' kernel functions (HCRT2.BIN)…', 86);
  const result = await WebAssembly.instantiate(bytes, env);
  if (typeof result.instance.exports.__aiwn_init_data !== 'function')
    throw new Error('AIWN incompatible HCRT2.BIN: missing __aiwn_init_data (rebuild image and runtime together)');
  result.instance.exports.__aiwn_init_data();
  if (typeof Module.aiwnShareBundleModule === 'function')
    Module.aiwnShareBundleModule(result.module);
  if (typeof Module.onAiwnStage === 'function')
    Module.onAiwnStage('Starting TempleOS desktop…', 96);
  aiwnFinishBundle(result.instance, base, nfuncs);
  resumeState.value = wasmExports['AiwnWasmBootContext']();
  return 1;
};

/* Core pthread worker setup: instantiate the shared compiled AOT bundle
   (without calling __aiwn_init_data, preserving main-thread symbol fixups)
   and rebuild this worker's small JS registries from shared memory. */
Module.aiwnSetupCoreWorker = function(cc, fs) {
  Module.aiwnCore = cc;
  globalThis.name = 'aiwn-core' + cc; /* em-pthread is only a startup name */
  const dv = new DataView(wasmMemory.buffer);
  const daddr = Number(wasmExports['AiwnWasmBundleDescAddress']());
  const ptr = Number(dv.getBigInt64(daddr, true));
  const len = Number(dv.getBigInt64(daddr + 8, true));
  const base = Number(dv.getBigInt64(daddr + 16, true));
  const nfuncs = Number(dv.getBigInt64(daddr + 24, true));
  if (!ptr || !len || !base || !nfuncs) {
    console.error('AIWN core' + cc + ': AOT bundle not loaded');
    return;
  }
  aiwnGrowTable(base + nfuncs);
  const {env, resumeState} = aiwnMakeBundleEnv(base);
  Module.aiwnWorkerEnv = env;
  const mod = Module.aiwnBundleModule ||
      new WebAssembly.Module(Module.HEAPU8.slice(ptr, ptr + len));
  const instance = new WebAssembly.Instance(mod, env);
  aiwnFinishBundle(instance, base, nfuncs);
  Module.aiwnCodeIndices = new Set([base]);
  Module.aiwnParkedCore = new Map();
  /* The seth task has no JS entry; park falls back to the HolyC self value. */
  Module.aiwnSegOwner = 0;
  Module.aiwnCImports = new Map();
  Module.aiwnCImportNames = new Map();
  const buf = Number(wasmExports['AiwnWasmCImportBufAddress']());
  const cnt = Number(wasmExports['AiwnWasmCImportDump'](BigInt(buf), BigInt(4096)));
  for (let i = 0; i < cnt; i++) {
    const off = buf + i * 32;
    Module.aiwnCImports.set(Number(dv.getBigInt64(off, true)), {
      arity: Number(dv.getBigInt64(off + 8, true)),
      naked: !!Number(dv.getBigInt64(off + 16, true))
    });
  }
  wasmExports['AiwnWasmSetFsTask'](BigInt(fs));
  resumeState.value = wasmExports['AiwnWasmBootContext']();
  /* Cross-worker wakeups travel through this shared word: MPAwake() bumps
   * and notifies it.  Prefer Atomics.waitAsync (zero idle polling, instant
   * wakeup) with a 2 ms setInterval fallback on older engines. */
  const wakeAddr = Number(wasmExports['AiwnWasmCoreWakeAddress']());
  if (typeof Atomics !== 'undefined' && typeof Atomics.waitAsync === 'function') {
    let last = Atomics.load(new BigInt64Array(wasmMemory.buffer, wakeAddr + cc * 8, 1), 0);
    const armWake = () => {
      const view = new BigInt64Array(wasmMemory.buffer, wakeAddr + cc * 8, 1);
      const res = Atomics.waitAsync(view, 0, last);
      const onWake = () => {
        try {
          const cur = Atomics.load(new BigInt64Array(wasmMemory.buffer, wakeAddr + cc * 8, 1), 0);
          if (cur !== last) {
            last = cur;
            if (Module.aiwnWakeCore) Module.aiwnWakeCore(cc);
          }
        } catch (e) {
          console.error('AIWN core' + cc + ' wake error:', e);
        } finally {
          armWake();
        }
      };
      if (res.async) res.value.then(onWake);
      else queueMicrotask(onWake);
    };
    armWake();
  } else {
    Module.aiwnCoreWakeLast = Number(dv.getBigInt64(wakeAddr + cc * 8, true));
    setInterval(() => {
      const v = Number(dv.getBigInt64(wakeAddr + cc * 8, true));
      if (v === Module.aiwnCoreWakeLast) return;
      Module.aiwnCoreWakeLast = v;
      if (Module.aiwnWakeCore) Module.aiwnWakeCore(cc);
    }, 2);
  }
};

const aiwnF64Bits = new DataView(new ArrayBuffer(8));
function aiwnHostArg(type, value) {
  if (value === undefined) return 0n; /* undersupplied slot: default 0 */
  if (type === undefined || type === 0x7e) return value; /* i64: pass through */
  value = BigInt(value);
  if (type === 0x7f) return Number(BigInt.asUintN(32, value)); /* i32 */
  if (type === 0x7d) { /* f32 */
    aiwnF64Bits.setUint32(0, Number(BigInt.asUintN(32, value)), true);
    return aiwnF64Bits.getFloat32(0, true);
  }
  if (type === 0x7c) { /* f64 */
    aiwnF64Bits.setBigUint64(0, BigInt.asUintN(64, value), true);
    return aiwnF64Bits.getFloat64(0, true);
  }
  return value; /* i64 and unused uniform-ABI slots */
}
function aiwnHostResult(type, result) {
  if (type === undefined) return typeof result === 'bigint' ? result : BigInt(result);
  if (type === 0x7e) return result; /* i64: wasm64 returns BigInt already */
  if (type === 0x7c) {
    aiwnF64Bits.setFloat64(0, result, true);
    return aiwnF64Bits.getBigUint64(0, true);
  }
  if (type === 0x7d) {
    aiwnF64Bits.setFloat32(0, result, true);
    return BigInt(aiwnF64Bits.getUint32(0, true));
  }
  return BigInt(result);
}

const H = aiwnHostArg;
function finishResult(type) {
  if (!type)
    return (v) => (v === undefined ? 0n
                   : typeof v === 'bigint' ? v : BigInt(v));
  return (v) => aiwnHostResult(type.results[0], v === undefined ? 0n : v);
}

/* Per-worker JSPI-safe STK_ argument slot pool (128B = 16 x i64 per slot).
 * Emscripten's shared __stack_pointer cannot safely survive JSPI task switches
 * (and `| 0` truncates wasm64 pointers >= 2 GiB), so suspending STK_ calls
 * hold an independent pooled linear-memory slot until their promise settles. */
function aiwnStkAlloc() {
  let pool = Module.aiwnStkPool;
  if (!pool) {
    pool = Module.aiwnStkPool = [];
    const allocFn = wasmExports && wasmExports['AiwnWasmStkAlloc'];
    const slab = allocFn ? Number(allocFn(8192n)) : 0;
    if (slab) {
      Module.aiwnStkSlabLo = slab;
      Module.aiwnStkSlabHi = slab + 8192;
      for (let i = 63; i >= 0; i--) pool.push(slab + i * 128);
    }
  }
  if (pool.length) return pool.pop();
  const allocFn = wasmExports && wasmExports['AiwnWasmStkAlloc'];
  return allocFn ? Number(allocFn(128n)) : 0;
}
function aiwnStkFree(p) {
  if (!p) return;
  if (p >= Module.aiwnStkSlabLo && p < Module.aiwnStkSlabHi)
    Module.aiwnStkPool.push(p);
  else if (wasmExports && wasmExports['AiwnWasmStkFree'])
    wasmExports['AiwnWasmStkFree'](BigInt(p));
}

/* The Suspending import for suspend-capable host calls.  Kept as a plain
 * (non-async) function so V8 JSPI takes its zero-suspension synchronous fast
 * path whenever the callee does not actually return a Promise (notably
 * AiwnWasmBreakCheck when < 32 ms have elapsed since the last event poll). */
Module.aiwnFfiCallSuspend = function(callee, argc, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15) {
  const segOwner0 = Module.aiwnSegOwner || 0;
  const isBreakCheck = Module.aiwnCImportNames?.get(Number(callee)) === 'AiwnWasmBreakCheck';
  const invoke = (forceSusp) => {
    Module.aiwnSegOwner = segOwner0;
    Module.aiwnForceSuspend = forceSusp;
    try {
      const r = Module.aiwnFfiCall(callee, argc, a0, a1, a2, a3, a4, a5, a6, a7, a8,
                                   a9, a10, a11, a12, a13, a14, a15);
      if (r && typeof r.then === 'function')
        return r.then(v => { Module.aiwnSegOwner = segOwner0; return v; },
                      e => { Module.aiwnSegOwner = segOwner0; throw e; });
      return r;
    } finally {
      Module.aiwnForceSuspend = 0;
    }
  };
  /* A tight HolyC loop leaves SDL's keyboard pump parked.  Only suspend for a
   * browser event-loop turn once every 32 ms; all other AiwnWasmBreakCheck
   * polls run synchronously with zero JSPI stack switch overhead. */
  if (isBreakCheck) {
    if (!aiwnIsWorker) {
      const now = performance.now();
      if (now - (Module.aiwnLastEventPoll ?? -Infinity) >= 32) {
        Module.aiwnLastEventPoll = now;
        const task = wasmExports['AiwnWasmCurrentTask']();
        return Module.aiwnEventPoll().then(() => {
          wasmExports['AiwnWasmSetFsTask'](task);
          return invoke(0);
        });
      }
    }
    return invoke(0);
  }
  return invoke(1);
};
/* The bundle's __aiwn_ffi import is a Suspending wrapper.  Every nested
 * JS->wasm call in a HolyC task chain must be able to suspend: a C import may
 * call back into the bundle, which may Yield or enter Emscripten's async SDL
 * canvas update.  A JS frame that is not promising blocks suspension
 * ("SuspendError: trying to suspend JS frames"), so each such hop goes through
 * a promising wrapper.  Plain (non-suspending) imports stay synchronous. */
Module.aiwnFfiCallSusp = function(callee, argc, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15) {
  Module.aiwnFfiWantPromise = 1;
  try { return Module.aiwnFfiCall(callee, argc, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15); }
  finally { Module.aiwnFfiWantPromise = 0; }
};
Module.aiwnFfiCall = function(callee, argc, a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15) {
  argc = Number(argc);
  const info = Module.aiwnHostSignatureInfo;
  const typeIndex = info && info.tableTypes[Number(callee)];
  const type = typeIndex === undefined ? undefined : info.types[typeIndex];
  const ps = type ? type.params : undefined;
  /* Generated callees use the uniform 16xi64 ABI and need all 16 slots.
     A typed C import takes its declared parameters only. */
  const raw = wasmTable.get(BigInt(callee));
  if (typeof raw !== 'function')
    return 0n; /* unresolved extern: native DoNothing no-op */
  /* Only the task-switch wrapper may suspend.  `WebAssembly.promising`
     always returns a promise, and a promise handed back to a Suspending
     import switches the entire wasm stack: doing that for every host call
     allocates one stack segment per call (millions during load) and runs V8
     out of stack memory.  Every other host call must return synchronously.
     The emitter routes AiwnWasmYield through the Suspending import below. */
  const suspending = Module.aiwnForceSuspend === 1;
  const fn = (suspending || Module.aiwnFfiWantPromise) ? Module.aiwnPromiseWrap(callee) : raw;
  const cimp = Module.aiwnCImports && Module.aiwnCImports.get(Number(callee));
  /* The STK_* array ABI is used by the shipped image.  The bootstrap's JIT
     modules predate it and use the legacy scalar path; gating avoids changing
     their (working) behaviour mid-bootstrap. */
  if (cimp && !cimp.naked && Module.aiwnBundleRange) {
    /* STK_* wrapper: one argument, a pointer to int64_t stk[arity].  Use a
       pooled linear-memory slot (never Emscripten's shared C stack) so the
       buffer stays valid if the callee suspends across a JSPI task switch. */
    const arity = cimp.arity;
    const p = aiwnStkAlloc();
    const dv = new DataView(wasmMemory.buffer);
    const av = [a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15];
    for (let i = 0; i < arity; i++)
      dv.setBigInt64(p + i * 8, av[i] === undefined ? 0n : BigInt(av[i]), true);
    let rr;
    try { rr = fn(BigInt(p)); }
    catch (e) { aiwnStkFree(p); throw e; }
    if (rr && typeof rr.then === 'function') {
      const fin = finishResult(type);
      return rr.then(v => { aiwnStkFree(p); return fin(v); },
                     e => { aiwnStkFree(p); throw e; });
    }
    aiwnStkFree(p);
    return finishResult(type)(rr);
  }
  /* Always supply every declared wasm parameter: a missing i64 argument is
     undefined at the JS/wasm boundary and lands as garbage in the callee. */
  const want = (raw && typeof raw.length === 'number' && raw.length) || 0;
  const n = type ? (want || (ps ? ps.length : argc) || argc) : 16;
  let r;
  switch (n) {
  case 0: r = fn(); break;
  case 1: r = fn(H(ps&&ps[0],a0)); break;
  case 2: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1)); break;
  case 3: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2)); break;
  case 4: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3)); break;
  case 5: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4)); break;
  case 6: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5)); break;
  case 7: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6)); break;
  case 8: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6), H(ps&&ps[7],a7)); break;
  case 9: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6), H(ps&&ps[7],a7), H(ps&&ps[8],a8)); break;
  case 10: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6), H(ps&&ps[7],a7), H(ps&&ps[8],a8), H(ps&&ps[9],a9)); break;
  case 11: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6), H(ps&&ps[7],a7), H(ps&&ps[8],a8), H(ps&&ps[9],a9), H(ps&&ps[10],a10)); break;
  case 12: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6), H(ps&&ps[7],a7), H(ps&&ps[8],a8), H(ps&&ps[9],a9), H(ps&&ps[10],a10), H(ps&&ps[11],a11)); break;
  case 13: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6), H(ps&&ps[7],a7), H(ps&&ps[8],a8), H(ps&&ps[9],a9), H(ps&&ps[10],a10), H(ps&&ps[11],a11), H(ps&&ps[12],a12)); break;
  case 14: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6), H(ps&&ps[7],a7), H(ps&&ps[8],a8), H(ps&&ps[9],a9), H(ps&&ps[10],a10), H(ps&&ps[11],a11), H(ps&&ps[12],a12), H(ps&&ps[13],a13)); break;
  case 15: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6), H(ps&&ps[7],a7), H(ps&&ps[8],a8), H(ps&&ps[9],a9), H(ps&&ps[10],a10), H(ps&&ps[11],a11), H(ps&&ps[12],a12), H(ps&&ps[13],a13), H(ps&&ps[14],a14)); break;
  case 16: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6), H(ps&&ps[7],a7), H(ps&&ps[8],a8), H(ps&&ps[9],a9), H(ps&&ps[10],a10), H(ps&&ps[11],a11), H(ps&&ps[12],a12), H(ps&&ps[13],a13), H(ps&&ps[14],a14), H(ps&&ps[15],a15)); break;
  default: r = fn(H(ps&&ps[0],a0), H(ps&&ps[1],a1), H(ps&&ps[2],a2), H(ps&&ps[3],a3), H(ps&&ps[4],a4), H(ps&&ps[5],a5), H(ps&&ps[6],a6), H(ps&&ps[7],a7), H(ps&&ps[8],a8), H(ps&&ps[9],a9), H(ps&&ps[10],a10), H(ps&&ps[11],a11), H(ps&&ps[12],a12), H(ps&&ps[13],a13), H(ps&&ps[14],a14), H(ps&&ps[15],a15)); break;
  }
  if (r && typeof r.then === 'function') {
    return r.then(finishResult(type));
  }
  return finishResult(type)(r);
};
/* JSPI hands the browser an event-loop turn during a compute-only loop. */
Module.aiwnEventPoll = function() {
  return new Promise(resolve => setTimeout(resolve, 0));
};
/* The keyboard pump cannot set these flags while a user task spins. Give the
   browser keydown directly to the shared scheduler flags instead. */
if (typeof window !== 'undefined' && typeof window.addEventListener === 'function') {
  Module.aiwnCtrlAltAddr = 0;
  window.addEventListener('keydown', function(e) {
    if (!e.ctrlKey || !e.altKey || e.repeat)
      return;
    const k = (e.key || '').toLowerCase();
    const bit = k === 'c' ? 2n : (k === 'x' ? 4n : 0n); /* (1<<CTRL_ALT_C)|(1<<CTRL_ALT_X) */
    if (!bit || !wasmExports || !wasmExports['AiwnWasmCtrlAltAddr'])
      return;
    if (!Module.aiwnCtrlAltAddr) {
      try { Module.aiwnCtrlAltAddr = Number(wasmExports['AiwnWasmCtrlAltAddr']()); } catch (err) { return; }
    }
    const addr = Module.aiwnCtrlAltAddr;
    if (!addr || (addr & 7))
      return;
    const view = new BigInt64Array(wasmMemory.buffer, addr, 1);
    Atomics.or(view, 0, bit);
    if (wasmExports['AiwnWasmPollFlagAddr']) {
      if (!Module.aiwnPollFlagAddr) {
        try { Module.aiwnPollFlagAddr = Number(wasmExports['AiwnWasmPollFlagAddr']()); } catch (err) {}
      }
      if (Module.aiwnPollFlagAddr)
        Atomics.store(new Uint8Array(wasmMemory.buffer, Module.aiwnPollFlagAddr, 1), 0, 1);
    }
    e.preventDefault();
    e.stopImmediatePropagation(); /* SDL must not enqueue the same shortcut. */
  }, true);
}

Module.aiwnCallStack = function(maxFrames) {
  /* V8 has a small default stack limit. Preserve adjacent recursive frames,
     and use the symbol the engine read from each module's name section. */
  const limit = Error.stackTraceLimit;
  let stack;
  if (typeof limit === 'number') Error.stackTraceLimit = Math.max(limit, maxFrames + 8);
  try { stack = String(new Error().stack || ''); }
  finally { if (typeof limit === 'number') Error.stackTraceLimit = limit; }

  const out = [];
  for (const line of stack.split('\n')) {
    if (out.length === maxFrames) break;
    const frame = /(?:wasm:\/\/[^\s()]+:)?wasm-function\[(\d+)\]:(0x[\da-f]+)/i.exec(line);
    if (!frame) continue;
    const name = line.slice(0, frame.index).replace(/^\s*at\s+/, '')
        .replace(/[\s(@]+$/, '').replace(/^AIWNIOS-(?:HCRT|JIT)\./, '');
    const offset = frame[2].slice(2).padStart(8, '0');
    out.push(offset + ':' + (name || 'wasm-function[' + frame[1] + ']'));
  }
  return out.length ? out.join('\n') + '\n' : '';
};

/* JIT module registry in shared wasm memory (aiwn_jit_reg in
   c/wasm_state.c): the main thread publishes every aux JIT module as
   [base][len][nfuncs][bytes] records; a pthread worker whose table lacks
   the module link-on-demands it from here (see aiwnJitCall).  Records are
   append-only and immutable once the head word is stored.  The registry
   lives in linear memory (not a JS SharedArrayBuffer) because each JS
   context would otherwise get a private, empty one and worker links
   would silently no-op. */
Module.aiwnJitRegBase = function() {
  const f = wasmExports && wasmExports['AiwnWasmJitRegAddress'];
  return f ? Number(f()) : 0;
};
Module.aiwnJitRegPublish = function(base, bytes, n) {
  const regBase = Module.aiwnJitRegBase();
  if (!regBase || !wasmMemory) return;
  const sizeF = wasmExports['AiwnWasmJitRegSize'];
  const limit = sizeF ? Number(sizeF()) : 64 * 1024 * 1024;
  const view = new BigInt64Array(wasmMemory.buffer, regBase, 1);
  let rel = Number(Atomics.load(view, 0));
  if (!rel) rel = 64;
  const off = regBase + rel;
  const adv = Math.ceil((24 + bytes.length) / 8) * 8;
  if (rel + adv > limit) return;
  const dv = new DataView(wasmMemory.buffer);
  dv.setBigInt64(off, BigInt(base), true);
  dv.setBigInt64(off + 8, BigInt(bytes.length), true);
  dv.setBigInt64(off + 16, BigInt(n), true);
  new Uint8Array(wasmMemory.buffer, off + 24, bytes.length).set(bytes);
  Atomics.store(view, 0, BigInt(rel + adv));
};
Module.aiwnJitRegFind = function(idx) {
  const regBase = Module.aiwnJitRegBase();
  if (!regBase || !wasmMemory) return null;
  Module.aiwnJitRegCache = Module.aiwnJitRegCache || new Map();
  if (Module.aiwnJitRegCache.has(idx)) return Module.aiwnJitRegCache.get(idx);
  const view = new BigInt64Array(wasmMemory.buffer, regBase, 1);
  let rel = Number(Atomics.load(view, 0));
  if (!rel) return null;
  const end = regBase + rel;
  let off = regBase + 64;
  const dv = new DataView(wasmMemory.buffer);
  while (off + 24 <= end) {
    const base = Number(dv.getBigInt64(off, true));
    const len = Number(dv.getBigInt64(off + 8, true));
    const n = Number(dv.getBigInt64(off + 16, true));
    if (idx >= base && idx < base + n) {
      const rec = {bytes: new Uint8Array(wasmMemory.buffer, off + 24, len), base, n};
      Module.aiwnJitRegCache.set(idx, rec);
      return rec;
    }
    off += Math.ceil((24 + len) / 8) * 8;
  }
  return null;
};
/* __aiwn_jit_call (callee, argc, i64 x16) -> i64: variable indirect calls
   to JIT-range indices.  Cache WebAssembly.promising(fn) in a WeakMap and
   avoid an outer async wrapper so we eliminate per-call wrapper churn and
   extra promise ticks while keeping full JSPI suspendability. */
Module.aiwnJitPromCache = new WeakMap();
Module.aiwnJitCall = function(callee, argc, a0, a1, a2, a3, a4, a5, a6, a7,
                              a8, a9, a10, a11, a12, a13, a14, a15) {
  const idx = Number(callee);
  let fn = null;
  try { fn = wasmTable.get(BigInt(idx)); } catch (e) { fn = null; }
  if (!fn && Module.aiwnLinkJitAt) fn = Module.aiwnLinkJitAt(idx);
  if (!fn) {
    Module.aiwnJitMiss = Module.aiwnJitMiss || new Set();
    if (!Module.aiwnJitMiss.has(idx)) {
      Module.aiwnJitMiss.add(idx);
      console.error('AIWN __aiwn_jit_call: no module for table index ' + idx);
    }
    return 0n; /* unresolved extern: native DoNothing no-op (see aiwnFfiCall) */
  }
  let pfn = Module.aiwnJitPromCache.get(fn);
  if (!pfn) {
    pfn = WebAssembly.promising(fn);
    Module.aiwnJitPromCache.set(fn, pfn);
  }
  const jitOwner0 = Module.aiwnSegOwner || 0;
  let rv;
  try {
    rv = pfn(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15);
  } catch (e) {
    Module.aiwnSegOwner = jitOwner0;
    throw e;
  }
  if (rv && typeof rv.then === 'function') {
    return rv.then(v => { Module.aiwnSegOwner = jitOwner0; return v; },
                   e => { Module.aiwnSegOwner = jitOwner0; throw e; });
  }
  Module.aiwnSegOwner = jitOwner0;
  return rv;
};
/* Worker-only: instantiate the registry record covering idx into this
   thread's table at its recorded base (aux patch fn grows to the index). */
Module.aiwnLinkJitAt = function(idx) {
  const rec = Module.aiwnJitRegFind(idx);
  if (!rec || !Module.aiwnWorkerEnv) return null;
  aiwnGrowTable(rec.base + rec.n);
  const env = {env: Object.assign({}, Module.aiwnWorkerEnv.env, {
    __aiwn_table_index: new WebAssembly.Global(
      {value: 'i32', mutable: false}, rec.base)})};
  // copy out of SharedArrayBuffer via .slice() — Chromium/Brave 158+
  // throws TypeError if a SAB-backed TypedArray is passed to WebAssembly.Module.
  const inst = new WebAssembly.Instance(new WebAssembly.Module(rec.bytes.slice()), env);
  if (inst.exports.__aiwn_bundle_end) {
    try { inst.exports.__aiwn_bundle_end.value = BigInt(Module.aiwnBundleEnd || 0); }
    catch (e) {}
  }
  try { return wasmTable.get(BigInt(idx)); } catch (e) { return null; }
};

Module.aiwnLateLink = function(pendingPtr, pendingSize, wantIndex) {
  pendingPtr = Number(pendingPtr);
  pendingSize = Number(pendingSize);
  wantIndex = Number(wantIndex);
  if (!pendingSize)
    throw new Error('AIWN MIR produced no pending WebAssembly module');
  const bytes = Module.HEAPU8.slice(pendingPtr, pendingPtr + pendingSize);
  const table = wasmTable;
  const memory = wasmMemory;
  aiwnEnsureSharedAux();
  /* A module serialised in a shipped image must keep the table index it had
     in the build process.  Earlier build-time slots can belong to JIT bodies
     that do not exist here; growing the table keeps every later index stable.
     The padded slots are null, so an accidental call traps instead of running
     the wrong function. */
  if (wantIndex >= 0 && Number(table.length) < wantIndex)
    aiwnGrowTable(wantIndex);
  else if (wantIndex >= 0 && Number(table.length) > wantIndex)
    throw new Error('AIWN late-link index ' + wantIndex +
                    ' already passed (table length ' + table.length + ')');
  const expected = Number(table.length);
  const tableIndex = new WebAssembly.Global({value: 'i32', mutable: false}, expected);
  const resumeState = new WebAssembly.Global({value: 'i64', mutable: true}, 0n);
  /* JSPI wrappers are tied to this worker, not to an aux module.
     The table index and resume global still belong to each instance. */
  const bindings = Module.aiwnAuxBindings ||= {
    memory, __indirect_function_table: table,
    __stack_pointer: wasmExports['__stack_pointer'],
    __aiwn_scratch: Module.aiwnScratch,
    __aiwn_ffi: wasmExports['AiwnWasmFfiTrampoline'],
    __aiwn_ffi_suspend: new WebAssembly.Suspending(Module.aiwnFfiCallSuspend),
    __aiwn_yield: new WebAssembly.Suspending(Module.aiwnWasmYield),
    __aiwn_frame_cell: wasmExports['AiwnWasmFrameCell'],
    __aiwn_exn_tag: Module.aiwnExnTag,
    __aiwn_jit_call: new WebAssembly.Suspending(Module.aiwnJitCall)
  };
  /* Module validates as it compiles; don't parse each function twice. */
  const instance = new WebAssembly.Instance(new WebAssembly.Module(bytes), {
    env: {...bindings, __aiwn_table_index: tableIndex, __aiwn_resume_state: resumeState}
  });
  const actual = new Uint32Array(Module.aiwnScratch.buffer, 0, 1)[0];
  if (actual !== expected)
    throw new Error('AIWN late-link index mismatch: expected ' + expected + ', got ' + actual);
  if (instance.exports.__aiwn_bundle_end) {
    try { instance.exports.__aiwn_bundle_end.value = BigInt(Module.aiwnBundleEnd || 0); }
    catch (e) {}
  }
  Module.aiwnJitRegPublish(actual, bytes, 1);
  Module.aiwnCodeIndices.add(actual);
  Module.aiwnModuleNames.set(actual, Object.keys(instance.exports)[0]);
  /* Module bytes are retained only in the shared JIT registry (for Uf()
   * and worker link-on-demand); no per-module copy here. */
  return actual;
};

/* Chromium's JS Self-Profiling API. ProfRep suspends the HolyC task through
 * JSPI while Profiler.stop() collects its trace. */
Module.aiwnProfiler = null;
Module.aiwnProfCopy = function(dst, cap, str) {
  dst = Number(dst);
  cap = Number(cap);
  if (cap <= 0 || !str)
    return 0;
  const bytes = new TextEncoder().encode(String(str));
  const n = Math.min(bytes.length, cap - 1);
  Module.HEAPU8.set(bytes.subarray(0, n), dst);
  Module.HEAPU8[dst + n] = 0;
  return n;
};
Module.aiwnProfUnsupported = function() {
  const ua = (typeof navigator !== 'undefined' && navigator.userAgent) || '';
  if (/Firefox/i.test(ua))
    return 'JS self-profiling not available in Firefox';
  return 'JS self-profiling not available in this browser';
};
Module.aiwnProfStart = function() {
  if (Module.aiwnProfiler)
    return {ok: false, text: 'Profiler already active'};
  if (typeof Profiler !== 'function')
    return {ok: false, text: Module.aiwnProfUnsupported()};
  try {
    Module.aiwnProfiler = new Profiler({sampleInterval: 10, maxBufferSize: 100000});
  } catch (e) {
    return {ok: false,
            text: 'JS self-profiling init failed: ' +
                  (e && e.message ? e.message : String(e))};
  }
  return {ok: true, text: ''};
};
Module.aiwnProfStop = async function(minHits) {
  const p = Module.aiwnProfiler;
  if (!p)
    return {ok: false, text: 'Profiler Not Active'};
  Module.aiwnProfiler = null;
  let trace;
  try {
    trace = await p.stop();
  } catch (e) {
    return {ok: false,
            text: 'JS self-profiling stop failed: ' +
                  (e && e.message ? e.message : String(e))};
  }
  /* Resolve unnamed bundle frames through the same registry as CallerRep. */
  const frames = (trace && trace.frames) || [];
  const stacks = (trace && trace.stacks) || [];
  const frameName = function(frameId) {
    const f = frames[frameId];
    if (!f) return '(anonymous)';
    const m = /wasm-function\[(\d+)\]/.exec(f.name || '');
    if (m) {
      const idx = Number(m[1]);
      return (Module.aiwnBundleNames && Module.aiwnBundleNames.get(idx)) ||
             (Module.aiwnModuleNames && Module.aiwnModuleNames.get(idx)) ||
             f.name;
    }
    return f.name || '(anonymous)';
  };
  minHits = Number(minHits) > 0 ? Math.floor(Number(minHits)) : 1;
  const samples = (trace && trace.samples) || [];
  const counts = new Map();
  for (const sample of samples) {
    let sid = sample.stackId;
    let depth = 0;
    while (sid !== undefined && depth < 8) {
      const st = stacks[sid];
      if (!st) break;
      const name = frameName(st.frameId).replace(/[\r\n\t$]+/g, ' ').slice(0, 72);
      counts.set(name, (counts.get(name) || 0) + 1);
      sid = st.parentId;
      depth++;
    }
  }
  const rows = Array.from(counts).filter(e => e[1] >= minHits)
                   .sort((a, b) => b[1] - a[1]);
  let out = 'JS self-profile: ' + samples.length + ' samples';
  if (!samples.length) out += '\nNo samples collected';
  let used = out.length + 1;
  for (let i = 0; i < rows.length && i < 40 && used < 3900; i++) {
    const line = '\n' + String(rows[i][1]).padStart(7) + '  ' + rows[i][0];
    if (used + line.length > 3950) break;
    out += line;
    used += line.length;
  }
  return {ok: true, text: out};
};

/* --- Browser clipboard bridge (DOM paste + Async Clipboard API) --- */
Module.aiwnClipboardText = null;
if (!aiwnIsWorker && typeof window !== 'undefined' && window &&
    typeof window.addEventListener === 'function') {
  const pageOwnsInput = target => target &&
      (target.isContentEditable || target.matches?.('input, textarea, select'));
  window.addEventListener('keydown', function(e) {
    if (pageOwnsInput(e.target) || e.altKey) return;
    if (((e.ctrlKey || e.metaKey) && !e.shiftKey && e.code === 'KeyV') ||
        (e.shiftKey && !e.ctrlKey && !e.metaKey && e.code === 'Insert')) {
      // SDL consumes this key and prevents the browser's paste action. Leave
      // the default intact, and send the guest its key only after actual text
      // arrives. Reading the clipboard asynchronously here races guest paste.
      e.stopImmediatePropagation();
    }
  }, true);
  window.addEventListener('paste', function(e) {
    if (pageOwnsInput(e.target) || !e.isTrusted ||
        !e.clipboardData?.types.includes('text/plain') ||
        typeof Module._AiwnWasmQueuePaste !== 'function')
      return;
    e.preventDefault();
    e.stopImmediatePropagation();
    Module.aiwnClipboardText = e.clipboardData.getData('text/plain');
    Module._AiwnWasmQueuePaste();
  }, true);
}

/* --- In-memory disk image export / import (APAK binary archive) --- */
Module.aiwnExportDiskPack = function() {
  const FS = Module.FS;
  if (!FS) throw new Error('FS not initialized');
  const skipTop = new Set(['dev', 'proc', 'tmp', 'HCRT2.BIN', 'HCRT2.DBG.Z']);
  const entries = [];
  const te = new TextEncoder();
  let totalBytes = 8;
  function walk(dir, depth) {
    let names;
    try { names = FS.readdir(dir); } catch (e) { return; }
    names.sort();
    for (const name of names) {
      if (name === '.' || name === '..') continue;
      if (depth === 0 && skipTop.has(name)) continue;
      const full = dir === '/' ? '/' + name : dir + '/' + name;
      let st;
      try { st = FS.stat(full); } catch (e) { continue; }
      if (FS.isDir(st.mode)) {
        walk(full, depth + 1);
      } else if (FS.isFile(st.mode)) {
        let data;
        try { data = FS.readFile(full); } catch (e) { continue; }
        const pbytes = te.encode(full);
        entries.push({pbytes, data});
        totalBytes += 2 + pbytes.length + 4 + data.length;
      }
    }
  }
  walk('/', 0);
  const out = new Uint8Array(totalBytes);
  const dv = new DataView(out.buffer);
  dv.setUint32(0, 0x4b415041, true); /* 'APAK' */
  dv.setUint32(4, entries.length, true);
  let at = 8;
  for (const e of entries) {
    dv.setUint16(at, e.pbytes.length, true); at += 2;
    out.set(e.pbytes, at); at += e.pbytes.length;
    dv.setUint32(at, e.data.length, true); at += 4;
    out.set(e.data, at); at += e.data.length;
  }
  return {bytes: out, files: entries.length};
};

Module.aiwnImportDiskPack = function(raw) {
  const FS = Module.FS;
  if (!FS) throw new Error('FS not initialized');
  const u8 = raw instanceof Uint8Array ? raw : new Uint8Array(raw);
  const dv = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  if (u8.byteLength < 8 || dv.getUint32(0, true) !== 0x4b415041)
    throw new Error('Invalid APAK disk image');
  const count = dv.getUint32(4, true);
  const td = new TextDecoder();
  const entries = [];
  const paths = new Set();
  const reserved = new Set(['dev', 'proc', 'tmp', 'HCRT2.BIN', 'HCRT2.DBG.Z']);
  let at = 8;
  const requireBytes = size => {
    if (size > u8.byteLength - at) throw new Error('Truncated APAK disk image');
  };
  // Validate the entire archive before touching the running guest's disk.
  for (let i = 0; i < count; i++) {
    requireBytes(2);
    const plen = dv.getUint16(at, true); at += 2;
    requireBytes(plen + 4);
    const vpath = td.decode(u8.subarray(at, at + plen)); at += plen;
    const parts = vpath.slice(1).split('/');
    if (!vpath.startsWith('/') || reserved.has(parts[0]) ||
        vpath.includes('\0') || parts.some(p => !p || p === '.' || p === '..') ||
        paths.has(vpath))
      throw new Error('Invalid APAK disk entry path');
    paths.add(vpath);
    const dlen = dv.getUint32(at, true); at += 4;
    requireBytes(dlen);
    entries.push({vpath, parts, data: u8.subarray(at, at + dlen)});
    at += dlen;
  }
  if (at !== u8.byteLength) throw new Error('Unexpected trailing APAK data');

  const dirs = new Set(['/']);
  for (const {vpath, parts} of entries) {
    let dir = '';
    for (const part of parts.slice(0, -1)) {
      dir += '/' + part;
      if (paths.has(dir)) throw new Error('Conflicting APAK file and directory');
      if (!dirs.has(dir)) {
        const node = FS.analyzePath(dir).object;
        if (node && !FS.isDir(node.mode)) throw new Error('APAK directory conflicts with a file');
        dirs.add(dir);
      }
    }
    const node = FS.analyzePath(vpath).object;
    if (node && !FS.isFile(node.mode)) throw new Error('APAK file conflicts with a directory');
  }
  for (const dir of dirs)
    if (!FS.analyzePath(dir).exists) FS.mkdir(dir);
  for (const {vpath, data} of entries) FS.writeFile(vpath, data);
  return count;
};
