use std::env;
use wasmtime::*;

fn main() -> Result<()> {
    let args: Vec<String> = env::args().collect();
    let path = args.get(1).map(String::as_str).unwrap_or("hot.wasm");
    let iters: u64 = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(200_000);
    let mut cfg = Config::new();
    cfg.profiler(ProfilingStrategy::JitDump);
    cfg.wasm_memory64(true);
    cfg.wasm_threads(true);
    cfg.shared_memory(true);
    cfg.wasm_multi_memory(true);
    cfg.wasm_tail_call(true);
    cfg.wasm_multi_value(true);
    cfg.wasm_reference_types(true);
    cfg.wasm_simd(true);
    cfg.wasm_relaxed_simd(true);
    cfg.wasm_exceptions(true);
    cfg.wasm_function_references(true);
    cfg.wasm_gc(true);
    cfg.wasm_extended_const(true);
    let engine = Engine::new(&cfg)?;
    let module = if path.ends_with(".cwasm") {
        unsafe { Module::deserialize_file(&engine, path)? }
    } else { Module::from_file(&engine, path)? };
    let mut store = Store::new(&engine, ());
    let imports: Vec<_> = module.imports().collect();
    let mut linker = Linker::new(&engine);
    for imp in &imports {
        let ext = match imp.ty() {
            ExternType::Func(ft) => Extern::Func(Func::new(&mut store, ft, |_, _, vals| {
                for v in vals.iter_mut() { *v = Val::I64(0); }
                Ok(())
            })),
            ExternType::Memory(mt) if mt.is_shared() => {
                let mut b = MemoryType::builder();
                b.min(2048).max(Some(131072)).memory64(true).shared(true);
                let grown = b.build()?;
                Extern::SharedMemory(SharedMemory::new(&engine, grown)?)
            }
            ExternType::Memory(mt) => Extern::Memory(Memory::new(&mut store, mt.clone())?),
            ExternType::Table(tt) => {
                let grown = TableType::new64(RefType::FUNCREF, 1_100_000, None)?;
                Extern::Table(Table::new(&mut store, grown, Ref::Func(None))?)
            }
            ExternType::Global(gt) => {
                let v = match gt.content() { ValType::I32 => Val::I32(0), _ => Val::I64(0) };
                Extern::Global(Global::new(&mut store, gt, v)?)
            }
            ExternType::Tag(tt) => Extern::Tag(Tag::new(&mut store, &tt)?),
        };
        linker.define(&mut store, imp.module(), imp.name(), ext)?;
    }
    let instance = linker.instantiate(&mut store, &module)?;
    let hot = instance.get_typed_func::<(i64,i64,i64,i64,i64,i64,i64,i64,i64,i64,i64,i64,i64,i64,i64,i64), i64>(&mut store, "hot")?;
    let mut acc = 0i64;
    for i in 0..iters {
        let x = i as i64;
        acc ^= hot.call(&mut store, (x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x))?;
    }
    println!("wasmtime: {:?} iterations, acc={}", iters, acc);
    Ok(())
}
