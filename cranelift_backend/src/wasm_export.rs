//! Wasm emission and single-module AOT bundling from Cranelift IR (CLIF).
//!
//! Supports three modes:
//! - Standalone: isolated module exporting `run` with zero imports.
//! - RuntimeSingle: single-function module for the Aiwnios late linker.
//! - Bundle (with `--features wasm-hcrt`): single-module AOT kernel bundle
//!   emitting all HolyC kernel functions + data + relocations into `HCRT2.BIN`.
use cranelift_codegen::ir::{
    ArgumentPurpose, AtomicRmwOp, Block, BlockArg, BlockCall, Endianness, ExternalName, Function,
    GlobalValueData, InstructionData as D, Opcode as O, StackSlot, Type, Value, ValueDef,
    condcodes::{FloatCC, IntCC},
    types,
};
use std::collections::{HashMap, HashSet};
#[cfg(feature = "wasm-hcrt")]
use std::ffi::CString;
use std::ffi::{c_char, c_void};
#[cfg(any(feature = "wasm-hcrt", target_family = "wasm"))]
use std::sync::Mutex;

const GUEST_ARGS: usize = 16;
const BUNDLE_BASE: i64 = 1 << 20; // AIWN_WASM_BUNDLE_BASE = 1048576
const WASM_YIELD_MAGIC: i64 = 0x4149574e594c4431; // "AIWNYLD1"
const WASM_ALLOC_HEAP_START: i64 = 0x100000;

type Result<T> = std::result::Result<T, String>;

#[derive(Clone, Copy, PartialEq, Eq)]
enum EmitMode {
    Standalone,
    RuntimeSingle,
    Bundle { self_index: u64 },
    WasmJit,
}

impl EmitMode {
    fn is_runtime(self) -> bool {
        !matches!(self, EmitMode::Standalone)
    }

    fn is_full_runtime(self) -> bool {
        matches!(self, EmitMode::Bundle { .. } | EmitMode::WasmJit)
    }

    fn is_bundle(self) -> bool {
        matches!(self, EmitMode::Bundle { .. })
    }

    fn frame_cell_import(self) -> u32 {
        match self {
            EmitMode::Bundle { .. } => 3,
            EmitMode::WasmJit => 2,
            _ => 0,
        }
    }

    fn jit_call_import(self) -> u32 {
        match self {
            EmitMode::Bundle { .. } => 4,
            EmitMode::WasmJit => 3,
            _ => 0,
        }
    }

    fn bundle_end_global(self) -> u32 {
        match self {
            EmitMode::Bundle { .. } => 4,
            EmitMode::WasmJit => 3,
            _ => 1,
        }
    }
}

#[derive(Clone, Copy, Default)]
struct JitPollInfo {
    poll_flag: i64,
    break_check: i64,
    yield_fn: i64,
    wasm_yield: i64,
    prof_start: i64,
    prof_stop: i64,
}

fn unsigned(out: &mut Vec<u8>, mut x: u32) {
    while x >= 128 {
        out.push(x as u8 | 128);
        x >>= 7;
    }
    out.push(x as u8);
}

fn signed(out: &mut Vec<u8>, mut x: i64) {
    loop {
        let b = x as u8 & 127;
        x >>= 7;
        if (x == 0 && b & 64 == 0) || (x == -1 && b & 64 != 0) {
            out.push(b);
            break;
        }
        out.push(b | 128);
    }
}

fn section(out: &mut Vec<u8>, id: u8, data: &[u8]) {
    out.push(id);
    unsigned(out, data.len() as u32);
    out.extend_from_slice(data);
}

fn name(bytes: &mut Vec<u8>, s: &str) {
    unsigned(bytes, s.len() as u32);
    bytes.extend(s.as_bytes());
}

fn import(bytes: &mut Vec<u8>, field: &str, desc: &[u8]) {
    name(bytes, "env");
    name(bytes, field);
    bytes.extend(desc);
}

fn valtype(ty: Type) -> Result<u8> {
    match ty {
        types::I8 | types::I16 | types::I32 => Ok(0x7f),
        types::I64 => Ok(0x7e),
        types::F32 => Ok(0x7d),
        types::F64 => Ok(0x7c),
        _ => Err(format!("unsupported value type {ty}")),
    }
}

fn cmp(cond: IntCC, ty: Type) -> Result<u8> {
    use IntCC::*;
    if !matches!(ty, types::I8 | types::I16 | types::I32 | types::I64) {
        return Err(format!("unsupported comparison width {ty}"));
    }
    let off = match cond {
        Equal => 0,
        NotEqual => 1,
        SignedLessThan => 2,
        UnsignedLessThan => 3,
        SignedGreaterThan => 4,
        UnsignedGreaterThan => 5,
        SignedLessThanOrEqual => 6,
        UnsignedLessThanOrEqual => 7,
        SignedGreaterThanOrEqual => 8,
        UnsignedGreaterThanOrEqual => 9,
    };
    Ok(if ty == types::I64 { 0x51 } else { 0x46 } + off)
}

fn binary(op: O, ty: Type) -> Result<u8> {
    if ty == types::F64 {
        return match op {
            O::Fadd => Ok(0xa0),
            O::Fsub => Ok(0xa1),
            O::Fmul => Ok(0xa2),
            O::Fdiv => Ok(0xa3),
            O::Fmin => Ok(0xa4),
            O::Fmax => Ok(0xa5),
            O::Fcopysign => Ok(0xa6),
            _ => Err(format!("unsupported f64 binary instruction {op}")),
        };
    }
    if ty == types::F32 {
        return match op {
            O::Fadd => Ok(0x92),
            O::Fsub => Ok(0x93),
            O::Fmul => Ok(0x94),
            O::Fdiv => Ok(0x95),
            O::Fmin => Ok(0x96),
            O::Fmax => Ok(0x97),
            O::Fcopysign => Ok(0x98),
            _ => Err(format!("unsupported f32 binary instruction {op}")),
        };
    }
    if !matches!(ty, types::I8 | types::I16 | types::I32 | types::I64) {
        return Err(format!("unsupported integer width {ty}"));
    }
    let off = match op {
        O::Iadd => 0,
        O::Isub => 1,
        O::Imul => 2,
        O::Sdiv => 3,
        O::Udiv => 4,
        O::Srem => 5,
        O::Urem => 6,
        O::Band => 7,
        O::Bor => 8,
        O::Bxor => 9,
        O::Ishl => 10,
        O::Sshr => 11,
        O::Ushr => 12,
        O::Rotl => 13,
        O::Rotr => 14,
        _ => return Err(format!("unsupported binary instruction {op}")),
    };
    Ok(if ty == types::I64 { 0x7c } else { 0x6a } + off)
}

#[derive(Clone)]
struct Chunk {
    block: Block,
    insts: Vec<cranelift_codegen::ir::Inst>,
    next_chunk: Option<u32>,
    starts_with_setjmp: bool,
}

fn func_call_name(f: &Function, func_ref: cranelift_codegen::ir::FuncRef) -> Option<&str> {
    match &f.dfg.ext_funcs[func_ref].name {
        ExternalName::TestCase(tc) => std::str::from_utf8(tc.raw()).ok(),
        _ => None,
    }
}

fn is_setjmp_call(f: &Function, inst: cranelift_codegen::ir::Inst) -> bool {
    match f.dfg.insts[inst] {
        D::Call { func_ref, .. } => func_call_name(f, func_ref) == Some("__wasm_setjmp"),
        _ => false,
    }
}

struct Emitter<'a> {
    f: &'a Function,
    slots: HashMap<Value, u32>,
    block_chunk: HashMap<Block, u32>,
    pc: u32,
    stack: HashMap<StackSlot, u32>,
    escaping_slots: HashSet<StackSlot>,
    uses_memory: bool,
    mode: EmitMode,
    sym_addrs: &'a HashMap<String, i64>,
    poll: JitPollInfo,
    params: usize,
    locals: Vec<u8>,
    frame_locals: HashMap<(StackSlot, u32), (Type, u32)>,
    entry: Block,
    code: Vec<u8>,
    // Per-task frame & EH locals (allocated when needed in Bundle mode)
    frame_cell_local: Option<u32>,
    saved_sp_local: Option<u32>,
    frame_base_local: Option<u32>,
    setjmp_resume_local: Option<u32>,
    setjmp_result_local: Option<u32>,
    call_callee_local: Option<u32>,
}

impl Emitter<'_> {
    fn alloc_local(&mut self, ty: u8) -> u32 {
        let idx = (self.params + self.locals.len()) as u32;
        self.locals.push(ty);
        idx
    }

    fn definition(&self, v: Value) -> Option<&D> {
        match self.f.dfg.value_def(self.f.dfg.resolve_aliases(v)) {
            ValueDef::Result(inst, _) => Some(&self.f.dfg.insts[inst]),
            _ => None,
        }
    }

    fn immediate(&self, v: Value) -> Option<i64> {
        match *self.definition(v)? {
            D::UnaryImm {
                opcode: O::Iconst,
                imm,
            } => Some(imm.bits()),
            _ => None,
        }
    }

    fn stack_offset(&self, v: Value, budget: u8) -> Option<(StackSlot, i64)> {
        if budget == 0 {
            return None;
        }
        match *self.definition(v)? {
            D::StackAddr {
                stack_slot, offset, ..
            } => Some((stack_slot, offset.into())),
            D::Binary {
                opcode: O::Iadd | O::Isub,
                args,
            } => {
                let op = self.definition(v)?.opcode();
                if let (Some((slot, base)), Some(delta)) = (
                    self.stack_offset(args[0], budget - 1),
                    self.immediate(args[1]),
                ) {
                    return Some((
                        slot,
                        if op == O::Isub {
                            base.checked_sub(delta)?
                        } else {
                            base.checked_add(delta)?
                        },
                    ));
                }
                if op == O::Iadd {
                    let (slot, base) = self.stack_offset(args[1], budget - 1)?;
                    return Some((slot, base.checked_add(self.immediate(args[0])?)?));
                }
                None
            }
            _ => None,
        }
    }

    fn promoted_stack_offset(&self, v: Value) -> Option<(StackSlot, i64)> {
        let (slot, off) = self.stack_offset(v, 16)?;
        if self.escaping_slots.contains(&slot) {
            return None;
        }
        Some((slot, off))
    }

    fn frame_access(&self, ty: Type, arg: Value, offset: i64) -> Result<Option<(StackSlot, u32)>> {
        let Some((slot, base)) = self.promoted_stack_offset(arg) else {
            return Ok(None);
        };
        let i = base
            .checked_add(offset)
            .and_then(|i| u32::try_from(i).ok())
            .ok_or("invalid stack slot offset")?;
        let size = self.f.sized_stack_slots[slot].size;
        if !matches!(
            ty,
            types::I8 | types::I16 | types::I32 | types::I64 | types::F32 | types::F64
        ) || i > size
            || ty.bytes() > size - i
        {
            return Err("unsupported or out-of-slot memory access".into());
        }
        Ok(Some((slot, i)))
    }

    fn frame_local(&mut self, slot: StackSlot, offset: u32, ty: Type) -> Result<u32> {
        if let Some(&(found, local)) = self.frame_locals.get(&(slot, offset))
            && found == ty
        {
            return Ok(local);
        }
        for (&(s, at), &(existing, _)) in &self.frame_locals {
            if s == slot && offset < at + existing.bytes() && at < offset + ty.bytes() {
                return Err("overlapping or differently typed frame accesses".into());
            }
        }
        let local = self.alloc_local(valtype(ty)?);
        self.frame_locals.insert((slot, offset), (ty, local));
        Ok(local)
    }

    fn input_value(&self, v: Value) -> bool {
        matches!(self.f.dfg.value_def(self.f.dfg.resolve_aliases(v)),
                 ValueDef::Param(block, _) if block == self.entry)
    }

    fn guest_argument(&self, v: Value) -> bool {
        if self.input_value(v) {
            return true;
        }
        let dfg = &self.f.dfg;
        let v = dfg.resolve_aliases(v);
        let ValueDef::Result(load, _) = dfg.value_def(v) else {
            return false;
        };
        let D::Load {
            opcode: O::Load,
            arg,
            offset,
            ..
        } = dfg.insts[load]
        else {
            return false;
        };
        let Ok(Some(target)) = self.frame_access(types::I64, arg, offset.into()) else {
            return false;
        };
        let mut initialized = false;
        for block in self.f.layout.blocks() {
            let mut saw_load = false;
            for i in self.f.layout.block_insts(block) {
                saw_load |= i == load;
                let D::Store {
                    opcode: O::Store,
                    args,
                    offset,
                    ..
                } = dfg.insts[i]
                else {
                    continue;
                };
                if self.frame_access(dfg.value_type(args[0]), args[1], offset.into())
                    == Ok(Some(target))
                {
                    if initialized
                        || block != self.entry
                        || saw_load
                        || !self.input_value(args[0])
                        || dfg.value_type(args[0]) != types::I64
                    {
                        return false;
                    }
                    initialized = true;
                }
            }
        }
        initialized
    }

    fn guest_address(&self, v: Value, budget: u8) -> bool {
        if self.mode.is_full_runtime() {
            return true;
        }
        if self.guest_argument(v) {
            return true;
        }
        if budget == 0 {
            return false;
        }
        match self.definition(v) {
            Some(D::Binary {
                opcode: O::Iadd,
                args,
            }) => {
                (self.guest_address(args[0], budget - 1) && self.immediate(args[1]).is_some())
                    || (self.guest_address(args[1], budget - 1)
                        && self.immediate(args[0]).is_some())
            }
            Some(D::Binary {
                opcode: O::Isub,
                args,
            }) => self.guest_address(args[0], budget - 1) && self.immediate(args[1]).is_some(),
            _ => false,
        }
    }

    fn emit_addr(&mut self, arg: Value, offset: i64) -> Result<()> {
        self.get(arg)?;
        if offset != 0 {
            self.constant(types::I64, offset)?;
            self.code.push(0x7c); // i64.add
        }
        Ok(())
    }

    fn memory(
        &mut self,
        op: O,
        ty: Type,
        arg: Value,
        offset: i64,
        stored: Option<Value>,
    ) -> Result<()> {
        // Fast path: non-escaping fixed-offset stack slot promoted to a local (plain Load/Store).
        if matches!(op, O::Load | O::Store)
            && let Some((slot, i)) = self.frame_access(ty, arg, offset)?
        {
            if self.mode.is_runtime() {
                let local = self.frame_local(slot, i, ty)?;
                if let Some(v) = stored {
                    self.get(v)?;
                }
                self.local(if stored.is_some() { 0x21 } else { 0x20 }, local);
                return Ok(());
            }
            self.uses_memory = true;
            self.constant(types::I32, i64::from(self.stack[&slot] + i))?;
        } else if self.mode.is_runtime()
            && self.guest_address(arg, 16)
            && self.f.dfg.value_type(arg) == types::I64
        {
            self.emit_addr(arg, offset)?;
        } else {
            return Err("non-stack memory access (requires a guest pointer parameter)".into());
        }

        if let Some(v) = stored {
            self.get(v)?;
        }
        let opcode = match (op, ty) {
            (O::Load, types::I8) => 0x2d,  // i32.load8_u
            (O::Load, types::I16) => 0x2f, // i32.load16_u
            (O::Load, types::I32) => 0x28, // i32.load
            (O::Load, types::I64) => 0x29, // i64.load
            (O::Load, types::F32) => 0x2a, // f32.load
            (O::Load, types::F64) => 0x2b, // f64.load

            (O::Uload8, types::I16 | types::I32) => 0x2d,
            (O::Uload8, types::I64) => 0x31,
            (O::Sload8, types::I16 | types::I32) => 0x2c,
            (O::Sload8, types::I64) => 0x30,
            (O::Uload16, types::I32) => 0x2f,
            (O::Uload16, types::I64) => 0x33,
            (O::Sload16, types::I32) => 0x2e,
            (O::Sload16, types::I64) => 0x32,
            (O::Uload32, types::I64) => 0x35,
            (O::Sload32, types::I64) => 0x34,

            (O::Store, types::I8) => 0x3a,  // i32.store8
            (O::Store, types::I16) => 0x3b, // i32.store16
            (O::Store, types::I32) => 0x36, // i32.store
            (O::Store, types::I64) => 0x37, // i64.store
            (O::Store, types::F32) => 0x38, // f32.store
            (O::Store, types::F64) => 0x39, // f64.store

            (O::Istore8, types::I8 | types::I16 | types::I32) => 0x3a,
            (O::Istore8, types::I64) => 0x3c,
            (O::Istore16, types::I16 | types::I32) => 0x3b,
            (O::Istore16, types::I64) => 0x3d,
            (O::Istore32, types::I64) => 0x3e,
            _ => return Err(format!("unsupported memory op {op} width {ty}")),
        };
        self.code.extend([opcode, 0, 0]); // byte alignment, offset already applied
        Ok(())
    }

    fn emit_arg_as_i64(&mut self, v: Value) -> Result<()> {
        let ty = self.f.dfg.value_type(v);
        self.get(v)?;
        match ty {
            types::I64 => {}
            types::F64 => self.code.push(0xbd), // i64.reinterpret_f64
            types::I8 | types::I16 | types::I32 => self.code.push(0xad), // i64.extend_i32_u
            types::F32 => {
                self.code.push(0xbc); // i32.reinterpret_f32
                self.code.push(0xad); // i64.extend_i32_u
            }
            _ => return Err(format!("unsupported call argument type {ty}")),
        }
        Ok(())
    }

    fn push_padded_args(&mut self, values: &[Value]) -> Result<()> {
        for &v in values {
            self.emit_arg_as_i64(v)?;
        }
        for _ in values.len()..GUEST_ARGS {
            self.constant(types::I64, 0)?;
        }
        Ok(())
    }

    fn call_trampoline(&mut self, callee_local: u32, values: &[Value], import: u32) -> Result<()> {
        self.local(0x20, callee_local);
        self.constant(types::I64, values.len() as i64)?;
        self.push_padded_args(values)?;
        self.local(0x10, import);
        Ok(())
    }

    fn guest_call(&mut self, args: &[Value], results: &[Value]) -> Result<()> {
        let (&callee, values) = args.split_first().ok_or("missing call target")?;
        if self.f.dfg.value_type(callee) != types::I64 || values.len() > GUEST_ARGS {
            return Err("unsupported call ABI (callee width or >16 args)".into());
        }
        if !self.mode.is_full_runtime() {
            if !self.guest_argument(callee)
                || values
                    .iter()
                    .any(|&v| self.f.dfg.value_type(v) != types::I64)
                || !matches!(results, [r] if self.f.dfg.value_type(*r) == types::I64)
            {
                return Err(
                    "unsupported call ABI (needs an integer function-pointer parameter)".into(),
                );
            }
            self.get(callee)?;
            self.constant(types::I64, BUNDLE_BASE)?;
            self.code.extend([0x54, 0x04, 0x7e]); // i64.lt_u; if -> i64
            self.get(callee)?;
            self.constant(types::I64, values.len() as i64)?;
            self.push_padded_args(values)?;
            self.local(0x10, 1); // __aiwn_ffi_suspend
            self.code.push(0x05);
            self.get(callee)?;
            self.local(0x23, 1); // __aiwn_bundle_end
            self.code.extend([0x54, 0x04, 0x7e]);
            self.push_padded_args(values)?;
            self.get(callee)?;
            self.code.extend([0x11, 0, 0]); // call_indirect type 0, table 0
            self.code.push(0x05);
            self.get(callee)?;
            self.constant(types::I64, values.len() as i64)?;
            self.push_padded_args(values)?;
            self.local(0x10, 0); // __aiwn_jit_call
            self.code.extend([0x0b, 0x0b]);
            return Ok(());
        }

        // Bundle / WasmJit mode: 3-way dispatch.
        let cl = match self.call_callee_local {
            Some(l) => l,
            None => {
                let l = self.alloc_local(0x7e);
                self.call_callee_local = Some(l);
                l
            }
        };
        let bundle_end_glob = self.mode.bundle_end_global();
        let jit_call_imp = self.mode.jit_call_import();
        let is_suspending_const = self.mode == EmitMode::WasmJit
            && self.immediate(callee).is_some_and(|addr| {
                addr != 0
                    && (addr == self.poll.break_check
                        || addr == self.poll.wasm_yield
                        || addr == self.poll.prof_start
                        || addr == self.poll.prof_stop)
            });

        self.get(callee)?;
        self.local(0x21, cl);

        // if callee >= BUNDLE_BASE
        self.local(0x20, cl);
        self.constant(types::I64, BUNDLE_BASE)?;
        self.code.extend([0x5a, 0x04, 0x7e]); // i64.ge_u; if (result i64)

        // if callee < __aiwn_bundle_end
        self.local(0x20, cl);
        self.local(0x23, bundle_end_glob);
        self.code.extend([0x54, 0x04, 0x7e]); // i64.lt_u; if (result i64)
        self.push_padded_args(values)?;
        self.local(0x20, cl);
        self.code.extend([0x11, 1, 0]); // call_indirect type 1, table 0

        // else (JIT range: check table.size & !ref.is_null(table.get))
        self.code.push(0x05);
        self.local(0x20, cl);
        self.code.extend([0xfc, 16, 0, 0x54, 0x04, 0x7e]); // table.size 0; i64.lt_u; if -> i64
        self.local(0x20, cl);
        self.code.extend([0x25, 0, 0xd1, 0x04, 0x7e]); // table.get 0; ref.is_null; if -> i64
        self.call_trampoline(cl, values, jit_call_imp)?;
        self.code.push(0x05);
        self.push_padded_args(values)?;
        self.local(0x20, cl);
        self.code.extend([0x11, 1, 0]); // call_indirect type 1, table 0
        self.code.push(0x0b); // end ref.is_null
        self.code.push(0x05); // else out-of-range table
        self.call_trampoline(cl, values, jit_call_imp)?;
        self.code.push(0x0b); // end table.size
        self.code.push(0x0b); // end bundle_end

        // else (host C import: callee < BUNDLE_BASE)
        self.code.push(0x05);
        if self.mode.is_bundle() && values.len() >= 2 {
            // Check indirect call to AiwnWasmYield via global 3 (__aiwn_yield_index)
            self.local(0x20, cl);
            self.local(0x23, 3); // global.get 3 (__aiwn_yield_index)
            self.code.extend([0x51, 0x04, 0x7e]); // i64.eq; if -> i64
            self.emit_arg_as_i64(values[0])?;
            self.emit_arg_as_i64(values[1])?;
            self.local(0x10, 1); // call 1 (env.__aiwn_yield)
            self.code.push(0x05);
            self.call_trampoline(cl, values, 0)?; // call 0 (env.__aiwn_ffi)
            self.code.push(0x0b);
        } else {
            self.call_trampoline(cl, values, if is_suspending_const { 1 } else { 0 })?;
        }
        self.code.push(0x0b); // end >= BUNDLE_BASE

        // Convert i64 result to expected CLIF result(s)
        match results {
            [] => self.code.push(0x1a), // drop
            [r] => match self.f.dfg.value_type(*r) {
                types::I64 => {}
                types::F64 => self.code.push(0xbf), // f64.reinterpret_i64
                types::I8 | types::I16 | types::I32 => self.code.push(0xa7), // i32.wrap_i64
                types::F32 => {
                    self.code.push(0xa7);
                    self.code.push(0xbe); // f32.reinterpret_i32
                }
                ty => return Err(format!("unsupported call result type {ty}")),
            },
            [r0, r1]
                if self.f.dfg.value_type(*r0) == types::I64
                    && self.f.dfg.value_type(*r1) == types::F64 =>
            {
                // Multi-result HolyC native signature [I64, F64]: tee r0, reinterpret into r1
                self.local(0x22, self.index(*r0)?);
                self.code.push(0xbf);
                self.set(*r1)?;
            }
            _ => return Err("unsupported multi-result call_indirect".into()),
        }
        Ok(())
    }

    fn wasm_intrinsic(
        &mut self,
        callee_name: &str,
        args: &[Value],
        results: &[Value],
        chunk_pc: u32,
    ) -> Result<()> {
        match callee_name {
            "__wasm_setjmp" => {
                let pad = args[0];
                let res_local = self.setjmp_result_local.ok_or("missing setjmp_result_local")?;
                let resume_local = self.setjmp_resume_local.ok_or("missing setjmp_resume_local")?;

                // if setjmp_result == 0: arm this frame and stamp pad[0..2]
                self.local(0x20, res_local);
                self.code.extend([0x50, 0x04, 0x40]); // i64.eqz; if
                self.get(pad)?;
                self.local(0x21, resume_local);
                // pad[0] = pad
                self.local(0x20, resume_local);
                self.local(0x20, resume_local);
                self.code.extend([0x37, 3, 0]);
                // pad[1] = chunk_pc
                self.local(0x20, resume_local);
                self.constant(types::I64, i64::from(chunk_pc))?;
                self.code.extend([0x37, 3, 8]);
                // pad[2] (WASM_STATE_FUNC = 16) = self_index
                self.local(0x20, resume_local);
                match self.mode {
                    EmitMode::Bundle { self_index } => {
                        self.constant(types::I64, self_index as i64)?;
                    }
                    EmitMode::WasmJit => {
                        self.local(0x23, 0); // global.get 0 (__aiwn_table_index)
                        self.code.push(0xad); // i64.extend_i32_u
                    }
                    _ => return Err("__wasm_setjmp outside bundle/jit".into()),
                }
                self.code.extend([0x37, 3, 16]);
                self.code.push(0x0b); // end if

                // result = setjmp_result; setjmp_result = 0
                if let [r] = results {
                    self.local(0x20, res_local);
                    self.set(*r)?;
                }
                self.constant(types::I64, 0)?;
                self.local(0x21, res_local);
                Ok(())
            }
            "__wasm_longjmp" => {
                let pad = args[0];
                self.get(pad)?;
                self.code.extend([0x29, 3, 0]); // pad[0] cookie
                self.get(pad)?;
                self.code.extend([0x29, 3, 8]); // pad[1] resume_pc
                self.code.extend([0x08, 0]); // throw tag 0
                Ok(())
            }
            "__wasm_context_set_rip" => {
                let state = args[0];
                let func = args[1];
                // state[0] = WASM_YIELD_MAGIC
                self.get(state)?;
                self.constant(types::I64, WASM_YIELD_MAGIC)?;
                self.code.extend([0x37, 3, 0]);
                // state[8] (PC) = 0
                self.get(state)?;
                self.constant(types::I64, 0)?;
                self.code.extend([0x37, 3, 8]);
                // state[16] (FUNC) = func
                self.get(state)?;
                self.get(func)?;
                self.code.extend([0x37, 3, 16]);
                // state[32] (RESUME) = 1
                self.get(state)?;
                self.constant(types::I64, 1)?;
                self.code.extend([0x37, 3, 32]);
                if let [r] = results {
                    self.constant(types::I64, 0)?;
                    self.set(*r)?;
                }
                Ok(())
            }
            "__wasm_yield" => {
                if self.mode.is_bundle() {
                    self.get(args[0])?;
                    self.get(args[1])?;
                    self.local(0x10, 1); // call 1 (env.__aiwn_yield)
                } else {
                    self.constant(types::I64, self.poll.wasm_yield)?;
                    self.constant(types::I64, 2)?;
                    self.push_padded_args(args)?;
                    self.local(0x10, 1); // call 1 (env.__aiwn_ffi_suspend)
                }
                match results {
                    [] => self.code.push(0x1a),
                    [r] => self.set(*r)?,
                    _ => return Err("__wasm_yield multi-result".into()),
                }
                Ok(())
            }
            _ => Err(format!("unsupported direct call to {callee_name}")),
        }
    }

    fn emit_frame_restore(&mut self) {
        if let (Some(cell), Some(saved)) = (self.frame_cell_local, self.saved_sp_local) {
            self.local(0x20, cell);
            self.local(0x20, saved);
            self.code.extend([0x37, 3, 0]); // i64.store align=3 offset=0
        }
    }

    fn index(&self, v: Value) -> Result<u32> {
        self.slots
            .get(&self.f.dfg.resolve_aliases(v))
            .copied()
            .ok_or_else(|| format!("no local for {v}"))
    }

    fn local(&mut self, opcode: u8, i: u32) {
        self.code.push(opcode);
        unsigned(&mut self.code, i);
    }

    fn get(&mut self, v: Value) -> Result<()> {
        if self.promoted_stack_offset(v).is_some() {
            return Err("stack address escapes the standalone module's stack".into());
        }
        self.local(0x20, self.index(v)?);
        Ok(())
    }

    fn set(&mut self, v: Value) -> Result<()> {
        self.local(0x21, self.index(v)?);
        Ok(())
    }

    fn constant(&mut self, ty: Type, val: i64) -> Result<()> {
        self.code
            .push(if valtype(ty)? == 0x7e { 0x42 } else { 0x41 });
        signed(
            &mut self.code,
            match ty {
                types::I8 => val as u8 as i64,
                types::I16 => val as u16 as i64,
                types::I32 => val as i32 as i64,
                _ => val,
            },
        );
        Ok(())
    }

    fn normalize(&mut self, ty: Type) -> Result<()> {
        if matches!(ty, types::I8 | types::I16) {
            self.constant(types::I32, (1 << ty.bits()) - 1)?;
            self.code.push(0x71); // i32.and
        }
        Ok(())
    }

    fn extend_signed_narrow(&mut self, ty: Type) {
        match ty {
            types::I8 => self.code.push(0xc0),
            types::I16 => self.code.push(0xc1),
            _ => {}
        }
    }

    fn unary(&mut self, op: O, arg: Value, result: Value) -> Result<()> {
        let from = self.f.dfg.value_type(arg);
        let to = self.f.dfg.value_type(result);
        if matches!(op, O::Ineg | O::Bnot) {
            self.constant(from, if op == O::Ineg { 0 } else { -1 })?;
        }
        self.get(arg)?;
        match (op, from, to) {
            (O::Ireduce, types::I64, types::I8 | types::I16 | types::I32) => self.code.push(0xa7),
            (O::Ireduce, types::I16 | types::I32, types::I8 | types::I16) => {}
            (O::Uextend, types::I32 | types::I16 | types::I8, types::I64) => self.code.push(0xad),
            (O::Uextend, types::I8 | types::I16, types::I16 | types::I32) => {}
            (O::Sextend, types::I8 | types::I16 | types::I32, types::I64) => {
                self.extend_signed_narrow(from);
                self.code.push(0xac);
            }
            (O::Sextend, types::I8 | types::I16, types::I16 | types::I32) => {
                self.extend_signed_narrow(from)
            }
            (O::Bitcast, a, b) if a == b => {}
            (O::Bitcast, types::I64, types::F64) => self.code.push(0xbf),
            (O::Bitcast, types::F64, types::I64) => self.code.push(0xbd),
            (O::Bitcast, types::I32, types::F32) => self.code.push(0xbe),
            (O::Bitcast, types::F32, types::I32) => self.code.push(0xbc),
            (O::Ineg, types::I64, types::I64) => self.code.push(0x7d),
            (O::Ineg, _, _) => self.code.push(0x6b),
            (O::Bnot, types::I64, types::I64) => self.code.push(0x85),
            (O::Bnot, _, _) => self.code.push(0x73),
            (O::Clz, types::I64, types::I64) => self.code.push(0x79),
            (O::Clz, types::I32, types::I32) => self.code.push(0x67),
            (O::Ctz, types::I64, types::I64) => self.code.push(0x7a),
            (O::Ctz, types::I32, types::I32) => self.code.push(0x68),
            (O::Popcnt, types::I64, types::I64) => self.code.push(0x7b),
            (O::Popcnt, types::I32, types::I32) => self.code.push(0x69),
            (O::Fabs, types::F64, types::F64) => self.code.push(0x99),
            (O::Fneg, types::F64, types::F64) => self.code.push(0x9a),
            (O::Ceil, types::F64, types::F64) => self.code.push(0x9b),
            (O::Floor, types::F64, types::F64) => self.code.push(0x9c),
            (O::Trunc, types::F64, types::F64) => self.code.push(0x9d),
            (O::Nearest, types::F64, types::F64) => self.code.push(0x9e),
            (O::Sqrt, types::F64, types::F64) => self.code.push(0x9f),
            (O::Fabs, types::F32, types::F32) => self.code.push(0x8b),
            (O::Fneg, types::F32, types::F32) => self.code.push(0x8c),
            (O::Ceil, types::F32, types::F32) => self.code.push(0x8d),
            (O::Floor, types::F32, types::F32) => self.code.push(0x8e),
            (O::Trunc, types::F32, types::F32) => self.code.push(0x8f),
            (O::Nearest, types::F32, types::F32) => self.code.push(0x90),
            (O::Sqrt, types::F32, types::F32) => self.code.push(0x91),
            (O::Fpromote, types::F32, types::F64) => self.code.push(0xbb),
            (O::Fdemote, types::F64, types::F32) => self.code.push(0xb6),
            (O::FcvtFromSint, types::I8 | types::I16 | types::I32, types::F32) => {
                self.extend_signed_narrow(from);
                self.code.push(0xb2);
            }
            (O::FcvtFromUint, types::I8 | types::I16 | types::I32, types::F32) => {
                self.code.push(0xb3)
            }
            (O::FcvtFromSint, types::I64, types::F32) => self.code.push(0xb4),
            (O::FcvtFromUint, types::I64, types::F32) => self.code.push(0xb5),
            (O::FcvtFromSint, types::I8 | types::I16 | types::I32, types::F64) => {
                self.extend_signed_narrow(from);
                self.code.push(0xb7);
            }
            (O::FcvtFromUint, types::I8 | types::I16 | types::I32, types::F64) => {
                self.code.push(0xb8)
            }
            (O::FcvtFromSint, types::I64, types::F64) => self.code.push(0xb9),
            (O::FcvtFromUint, types::I64, types::F64) => self.code.push(0xba),
            (O::FcvtToSint | O::FcvtToSintSat, types::F32, types::I32) => {
                self.code.extend([0xfc, 0x00])
            }
            (O::FcvtToUint | O::FcvtToUintSat, types::F32, types::I32) => {
                self.code.extend([0xfc, 0x01])
            }
            (O::FcvtToSint | O::FcvtToSintSat, types::F64, types::I32) => {
                self.code.extend([0xfc, 0x02])
            }
            (O::FcvtToUint | O::FcvtToUintSat, types::F64, types::I32) => {
                self.code.extend([0xfc, 0x03])
            }
            (O::FcvtToSint | O::FcvtToSintSat, types::F32, types::I64) => {
                self.code.extend([0xfc, 0x04])
            }
            (O::FcvtToUint | O::FcvtToUintSat, types::F32, types::I64) => {
                self.code.extend([0xfc, 0x05])
            }
            (O::FcvtToSint | O::FcvtToSintSat, types::F64, types::I64) => {
                self.code.extend([0xfc, 0x06])
            }
            (O::FcvtToUint | O::FcvtToUintSat, types::F64, types::I64) => {
                self.code.extend([0xfc, 0x07])
            }
            _ => return Err(format!("unsupported conversion {op} {from} -> {to}")),
        }
        Ok(())
    }

    fn condition(&mut self, v: Value) -> Result<()> {
        self.get(v)?;
        if self.f.dfg.value_type(v) == types::I64 {
            self.code.extend([0x50, 0x45]); // i64.eqz, i32.eqz
        }
        Ok(())
    }

    fn emit_backedge_poll(&mut self) -> Result<()> {
        if self.mode != EmitMode::WasmJit
            || self.poll.poll_flag == 0
            || self.poll.break_check == 0
            || self.poll.yield_fn == 0
        {
            return Ok(());
        }
        self.constant(types::I64, self.poll.poll_flag)?;
        self.code.extend([0x2d, 0, 0]); // i32.load8_u
        self.code.extend([0x04, 0x40]); // if
        // call __aiwn_ffi_suspend(break_check, 0, 0..0)
        self.constant(types::I64, self.poll.break_check)?;
        self.constant(types::I64, 0)?;
        for _ in 0..GUEST_ARGS {
            self.constant(types::I64, 0)?;
        }
        self.local(0x10, 1); // env.__aiwn_ffi_suspend
        self.code.extend([0x50, 0x45, 0x04, 0x40]); // i64.eqz; i32.eqz; if
        for _ in 0..GUEST_ARGS {
            self.constant(types::I64, 0)?;
        }
        self.constant(types::I64, self.poll.yield_fn)?;
        self.code.extend([0x11, 1, 0, 0x1a]); // call_indirect type 1 table 0; drop
        self.code.push(0x0b); // end inner if
        self.code.push(0x0b); // end outer if
        Ok(())
    }

    fn edge(&mut self, call: BlockCall, cur_pc: u32, loop_depth: u32) -> Result<()> {
        let pool = &self.f.dfg.value_lists;
        let dst = call.block(pool);
        for arg in call.args(pool) {
            let BlockArg::Value(v) = arg else {
                return Err("exception block arguments are unsupported".into());
            };
            self.get(v)?;
        }
        for &v in self.f.dfg.block_params(dst).iter().rev() {
            self.set(v)?;
        }
        let pc = self
            .block_chunk
            .get(&dst)
            .copied()
            .ok_or("branch to missing block")?;
        if pc <= cur_pc {
            self.emit_backedge_poll()?;
        }
        self.constant(types::I32, pc as i64)?;
        self.local(0x21, self.pc);
        self.local(0x0c, loop_depth);
        Ok(())
    }

    fn atomic_rmw(
        &mut self,
        op: AtomicRmwOp,
        addr: Value,
        val: Value,
        ty: Type,
    ) -> Result<()> {
        let base_idx = match op {
            AtomicRmwOp::Add => 0u8,
            AtomicRmwOp::Sub => 1,
            AtomicRmwOp::And => 2,
            AtomicRmwOp::Or => 3,
            AtomicRmwOp::Xor => 4,
            AtomicRmwOp::Xchg => 5,
            _ => return Err(format!("unsupported atomic_rmw op {op:?}")),
        };
        let (opc, align) = match ty {
            types::I8 => (0x20 + base_idx * 7, 0u8),  // i32.atomic.rmw8.<op>_u
            types::I16 => (0x21 + base_idx * 7, 1u8), // i32.atomic.rmw16.<op>_u
            types::I32 => (0x1e + base_idx * 7, 2u8), // i32.atomic.rmw.<op>
            types::I64 => (0x1f + base_idx * 7, 3u8), // i64.atomic.rmw.<op>
            _ => return Err(format!("unsupported atomic_rmw width {ty}")),
        };
        self.get(addr)?;
        self.get(val)?;
        self.code.extend([0xfe, opc, align, 0]);
        Ok(())
    }

    fn chunk(&mut self, chunk: &Chunk, chunk_pc: u32, loop_depth: u32) -> Result<()> {
        for &inst in &chunk.insts {
            let dfg = &self.f.dfg;
            let data = &dfg.insts[inst];
            let results = dfg.inst_results(inst);
            let op = data.opcode();

            // Non-escaping stack address calculations are consumed statically by
            // promoted frame accesses, never materialized as runtime pointers.
            if let [v] = results
                && self.promoted_stack_offset(*v).is_some()
            {
                continue;
            }

            let mut handled_results = false;
            match *data {
                D::NullAry { .. } if op == O::Nop => {}
                D::NullAry { .. } if op == O::Fence => {
                    self.code.extend([0xfe, 0x03, 0x00]); // atomic.fence
                }
                D::UnaryGlobalValue { global_value, .. } if op == O::SymbolValue => {
                    let GlobalValueData::Symbol {
                        name: ExternalName::TestCase(tc),
                        offset,
                        ..
                    } = &self.f.global_values[global_value]
                    else {
                        return Err(format!("unsupported global value {global_value}"));
                    };
                    let key = std::str::from_utf8(tc.raw())
                        .map_err(|_| "non-UTF8 symbol name")?;
                    let base = self
                        .sym_addrs
                        .get(key)
                        .copied()
                        .ok_or_else(|| format!("unresolved symbol {key}"))?;
                    let off: i64 = (*offset).into();
                    self.constant(types::I64, base.wrapping_add(off))?;
                }
                D::StackAddr {
                    stack_slot, offset, ..
                } => {
                    // Escaping stack slot: compute linear-memory address from $frame_base.
                    let fb = self
                        .frame_base_local
                        .ok_or("escaping stack_addr without per-task frame")?;
                    let slot_off = *self
                        .stack
                        .get(&stack_slot)
                        .ok_or("missing stack slot layout")?;
                    let total_off = i64::from(slot_off) + i64::from(offset);
                    self.local(0x20, fb);
                    if total_off != 0 {
                        self.constant(types::I64, total_off)?;
                        self.code.push(0x7c); // i64.add
                    }
                }
                D::Jump { destination, .. } => self.edge(destination, chunk_pc, loop_depth)?,
                D::Brif { arg, blocks, .. } => {
                    self.condition(arg)?;
                    self.code.extend([0x04, 0x40]); // if, empty result
                    self.edge(blocks[0], chunk_pc, loop_depth + 1)?;
                    self.code.push(0x05); // else
                    self.edge(blocks[1], chunk_pc, loop_depth + 1)?;
                    self.code.push(0x0b);
                }
                D::BranchTable { arg, table, .. } => {
                    let branches = dfg.jump_tables[table].all_branches();
                    for _ in branches {
                        self.code.extend([0x02, 0x40]);
                    }
                    self.get(arg)?;
                    let n = branches.len() as u32 - 1;
                    self.local(0x0e, n);
                    for i in 0..=n {
                        unsigned(&mut self.code, i);
                    }
                    for (i, &arm) in branches[1..].iter().chain(&branches[..1]).enumerate() {
                        self.code.push(0x0b);
                        self.edge(arm, chunk_pc, loop_depth + n - i as u32)?;
                    }
                }
                D::MultiAry { .. } if op == O::Return => {
                    self.emit_frame_restore();
                    let args = dfg.inst_args(inst);
                    if args.is_empty() && self.mode.is_runtime() {
                        self.constant(types::I64, 0)?;
                    } else {
                        for &arg in args {
                            self.get(arg)?;
                        }
                    }
                    self.code.push(0x0f);
                }
                D::Trap { .. } if op == O::Trap || op == O::Debugtrap => self.code.push(0x00),
                D::CondTrap { arg, .. } if op == O::Trapz || op == O::Trapnz => {
                    self.condition(arg)?;
                    if op == O::Trapz {
                        self.code.push(0x45);
                    }
                    self.code.extend([0x04, 0x40, 0x00, 0x0b]);
                }
                D::Load {
                    arg, flags, offset, ..
                } if matches!(
                    op,
                    O::Load
                        | O::Uload8
                        | O::Sload8
                        | O::Uload16
                        | O::Sload16
                        | O::Uload32
                        | O::Sload32
                ) =>
                {
                    let ty = dfg.value_type(results[0]);
                    if dfg.mem_flags[flags].explicit_endianness() == Some(Endianness::Big) {
                        return Err("big-endian loading is unsupported".into());
                    }
                    self.memory(op, ty, arg, offset.into(), None)?;
                }
                D::Store {
                    args,
                    flags,
                    offset,
                    ..
                } if matches!(op, O::Store | O::Istore8 | O::Istore16 | O::Istore32) => {
                    let ty = dfg.value_type(args[0]);
                    if dfg.mem_flags[flags].explicit_endianness() == Some(Endianness::Big) {
                        return Err("big-endian storing is unsupported".into());
                    }
                    self.memory(op, ty, args[1], offset.into(), Some(args[0]))?;
                }
                D::AtomicRmw {
                    op: rmw_op,
                    args,
                    ..
                } if op == O::AtomicRmw => {
                    let ty = dfg.value_type(results[0]);
                    self.atomic_rmw(rmw_op, args[0], args[1], ty)?;
                }
                D::Call { func_ref, .. } if self.mode.is_full_runtime() => {
                    let cname = func_call_name(self.f, func_ref)
                        .ok_or("unsupported unnamed direct call")?;
                    self.wasm_intrinsic(cname, dfg.inst_args(inst), results, chunk_pc)?;
                    handled_results = true;
                }
                D::CallIndirect { .. } if self.mode.is_runtime() => {
                    self.guest_call(dfg.inst_args(inst), results)?;
                    if results.len() == 2 {
                        handled_results = true;
                    }
                }
                D::UnaryImm { imm, .. } if op == O::Iconst => {
                    self.constant(dfg.value_type(results[0]), imm.bits())?;
                }
                D::UnaryIeee32 { imm, .. } if op == O::F32const => {
                    self.code.push(0x43);
                    self.code.extend(imm.bits().to_le_bytes());
                }
                D::UnaryIeee64 { imm, .. } if op == O::F64const => {
                    self.code.push(0x44);
                    self.code.extend(imm.bits().to_le_bytes());
                }
                D::IntCompare { args, cond, .. } => {
                    let ty = dfg.value_type(args[0]);
                    for arg in args {
                        self.get(arg)?;
                        if matches!(
                            cond,
                            IntCC::SignedLessThan
                                | IntCC::SignedLessThanOrEqual
                                | IntCC::SignedGreaterThan
                                | IntCC::SignedGreaterThanOrEqual
                        ) {
                            self.extend_signed_narrow(ty);
                        }
                    }
                    self.code.push(cmp(cond, ty)?);
                }
                D::FloatCompare { args, cond, .. }
                    if matches!(dfg.value_type(args[0]), types::F32 | types::F64) =>
                {
                    let is_f64 = dfg.value_type(args[0]) == types::F64;
                    let base = if is_f64 { 0x61u8 } else { 0x5bu8 };
                    match cond {
                        FloatCC::Equal
                        | FloatCC::NotEqual
                        | FloatCC::LessThan
                        | FloatCC::GreaterThan
                        | FloatCC::LessThanOrEqual
                        | FloatCC::GreaterThanOrEqual => {
                            let off = match cond {
                                FloatCC::Equal => 0,
                                FloatCC::NotEqual => 1,
                                FloatCC::LessThan => 2,
                                FloatCC::GreaterThan => 3,
                                FloatCC::LessThanOrEqual => 4,
                                FloatCC::GreaterThanOrEqual => 5,
                                _ => unreachable!(),
                            };
                            self.get(args[0])?;
                            self.get(args[1])?;
                            self.code.push(base + off);
                        }
                        FloatCC::Ordered => {
                            // (a == a) & (b == b)
                            self.get(args[0])?;
                            self.get(args[0])?;
                            self.code.push(base);
                            self.get(args[1])?;
                            self.get(args[1])?;
                            self.code.push(base);
                            self.code.push(0x71); // i32.and
                        }
                        FloatCC::Unordered => {
                            // (a != a) | (b != b)
                            self.get(args[0])?;
                            self.get(args[0])?;
                            self.code.push(base + 1);
                            self.get(args[1])?;
                            self.get(args[1])?;
                            self.code.push(base + 1);
                            self.code.push(0x72); // i32.or
                        }
                        FloatCC::UnorderedOrLessThan => {
                            // !(a >= b)
                            self.get(args[0])?;
                            self.get(args[1])?;
                            self.code.extend([base + 5, 0x45]);
                        }
                        FloatCC::UnorderedOrLessThanOrEqual => {
                            // !(a > b)
                            self.get(args[0])?;
                            self.get(args[1])?;
                            self.code.extend([base + 3, 0x45]);
                        }
                        FloatCC::UnorderedOrGreaterThan => {
                            // !(a <= b)
                            self.get(args[0])?;
                            self.get(args[1])?;
                            self.code.extend([base + 4, 0x45]);
                        }
                        FloatCC::UnorderedOrGreaterThanOrEqual => {
                            // !(a < b)
                            self.get(args[0])?;
                            self.get(args[1])?;
                            self.code.extend([base + 2, 0x45]);
                        }
                        FloatCC::UnorderedOrEqual => {
                            // (a == b) | (a != a) | (b != b)
                            self.get(args[0])?;
                            self.get(args[1])?;
                            self.code.push(base);
                            self.get(args[0])?;
                            self.get(args[0])?;
                            self.code.push(base + 1);
                            self.code.push(0x72);
                            self.get(args[1])?;
                            self.get(args[1])?;
                            self.code.push(base + 1);
                            self.code.push(0x72);
                        }
                        FloatCC::OrderedNotEqual => {
                            // (a < b) | (a > b)
                            self.get(args[0])?;
                            self.get(args[1])?;
                            self.code.push(base + 2);
                            self.get(args[0])?;
                            self.get(args[1])?;
                            self.code.push(base + 3);
                            self.code.push(0x72);
                        }
                    }
                }
                D::Binary { args, .. } if matches!(op, O::Smulhi | O::Umulhi) => {
                    let ty = dfg.value_type(args[0]);
                    let signed_mul = op == O::Smulhi;
                    match ty {
                        types::I32 => {
                            self.get(args[0])?;
                            self.code.push(if signed_mul { 0xac } else { 0xad }); // i64.extend_i32_{s,u}
                            self.get(args[1])?;
                            self.code.push(if signed_mul { 0xac } else { 0xad });
                            self.code.push(0x7e); // i64.mul
                            self.constant(types::I64, 32)?;
                            self.code.push(if signed_mul { 0x87 } else { 0x88 }); // i64.shr_{s,u}
                            self.code.push(0xa7); // i32.wrap_i64
                        }
                        types::I64 => {
                            // 64x64 -> high 64 bits via 32-bit halves
                            let a0 = self.alloc_local(0x7e);
                            let a1 = self.alloc_local(0x7e);
                            let b0 = self.alloc_local(0x7e);
                            let b1 = self.alloc_local(0x7e);
                            let p01 = self.alloc_local(0x7e);
                            let p10 = self.alloc_local(0x7e);
                            let mask = 0xffff_ffffi64;

                            self.get(args[0])?;
                            self.constant(types::I64, mask)?;
                            self.code.push(0x83); // i64.and
                            self.local(0x21, a0);
                            self.get(args[0])?;
                            self.constant(types::I64, 32)?;
                            self.code.push(0x88); // i64.shr_u
                            self.local(0x21, a1);

                            self.get(args[1])?;
                            self.constant(types::I64, mask)?;
                            self.code.push(0x83);
                            self.local(0x21, b0);
                            self.get(args[1])?;
                            self.constant(types::I64, 32)?;
                            self.code.push(0x88);
                            self.local(0x21, b1);

                            // p01 = a0 * b1; p10 = a1 * b0
                            self.local(0x20, a0);
                            self.local(0x20, b1);
                            self.code.push(0x7e);
                            self.local(0x21, p01);
                            self.local(0x20, a1);
                            self.local(0x20, b0);
                            self.code.push(0x7e);
                            self.local(0x21, p10);

                            // umulhi = (a1*b1) + (p01>>32) + (p10>>32) + ((((a0*b0)>>32) + (p01&mask) + (p10&mask)) >> 32)
                            self.local(0x20, a1);
                            self.local(0x20, b1);
                            self.code.push(0x7e);
                            self.local(0x20, p01);
                            self.constant(types::I64, 32)?;
                            self.code.push(0x88);
                            self.code.push(0x7c); // i64.add
                            self.local(0x20, p10);
                            self.constant(types::I64, 32)?;
                            self.code.push(0x88);
                            self.code.push(0x7c);

                            self.local(0x20, a0);
                            self.local(0x20, b0);
                            self.code.push(0x7e);
                            self.constant(types::I64, 32)?;
                            self.code.push(0x88);
                            self.local(0x20, p01);
                            self.constant(types::I64, mask)?;
                            self.code.push(0x83);
                            self.code.push(0x7c);
                            self.local(0x20, p10);
                            self.constant(types::I64, mask)?;
                            self.code.push(0x83);
                            self.code.push(0x7c);
                            self.constant(types::I64, 32)?;
                            self.code.push(0x88);
                            self.code.push(0x7c);

                            if signed_mul {
                                // smulhi = umulhi - ((a >>s 63) & b) - ((b >>s 63) & a)
                                self.get(args[0])?;
                                self.constant(types::I64, 63)?;
                                self.code.push(0x87); // i64.shr_s
                                self.get(args[1])?;
                                self.code.push(0x83); // i64.and
                                self.code.push(0x7d); // i64.sub
                                self.get(args[1])?;
                                self.constant(types::I64, 63)?;
                                self.code.push(0x87);
                                self.get(args[0])?;
                                self.code.push(0x83);
                                self.code.push(0x7d);
                            }
                        }
                        _ => return Err(format!("unsupported {op} width {ty}")),
                    }
                }
                D::Binary { args, .. } if matches!(op, O::Smin | O::Smax | O::Umin | O::Umax) => {
                    let ty = dfg.value_type(args[0]);
                    let cc = match op {
                        O::Smin => IntCC::SignedLessThan,
                        O::Smax => IntCC::SignedGreaterThan,
                        O::Umin => IntCC::UnsignedLessThan,
                        O::Umax => IntCC::UnsignedGreaterThan,
                        _ => unreachable!(),
                    };
                    self.get(args[0])?;
                    self.get(args[1])?;
                    self.get(args[0])?;
                    if matches!(op, O::Smin | O::Smax) {
                        self.extend_signed_narrow(ty);
                    }
                    self.get(args[1])?;
                    if matches!(op, O::Smin | O::Smax) {
                        self.extend_signed_narrow(ty);
                    }
                    self.code.push(cmp(cc, ty)?);
                    self.code.push(0x1b); // select
                }
                D::Binary { args, .. } => {
                    let ty = dfg.value_type(args[0]);
                    for (i, arg) in args.into_iter().enumerate() {
                        self.get(arg)?;
                        if matches!(op, O::Sdiv | O::Srem) || (op == O::Sshr && i == 0) {
                            self.extend_signed_narrow(ty);
                        }
                        if i == 1
                            && matches!(op, O::Ishl | O::Ushr | O::Sshr | O::Rotl | O::Rotr)
                        {
                            if ty == types::I64 && dfg.value_type(arg) != types::I64 {
                                self.code.push(0xad); // i64.extend_i32_u
                            } else if ty != types::I64 && dfg.value_type(arg) == types::I64 {
                                self.code.push(0xa7); // i32.wrap_i64
                            }
                            if matches!(ty, types::I8 | types::I16) {
                                self.constant(types::I32, i64::from(ty.bits() - 1))?;
                                self.code.push(0x71);
                            }
                        }
                    }
                    self.code.push(binary(op, ty)?);
                }
                D::Unary { arg, .. } | D::LoadNoOffset { arg, .. }
                    if matches!(
                        op,
                        O::Ireduce
                            | O::Uextend
                            | O::Sextend
                            | O::Bitcast
                            | O::Ineg
                            | O::Bnot
                            | O::Clz
                            | O::Ctz
                            | O::Popcnt
                            | O::Fneg
                            | O::Fabs
                            | O::Sqrt
                            | O::Ceil
                            | O::Floor
                            | O::Trunc
                            | O::Nearest
                            | O::Fpromote
                            | O::Fdemote
                            | O::FcvtFromSint
                            | O::FcvtFromUint
                            | O::FcvtToSint
                            | O::FcvtToUint
                            | O::FcvtToSintSat
                            | O::FcvtToUintSat
                    ) =>
                {
                    self.unary(op, arg, results[0])?
                }
                D::Unary { arg, .. } if op == O::Iabs => {
                    let ty = dfg.value_type(arg);
                    self.get(arg)?;
                    self.constant(ty, 0)?;
                    self.get(arg)?;
                    self.code.push(if ty == types::I64 { 0x7d } else { 0x6b }); // 0 - arg
                    self.get(arg)?;
                    self.constant(ty, 0)?;
                    self.code.push(cmp(IntCC::SignedGreaterThanOrEqual, ty)?);
                    self.code.push(0x1b); // select
                }
                D::Ternary { args, .. } if op == O::Select => {
                    self.get(args[1])?;
                    self.get(args[2])?;
                    self.condition(args[0])?;
                    self.code.push(0x1b);
                }
                _ => {
                    return Err(format!(
                        "unsupported instruction {op}: {}",
                        dfg.display_inst(inst)
                    ));
                }
            }
            if !handled_results {
                if let [v] = results {
                    self.normalize(dfg.value_type(*v))?;
                    self.set(*v)?;
                } else if !results.is_empty() {
                    return Err(format!("multiple results from {op} are unsupported"));
                }
            }
        }
        // If this chunk was split before a __wasm_setjmp, transition to the next chunk.
        if let Some(next_pc) = chunk.next_chunk {
            self.constant(types::I32, i64::from(next_pc))?;
            self.local(0x21, self.pc);
            self.local(0x0c, loop_depth);
        }
        Ok(())
    }
}

/// Classify which stack slots escape or have overlapping/mixed-type accesses
/// (and therefore must live in the per-task linear-memory frame in Bundle mode).
fn classify_escaping_slots(f: &Function, mode: EmitMode) -> HashSet<StackSlot> {
    if !mode.is_full_runtime() {
        return HashSet::new();
    }
    let mut escaping = HashSet::new();
    // Map each SSA value derived from StackAddr -> (slot, const_offset).
    let mut derived: HashMap<Value, Option<(StackSlot, i64)>> = HashMap::new();
    let get_imm = |v: Value| -> Option<i64> {
        let v = f.dfg.resolve_aliases(v);
        let ValueDef::Result(inst, _) = f.dfg.value_def(v) else {
            return None;
        };
        match f.dfg.insts[inst] {
            D::UnaryImm {
                opcode: O::Iconst,
                imm,
            } => Some(imm.bits()),
            _ => None,
        }
    };

    // First pass: propagate stack-derived values.
    for block in f.layout.blocks() {
        for inst in f.layout.block_insts(block) {
            let results = f.dfg.inst_results(inst);
            if results.len() != 1 {
                continue;
            }
            let r = results[0];
            match f.dfg.insts[inst] {
                D::StackAddr {
                    stack_slot, offset, ..
                } => {
                    derived.insert(r, Some((stack_slot, offset.into())));
                }
                D::Binary {
                    opcode: op @ (O::Iadd | O::Isub),
                    args,
                } => {
                    let a0 = f.dfg.resolve_aliases(args[0]);
                    let a1 = f.dfg.resolve_aliases(args[1]);
                    if let (Some(Some((slot, base))), Some(delta)) =
                        (derived.get(&a0).copied(), get_imm(a1))
                    {
                        let next = if op == O::Isub {
                            base.checked_sub(delta)
                        } else {
                            base.checked_add(delta)
                        };
                        if let Some(off) = next {
                            derived.insert(r, Some((slot, off)));
                        } else {
                            escaping.insert(slot);
                        }
                    } else if op == O::Iadd
                        && let (Some(Some((slot, base))), Some(delta)) =
                            (derived.get(&a1).copied(), get_imm(a0))
                    {
                        if let Some(off) = base.checked_add(delta) {
                            derived.insert(r, Some((slot, off)));
                        } else {
                            escaping.insert(slot);
                        }
                    }
                }
                _ => {}
            }
        }
    }

    // Second pass: check every use of a stack-derived value.
    let mut slot_accesses: HashMap<StackSlot, Vec<(u32, Type)>> = HashMap::new();
    for block in f.layout.blocks() {
        for inst in f.layout.block_insts(block) {
            let data = &f.dfg.insts[inst];
            let op = data.opcode();
            let results = f.dfg.inst_results(inst);
            // If this instruction itself produces a derived stack address, its
            // operand isn't escaping here (it will be checked at downstream uses).
            if results.len() == 1 && derived.contains_key(&results[0]) {
                continue;
            }
            match *data {
                D::Load { arg, offset, .. } if op == O::Load => {
                    let a = f.dfg.resolve_aliases(arg);
                    if let Some(Some((slot, base))) = derived.get(&a).copied() {
                        let ty = f.dfg.value_type(results[0]);
                        let total = base.checked_add(offset.into());
                        let size = f.sized_stack_slots[slot].size;
                        if let Some(i) = total.and_then(|x| u32::try_from(x).ok())
                            && i <= size
                            && ty.bytes() <= size - i
                        {
                            slot_accesses.entry(slot).or_default().push((i, ty));
                        } else {
                            escaping.insert(slot);
                        }
                    }
                }
                D::Store { args, offset, .. } if op == O::Store => {
                    let v0 = f.dfg.resolve_aliases(args[0]);
                    if let Some(Some((slot, _))) = derived.get(&v0).copied() {
                        // Storing a stack address into memory makes it escape!
                        escaping.insert(slot);
                    }
                    let a = f.dfg.resolve_aliases(args[1]);
                    if let Some(Some((slot, base))) = derived.get(&a).copied() {
                        let ty = f.dfg.value_type(args[0]);
                        let total = base.checked_add(offset.into());
                        let size = f.sized_stack_slots[slot].size;
                        if let Some(i) = total.and_then(|x| u32::try_from(x).ok())
                            && i <= size
                            && ty.bytes() <= size - i
                        {
                            slot_accesses.entry(slot).or_default().push((i, ty));
                        } else {
                            escaping.insert(slot);
                        }
                    }
                }
                _ => {
                    for &arg in f.dfg.inst_args(inst) {
                        let a = f.dfg.resolve_aliases(arg);
                        if let Some(Some((slot, _))) = derived.get(&a).copied() {
                            escaping.insert(slot);
                        }
                    }
                    // Also check block call arguments (e.g. passing a stack address as a phi).
                    for call in data.branch_destination(&f.dfg.jump_tables, &f.dfg.exception_tables) {
                        for barg in call.args(&f.dfg.value_lists) {
                            if let BlockArg::Value(v) = barg {
                                let a = f.dfg.resolve_aliases(v);
                                if let Some(Some((slot, _))) = derived.get(&a).copied() {
                                    escaping.insert(slot);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Check for overlapping or differently typed accesses on any candidate slot.
    for (slot, accesses) in slot_accesses {
        if escaping.contains(&slot) {
            continue;
        }
        'outer: for i in 0..accesses.len() {
            let (off_a, ty_a) = accesses[i];
            for &(off_b, ty_b) in &accesses[i + 1..] {
                if off_a == off_b && ty_a == ty_b {
                    continue;
                }
                if off_a < off_b + ty_b.bytes() && off_b < off_a + ty_a.bytes() {
                    escaping.insert(slot);
                    break 'outer;
                }
            }
        }
    }
    escaping
}

fn emit(
    f: &Function,
    mode: EmitMode,
    sym_addrs: &HashMap<String, i64>,
    poll: JitPollInfo,
    display_name: &str,
) -> Result<Vec<u8>> {
    let order: Vec<_> = f.layout.blocks().collect();
    if order.is_empty() || f.signature.returns.len() > 1 {
        return Err("empty body or multi-result signature".into());
    }
    let mut signature = vec![1, 0x60]; // standalone signature
    if !mode.is_runtime() {
        for args in [&f.signature.params, &f.signature.returns] {
            unsigned(&mut signature, args.len() as u32);
            for arg in args {
                if arg.purpose != ArgumentPurpose::Normal
                    || matches!(arg.value_type, types::I8 | types::I16)
                {
                    return Err("unsupported ABI parameter or result".into());
                }
                signature.push(valtype(arg.value_type)?);
            }
        }
    }

    let escaping_slots = classify_escaping_slots(f, mode);

    // Split blocks right before any __wasm_setjmp so longjmp can resume right at setjmp.
    let mut chunks: Vec<Chunk> = Vec::new();
    let mut block_chunk: HashMap<Block, u32> = HashMap::new();
    let mut has_setjmp = false;
    for &block in &order {
        let first_pc = chunks.len() as u32;
        block_chunk.insert(block, first_pc);
        let mut cur_insts = Vec::new();
        let mut starts_with_setjmp = false;
        for inst in f.layout.block_insts(block) {
            if mode.is_full_runtime() && is_setjmp_call(f, inst) {
                has_setjmp = true;
                if !cur_insts.is_empty() {
                    let next_pc = (chunks.len() + 1) as u32;
                    chunks.push(Chunk {
                        block,
                        insts: std::mem::take(&mut cur_insts),
                        next_chunk: Some(next_pc),
                        starts_with_setjmp,
                    });
                }
                starts_with_setjmp = true;
            }
            cur_insts.push(inst);
        }
        chunks.push(Chunk {
            block,
            insts: cur_insts,
            next_chunk: None,
            starts_with_setjmp,
        });
    }

    let mut slots = HashMap::new();
    let mut locals = Vec::new();
    let params = f.dfg.block_params(order[0]);
    let abi_params = if mode.is_runtime() {
        if params.len() > GUEST_ARGS
            || params
                .iter()
                .any(|&v| !matches!(f.dfg.value_type(v), types::I64 | types::F64))
        {
            return Err("the runtime export expects up to 16 I64/F64 arguments".into());
        }
        GUEST_ARGS
    } else {
        params.len()
    };
    let mut float_params = Vec::new();
    for (i, &v) in params.iter().enumerate() {
        let local = if mode.is_runtime() && f.dfg.value_type(v) == types::F64 {
            let slot = (abi_params + locals.len()) as u32;
            locals.push(0x7c);
            float_params.push((i as u32, slot));
            slot
        } else {
            i as u32
        };
        slots.insert(v, local);
    }
    for &block in &order {
        let values = f.dfg.block_params(block).iter().chain(
            f.layout
                .block_insts(block)
                .flat_map(|i| f.dfg.inst_results(i)),
        );
        for &v in values {
            if let std::collections::hash_map::Entry::Vacant(slot) = slots.entry(v) {
                slot.insert((abi_params + locals.len()) as u32);
                locals.push(valtype(f.dfg.value_type(v))?);
            }
        }
    }

    let dispatch = chunks.len() > 1
        || has_setjmp
        || f.layout
            .last_inst(order[0])
            .is_some_and(|i| f.dfg.insts[i].opcode().is_branch());

    let mut stack = HashMap::new();
    let mut stack_end = 0u32;
    for (slot, data) in f.sized_stack_slots.iter() {
        if mode.is_full_runtime() && !escaping_slots.contains(&slot) {
            continue;
        }
        let align = 1u32
            .checked_shl(data.align_shift.into())
            .ok_or("stack slot alignment overflow")?;
        stack_end = stack_end
            .checked_add(align - 1)
            .ok_or("stack alignment overflow")?
            & !(align - 1);
        stack.insert(slot, stack_end);
        stack_end = stack_end
            .checked_add(data.size)
            .ok_or("stack size overflow")?;
        if !mode.is_full_runtime() && stack_end > 65536 {
            return Err("standalone stack exceeds one Wasm page".into());
        }
    }
    let aligned_frame_size = (stack_end + 15) & !15;
    let needs_frame = mode.is_full_runtime() && aligned_frame_size > 0;
    let needs_eh = mode.is_full_runtime() && (has_setjmp || needs_frame);

    let pc = (abi_params + locals.len()) as u32;
    if dispatch {
        locals.push(0x7f);
    }

    let mut alloc_extra = |ty: u8| -> u32 {
        let idx = (abi_params + locals.len()) as u32;
        locals.push(ty);
        idx
    };

    let (frame_cell_local, saved_sp_local, frame_base_local) = if needs_frame {
        (
            Some(alloc_extra(0x7e)),
            Some(alloc_extra(0x7e)),
            Some(alloc_extra(0x7e)),
        )
    } else {
        (None, None, None)
    };
    let (setjmp_resume_local, setjmp_result_local) = if has_setjmp {
        (Some(alloc_extra(0x7e)), Some(alloc_extra(0x7e)))
    } else {
        (None, None)
    };
    let (eh_state_local, eh_code_local, exn_local) = if needs_eh {
        (
            Some(alloc_extra(0x7e)),
            Some(alloc_extra(0x7e)),
            Some(alloc_extra(0x69)), // exnref
        )
    } else {
        (None, None, None)
    };

    let mut emitter = Emitter {
        f,
        slots,
        block_chunk,
        pc,
        code: Vec::new(),
        stack,
        escaping_slots,
        uses_memory: false,
        mode,
        sym_addrs,
        poll,
        params: abi_params,
        locals,
        frame_locals: HashMap::new(),
        entry: order[0],
        frame_cell_local,
        saved_sp_local,
        frame_base_local,
        setjmp_resume_local,
        setjmp_result_local,
        call_callee_local: None,
    };

    for (arg, local) in float_params {
        emitter.local(0x20, arg);
        emitter.code.push(0xbf); // f64.reinterpret_i64
        emitter.local(0x21, local);
    }

    // Per-task frame allocation prologue (grows downward, matching MIR).
    if let (Some(cell), Some(saved), Some(base)) =
        (frame_cell_local, saved_sp_local, frame_base_local)
    {
        emitter.local(0x10, mode.frame_cell_import()); // env.__aiwn_frame_cell
        emitter.local(0x22, cell); // local.tee $frame_cell
        emitter.code.extend([0x29, 3, 0]); // i64.load align=3 offset=0
        emitter.local(0x22, saved); // local.tee $saved_sp
        emitter.code.extend([0x50, 0x04, 0x40]); // i64.eqz; if
        emitter.constant(types::I64, WASM_ALLOC_HEAP_START)?;
        emitter.local(0x21, saved);
        emitter.local(0x20, cell);
        emitter.local(0x20, saved);
        emitter.code.extend([0x37, 3, 0]);
        emitter.code.push(0x0b); // end if
        // *frame_cell = $frame_base = $saved_sp - aligned_frame_size
        emitter.local(0x20, cell);
        emitter.local(0x20, saved);
        emitter.constant(types::I64, i64::from(aligned_frame_size))?;
        emitter.code.push(0x7d); // i64.sub
        emitter.local(0x22, base); // local.tee $frame_base
        emitter.code.extend([0x37, 3, 0]); // i64.store
    }

    if needs_eh {
        // Outer reenter loop + catch_ref block + try_table
        emitter.code.extend([0x03, 0x40]); // loop $reenter
        emitter.code.push(0x02); // block (type 4: -> i64, i64, exnref)
        signed(&mut emitter.code, 4);
        emitter.code.extend([0x1f, 0x40, 1, 0x01, 0, 0]); // try_table () catch_ref tag=0 label=0
    }

    if dispatch {
        emitter.code.extend([0x03, 0x40]); // dispatch loop
        for _ in &chunks {
            emitter.code.extend([0x02, 0x40]);
        }
        emitter.local(0x20, pc);
        let n = chunks.len() as u32;
        emitter.local(0x0e, n);
        for i in 0..=n {
            unsigned(&mut emitter.code, i);
        }
        for (i, chunk) in chunks.iter().enumerate() {
            emitter.code.push(0x0b);
            emitter.chunk(chunk, i as u32, n - i as u32 - 1)?;
        }
        emitter.code.push(0x0b); // dispatch loop
        emitter.code.push(0x00); // invalid PC
    } else {
        emitter.chunk(&chunks[0], 0, 0)?;
    }

    if needs_eh {
        let eh_state = eh_state_local.unwrap();
        let eh_code = eh_code_local.unwrap();
        let exn = exn_local.unwrap();
        emitter.code.push(0x0b); // end try_table
        emitter.code.push(0x00); // unreachable (normal path returned)
        emitter.code.push(0x0b); // end catch_ref block

        emitter.local(0x21, exn);
        emitter.local(0x21, eh_code);
        emitter.local(0x21, eh_state);
        // Debugger snapshot ABI: linear memory 0 offsets 8 and 16
        emitter.constant(types::I64, 8)?;
        emitter.local(0x20, eh_state);
        emitter.code.extend([0x37, 3, 0]);
        emitter.constant(types::I64, 16)?;
        emitter.local(0x20, eh_code);
        emitter.code.extend([0x37, 3, 0]);

        if let (Some(resume), Some(result)) = (setjmp_resume_local, setjmp_result_local) {
            emitter.local(0x20, resume);
            emitter.constant(types::I64, 0)?;
            emitter.code.extend([0x52, 0x04, 0x40]); // i64.ne; if
            emitter.local(0x20, eh_state);
            emitter.local(0x20, resume);
            emitter.code.extend([0x51, 0x04, 0x40]); // i64.eq; if
            emitter.constant(types::I64, 1)?;
            emitter.local(0x21, result);
            emitter.local(0x20, eh_code);
            emitter.code.push(0xa7); // i32.wrap_i64
            emitter.local(0x21, pc);
            emitter.constant(types::I64, 0)?;
            emitter.local(0x21, resume);
            emitter.local(0x0c, 2); // br $reenter
            emitter.code.push(0x0b); // end inner if
            emitter.code.push(0x0b); // end outer if
        }

        // Not caught by this frame: restore frame cell and rethrow!
        emitter.emit_frame_restore();
        emitter.local(0x20, exn);
        emitter.code.push(0x0a); // throw_ref
        emitter.code.push(0x0b); // end $reenter loop
        emitter.code.push(0x00); // unreachable
    }

    emitter.code.push(0x0b); // end function

    let mut code = Vec::new();
    // Run-length encode locals of the same type to keep function headers tiny!
    let mut rle: Vec<(u32, u8)> = Vec::new();
    for wasm_type in emitter.locals {
        if let Some(last) = rle.last_mut()
            && last.1 == wasm_type
        {
            last.0 += 1;
        } else {
            rle.push((1, wasm_type));
        }
    }
    unsigned(&mut code, rle.len() as u32);
    for (count, wasm_type) in rle {
        unsigned(&mut code, count);
        code.push(wasm_type);
    }
    code.extend(emitter.code);

    match mode {
        EmitMode::Bundle { .. } => Ok(code),
        EmitMode::WasmJit => Ok(jit_module(&code, display_name)),
        EmitMode::RuntimeSingle => Ok(runtime_module(&code)),
        EmitMode::Standalone => {
            let mut module = b"\0asm\x01\0\0\0".to_vec();
            section(&mut module, 1, &signature);
            section(&mut module, 3, &[1, 0]);
            if emitter.uses_memory {
                section(&mut module, 5, &[1, 1, 1, 1]);
            }
            section(&mut module, 7, &[1, 3, b'r', b'u', b'n', 0, 0]);
            let mut body = vec![1];
            unsigned(&mut body, code.len() as u32);
            body.extend(code);
            section(&mut module, 10, &body);
            Ok(module)
        }
    }
}

fn prepare_and_emit(
    f: &Function,
    isa: &dyn cranelift_codegen::isa::TargetIsa,
    mode: EmitMode,
    sym_addrs: &HashMap<String, i64>,
    poll: JitPollInfo,
    display_name: &str,
) -> Result<Vec<u8>> {
    use cranelift_codegen::Context;
    let mut ctx = Context::for_function(f.clone());
    // HolyC's native ABI mirrors the return bits in a second F64 return
    // register. Strip it so WASM returns the canonical I64 bits only.
    if ctx
        .func
        .signature
        .returns
        .iter()
        .map(|p| p.value_type)
        .collect::<Vec<_>>()
        == [types::I64, types::F64]
    {
        ctx.func.signature.returns.truncate(1);
        let returns: Vec<_> = ctx
            .func
            .layout
            .blocks()
            .filter_map(|b| ctx.func.layout.last_inst(b))
            .filter(|&i| ctx.func.dfg.insts[i].opcode() == O::Return)
            .collect();
        for inst in returns {
            let bits = ctx.func.dfg.inst_args(inst)[0];
            let args = cranelift_codegen::ir::ValueList::from_slice(
                &[bits],
                &mut ctx.func.dfg.value_lists,
            );
            ctx.func.dfg.insts[inst] = D::MultiAry {
                opcode: O::Return,
                args,
            };
        }
    } else if !mode.is_full_runtime() {
        return Err("unrecognized HolyC return ABI".into());
    }
    ctx.optimize(isa, &mut Default::default())
        .map_err(|err| err.to_string())?;
    if std::env::var_os("AIWN_CL_DUMP").is_some() {
        eprintln!("Cranelift WASM optimized CLIF:\n{}", ctx.func.display());
    }
    emit(&ctx.func, mode, sym_addrs, poll, display_name)
}

pub(super) fn export(
    f: &Function,
    isa: &dyn cranelift_codegen::isa::TargetIsa,
    runtime: bool,
) -> Result<Vec<u8>> {
    let mode = if runtime {
        EmitMode::RuntimeSingle
    } else {
        EmitMode::Standalone
    };
    prepare_and_emit(f, isa, mode, &HashMap::new(), JitPollInfo::default(), "")
}

/// Package a single JIT-compiled function for the live Aiwnios wasm64 browser runtime.
fn jit_module(body: &[u8], display_name: &str) -> Vec<u8> {
    let mut module = b"\0asm\x01\0\0\0".to_vec();

    // Section 1: Types (7 types, matching MIR_wasm_emit with runtime_stack)
    let mut types = vec![7];
    // 0: () -> () [patch start fn]
    types.extend([0x60, 0, 0]);
    // 1: (i64 x 16) -> i64 [generated fn]
    types.extend([0x60, GUEST_ARGS as u8]);
    types.extend([0x7e; GUEST_ARGS]);
    types.extend([1, 0x7e]);
    // 2: (i64 x 4) -> i64
    types.extend([0x60, 4, 0x7e, 0x7e, 0x7e, 0x7e, 1, 0x7e]);
    // 3: (i64, i64) -> () [tag]
    types.extend([0x60, 2, 0x7e, 0x7e, 0]);
    // 4: () -> (i64, i64, exnref) [catch_ref target]
    types.extend([0x60, 0, 3, 0x7e, 0x7e, 0x69]);
    // 5: (i64 x 18) -> i64 [__aiwn_ffi, __aiwn_ffi_suspend, __aiwn_jit_call]
    types.extend([0x60, (GUEST_ARGS + 2) as u8]);
    types.extend([0x7e; GUEST_ARGS + 2]);
    types.extend([1, 0x7e]);
    // 6: () -> i64 [__aiwn_frame_cell]
    types.extend([0x60, 0, 1, 0x7e]);
    section(&mut module, 1, &types);

    // Section 2: Imports (11 imports, matching runtime_glue.js aiwnLateLink)
    let mut imp = Vec::new();
    unsigned(&mut imp, 11);
    import(&mut imp, "__aiwn_ffi", &[0x00, 5]);
    import(&mut imp, "__aiwn_ffi_suspend", &[0x00, 5]);
    import(&mut imp, "__aiwn_frame_cell", &[0x00, 6]);
    import(&mut imp, "__aiwn_jit_call", &[0x00, 5]);
    let mut mem = vec![0x02, 0x07, 1]; // memory64, shared, min 1
    unsigned(&mut mem, 131072); // max 8 GiB
    import(&mut imp, "memory", &mem);
    import(&mut imp, "__aiwn_scratch", &[0x02, 0x01, 1, 1]);
    import(&mut imp, "__indirect_function_table", &[0x01, 0x70, 0x04, 1]);
    import(&mut imp, "__aiwn_table_index", &[0x03, 0x7f, 0x00]);
    import(&mut imp, "__stack_pointer", &[0x03, 0x7e, 0x01]);
    import(&mut imp, "__aiwn_resume_state", &[0x03, 0x7e, 0x01]);
    import(&mut imp, "__aiwn_exn_tag", &[0x04, 0x00, 3]);
    section(&mut module, 2, &imp);

    // Section 3: Functions (func 4 = type 1 generated fn, func 5 = type 0 patch fn)
    section(&mut module, 3, &[2, 1, 0]);
    // Section 13: Tag (0 defined tags — tag 0 is imported)
    section(&mut module, 13, &[0]);
    // Section 6: Globals (global 3: mutable i64 __aiwn_bundle_end = 0)
    section(&mut module, 6, &[1, 0x7e, 0x01, 0x42, 0, 0x0b]);
    // Section 7: Exports
    let mut exports = vec![2];
    name(&mut exports, if display_name.is_empty() { "CraneliftJIT" } else { display_name });
    exports.extend([0, 4]);
    name(&mut exports, "__aiwn_bundle_end");
    exports.extend([3, 3]);
    section(&mut module, 7, &exports);
    // Section 8: Start (func 5 installs func 4 into table 0 at __aiwn_table_index)
    section(&mut module, 8, &[5]);
    // Section 9: Passive funcref element [func 4]
    section(&mut module, 9, &[1, 1, 0, 1, 4]);

    let patch = [
        1, 1, 0x7e, // local 0: index (i64)
        0x23, 0, 0xad, 0x22, 0, // index = (i64)global0
        0xfc, 16, 0, 0x5a, // index >= table.size (unsigned)
        0x04, 0x40, // if
        0xd0, 0x70, // ref.null func
        0x20, 0, 0x42, 1, 0x7c, // index + 1
        0xfc, 16, 0, 0x7d, // subtract table.size
        0xfc, 15, 0, 0x1a, // table.grow; drop previous size
        0x0b, // end if
        0x20, 0, 0x41, 0, 0x41, 1, // table64 dst, i32 segment offset, i32 count
        0xfc, 12, 0, 0, // table.init elem 0, table 0
        0x41, 0, 0x23, 0, // scratch address 0, imported index
        0x36, 0x42, 1, 0, // i32.store memory 1, align 2, offset 0
        0x0b,
    ];
    let mut code = vec![2];
    unsigned(&mut code, body.len() as u32);
    code.extend_from_slice(body);
    unsigned(&mut code, patch.len() as u32);
    code.extend(patch);
    section(&mut module, 10, &code);

    // Custom "name" section for CallerRep / Uf
    if !display_name.is_empty() {
        let mut name_sec = Vec::new();
        name(&mut name_sec, "name");
        let mut fn_sub = Vec::new();
        unsigned(&mut fn_sub, 1);
        unsigned(&mut fn_sub, 4);
        name(&mut fn_sub, display_name);
        name_sec.push(1);
        unsigned(&mut name_sec, fn_sub.len() as u32);
        name_sec.extend_from_slice(&fn_sub);
        section(&mut module, 0, &name_sec);
    }
    module
}

/// Package the guest body for the real Aiwnios late linker (single-function test mode).
fn runtime_module(body: &[u8]) -> Vec<u8> {
    let mut module = b"\0asm\x01\0\0\0".to_vec();
    let mut types = vec![3, 0x60, GUEST_ARGS as u8];
    types.extend([0x7e; GUEST_ARGS]);
    types.extend([1, 0x7e, 0x60, 0, 0, 0x60, (GUEST_ARGS + 2) as u8]);
    types.extend([0x7e; GUEST_ARGS + 2]);
    types.extend([1, 0x7e]);
    section(&mut module, 1, &types);

    let mut imports = vec![6];
    import(&mut imports, "__aiwn_jit_call", &[0, 2]);
    import(&mut imports, "__aiwn_ffi_suspend", &[0, 2]);
    let mut memory = vec![2, 7, 1]; // memory64, shared, min one page
    unsigned(&mut memory, 131072); // max 8 GiB
    import(&mut imports, "memory", &memory);
    import(&mut imports, "__aiwn_scratch", &[2, 1, 1, 1]);
    import(&mut imports, "__indirect_function_table", &[1, 0x70, 4, 1]);
    import(&mut imports, "__aiwn_table_index", &[3, 0x7f, 0]);
    section(&mut module, 2, &imports);
    section(&mut module, 3, &[2, 0, 1]);
    section(&mut module, 6, &[1, 0x7e, 1, 0x42, 0, 0x0b]); // mutable bundle end

    let mut exports = vec![2];
    name(&mut exports, "CraneliftJIT");
    exports.extend([0, 2]);
    name(&mut exports, "__aiwn_bundle_end");
    exports.extend([3, 1]); // imported table index is global 0
    section(&mut module, 7, &exports);
    section(&mut module, 8, &[3]); // start: install function
    section(&mut module, 9, &[1, 1, 0, 1, 2]); // passive funcref element [function 2]

    let patch = [
        1, 1, 0x7e, // local 0: index (i64)
        0x23, 0, 0xad, 0x22, 0, // index = (i64)global0
        0xfc, 16, 0, 0x5a, // index >= table.size (unsigned)
        0x04, 0x40, // if
        0xd0, 0x70, // ref.null func
        0x20, 0, 0x42, 1, 0x7c, // index + 1
        0xfc, 16, 0, 0x7d, // subtract table.size
        0xfc, 15, 0, 0x1a, // table.grow; drop previous size
        0x0b, // end if
        0x20, 0, 0x41, 0, 0x41, 1, // table64 dst, i32 segment offset, i32 count
        0xfc, 12, 0, 0, // table.init elem 0, table 0
        0x41, 0, 0x23, 0, // scratch address 0, imported index
        0x36, 0x42, 1, 0, // i32.store memory 1, align 2, offset 0
        0x0b,
    ];
    let mut code = vec![2];
    unsigned(&mut code, body.len() as u32);
    code.extend_from_slice(body);
    unsigned(&mut code, patch.len() as u32);
    code.extend(patch);
    section(&mut module, 10, &code);
    module
}

// =============================================================================
// Single-module AOT bundle state & C-ABI hooks (`--features wasm-hcrt`)
// =============================================================================

#[cfg(feature = "wasm-hcrt")]
unsafe extern "C" {
    fn AiwnWasmDataBase() -> *mut c_void;
    fn AiwnWasmDataUsed() -> usize;
    fn AiwnWasmDataMark();
    fn AiwnWasmDataStart() -> usize;
    fn AiwnWasmDataAlloc(n: usize) -> *mut c_void;
}

#[cfg(feature = "wasm-hcrt")]
struct BundleState {
    active: bool,
    bodies: Vec<Vec<u8>>,
    body_names: Vec<String>,
    funcs: Vec<(CString, u64)>,
    slots: Vec<(CString, *mut c_void)>,
    finished: Vec<u8>,
}

#[cfg(feature = "wasm-hcrt")]
unsafe impl Send for BundleState {}

#[cfg(feature = "wasm-hcrt")]
impl BundleState {
    const fn new() -> Self {
        Self {
            active: false,
            bodies: Vec::new(),
            body_names: Vec::new(),
            funcs: Vec::new(),
            slots: Vec::new(),
            finished: Vec::new(),
        }
    }
}

#[cfg(feature = "wasm-hcrt")]
static BUNDLE: Mutex<BundleState> = Mutex::new(BundleState::new());

pub(super) fn aot_bundle_active() -> bool {
    #[cfg(feature = "wasm-hcrt")]
    {
        BUNDLE.lock().unwrap().active
    }
    #[cfg(not(feature = "wasm-hcrt"))]
    {
        false
    }
}

#[cfg(feature = "wasm-hcrt")]
fn assemble_bundle_module(
    bodies: &[Vec<u8>],
    body_names: &[String],
    data_base: u64,
    data: &[u8],
) -> Vec<u8> {
    let nfuncs = bodies.len() as u32;
    let mut out = b"\0asm\x01\0\0\0".to_vec();

    // Section 1: Types (9 types, matching MIR_wasm_bundle_finish)
    let mut types = vec![9];
    // 0: () -> ()
    types.extend([0x60, 0, 0]);
    // 1: (i64 x 16) -> i64
    types.extend([0x60, GUEST_ARGS as u8]);
    types.extend([0x7e; GUEST_ARGS]);
    types.extend([1, 0x7e]);
    // 2: (i64 x 4) -> i64
    types.extend([0x60, 4, 0x7e, 0x7e, 0x7e, 0x7e, 1, 0x7e]);
    // 3: (i64, i64) -> () [tag]
    types.extend([0x60, 2, 0x7e, 0x7e, 0]);
    // 4: () -> (i64, i64, exnref) [catch_ref target]
    types.extend([0x60, 0, 3, 0x7e, 0x7e, 0x69]);
    // 5: (i64 x 18) -> i64 [__aiwn_ffi, __aiwn_jit_call]
    types.extend([0x60, (GUEST_ARGS + 2) as u8]);
    types.extend([0x7e; GUEST_ARGS + 2]);
    types.extend([1, 0x7e]);
    // 6: (i64, i64) -> i64 [__aiwn_yield]
    types.extend([0x60, 2, 0x7e, 0x7e, 1, 0x7e]);
    // 7: () -> i64 [__aiwn_frame_cell]
    types.extend([0x60, 0, 1, 0x7e]);
    // 8: (i64) -> i64 [__aiwn_task_switch]
    types.extend([0x60, 1, 0x7e, 1, 0x7e]);
    section(&mut out, 1, &types);

    // Section 2: Imports (13 imports, matching runtime_glue.js & MIR bundle)
    let mut imp = Vec::new();
    unsigned(&mut imp, 13);
    import(&mut imp, "__aiwn_ffi", &[0x00, 5]);
    import(&mut imp, "__aiwn_yield", &[0x00, 6]);
    import(&mut imp, "__aiwn_task_switch", &[0x00, 8]);
    import(&mut imp, "__aiwn_frame_cell", &[0x00, 7]);
    import(&mut imp, "__aiwn_jit_call", &[0x00, 5]);
    let mut mem = vec![0x02, 0x07, 1]; // memory64, shared, min 1
    unsigned(&mut mem, 131072); // max 8 GiB
    import(&mut imp, "memory", &mem);
    import(&mut imp, "__aiwn_scratch", &[0x02, 0x01, 1, 1]);
    import(&mut imp, "__indirect_function_table", &[0x01, 0x70, 0x04, 1]);
    import(&mut imp, "__aiwn_table_index", &[0x03, 0x7f, 0x00]);
    import(&mut imp, "__stack_pointer", &[0x03, 0x7e, 0x01]);
    import(&mut imp, "__aiwn_resume_state", &[0x03, 0x7e, 0x01]);
    import(&mut imp, "__aiwn_exn_tag", &[0x04, 0x00, 3]);
    import(&mut imp, "__aiwn_yield_index", &[0x03, 0x7e, 0x00]);
    section(&mut out, 2, &imp);

    // Section 3: Functions (all type 1)
    let mut fns = Vec::new();
    unsigned(&mut fns, nfuncs);
    fns.extend(std::iter::repeat_n(1, nfuncs as usize));
    section(&mut out, 3, &fns);

    // Section 13: Tag (0 defined tags — tag 0 is imported)
    section(&mut out, 13, &[0]);

    // Section 6: Globals (global 4: mutable i64 __aiwn_bundle_end = 0)
    section(&mut out, 6, &[1, 0x7e, 0x01, 0x42, 0, 0x0b]);

    // Section 7: Exports (__aiwn_bundle_end -> global 4)
    let mut exp = vec![1];
    name(&mut exp, "__aiwn_bundle_end");
    exp.extend([0x03, 4]);
    section(&mut out, 7, &exp);

    // Section 9: Active element segment installing functions 5..5+N at BUNDLE_BASE
    let mut elem = Vec::new();
    unsigned(&mut elem, 1);
    unsigned(&mut elem, 0); // active, table 0
    elem.push(0x42); // i64.const
    signed(&mut elem, BUNDLE_BASE);
    elem.push(0x0b); // end
    unsigned(&mut elem, nfuncs);
    for i in 0..nfuncs {
        unsigned(&mut elem, 5 + i);
    }
    section(&mut out, 9, &elem);

    // Section 10: Code
    let mut code = Vec::new();
    unsigned(&mut code, nfuncs);
    for body in bodies {
        unsigned(&mut code, body.len() as u32);
        code.extend_from_slice(body);
    }
    section(&mut out, 10, &code);

    // Section 11: Active data segment at data_base
    let mut data_sec = Vec::new();
    if !data.is_empty() {
        unsigned(&mut data_sec, 1);
        unsigned(&mut data_sec, 0); // active, memory 0
        data_sec.push(0x42); // i64.const
        signed(&mut data_sec, data_base as i64);
        data_sec.push(0x0b); // end
        unsigned(&mut data_sec, data.len() as u32);
        data_sec.extend_from_slice(data);
    } else {
        unsigned(&mut data_sec, 0);
    }
    section(&mut out, 11, &data_sec);

    // Section 0: Custom "name" section (module name + function names for CallerRep/Uf)
    let mut name_sec = Vec::new();
    name(&mut name_sec, "name");
    // Subsection 0: module name
    let mut mod_sub = Vec::new();
    name(&mut mod_sub, "AIWNIOS-HCRT");
    name_sec.push(0);
    unsigned(&mut name_sec, mod_sub.len() as u32);
    name_sec.extend_from_slice(&mod_sub);
    // Subsection 1: function names
    let mut fn_sub = Vec::new();
    unsigned(&mut fn_sub, nfuncs);
    for (i, fname) in body_names.iter().enumerate() {
        unsigned(&mut fn_sub, 5 + i as u32);
        name(&mut fn_sub, fname);
    }
    name_sec.push(1);
    unsigned(&mut name_sec, fn_sub.len() as u32);
    name_sec.extend_from_slice(&fn_sub);
    section(&mut out, 0, &name_sec);

    out
}

#[cfg(feature = "wasm-hcrt")]
pub(super) unsafe fn compile_aot_bundle_func(
    f: &Function,
    isa: &dyn cranelift_codegen::isa::TargetIsa,
    be: &super::Backend,
    display_name: &str,
    aot_fun_name: *const c_char,
    res_sz: *mut i64,
) -> Result<*mut c_void> {
    let data = &be.data;
    let data_by_name = &be.data_by_name;
    let wasm_short_slots = &be.wasm_short_slots;
    let jmp_tables = &be.jmp_tables;
    // 1. Lay out and allocate all function data items in the stable WASM AOT arena.
    let mut offsets = Vec::with_capacity(data.len());
    let mut cur = 0usize;
    for d in data {
        let a = d.align.max(1);
        cur = (cur + a - 1) & !(a - 1);
        offsets.push(cur);
        cur += d.bytes.len();
    }
    let total_data = (cur + 15) & !15;
    let wasm_data = if total_data > 0 {
        let p = unsafe { AiwnWasmDataAlloc(total_data) } as *mut u8;
        if p.is_null() {
            return Err("AiwnWasmDataAlloc failed".into());
        }
        for (i, d) in data.iter().enumerate() {
            if !d.bytes.is_empty() {
                unsafe {
                    std::ptr::copy_nonoverlapping(d.bytes.as_ptr(), p.add(offsets[i]), d.bytes.len());
                }
            }
        }
        p
    } else {
        std::ptr::null_mut()
    };

    // 2. Build symbol -> absolute i64 address map for SymbolValue lowering.
    let mut sym_addrs = HashMap::with_capacity(data_by_name.len());
    if !wasm_data.is_null() {
        for (k, &idx) in data_by_name {
            let addr = unsafe { wasm_data.add(offsets[idx]) } as usize as i64;
            sym_addrs.insert(k.to_string(), addr);
        }
    }

    // 3. Finalize reloc slots, short-addr slots, and jump tables.
    {
        let mut st = BUNDLE.lock().unwrap();
        if !wasm_data.is_null() {
            for (i, d) in data.iter().enumerate() {
                if let Some(m) = d.misc {
                    let slot_ptr = unsafe { wasm_data.add(offsets[i]) } as *mut c_void;
                    unsafe { super::CL_FinalizeRelocEx(m, slot_ptr, 0) };
                    let nm = unsafe { super::CL_RelocName(m) };
                    let cstr = if nm.is_null() {
                        CString::new("").unwrap()
                    } else {
                        unsafe { std::ffi::CStr::from_ptr(nm) }.to_owned()
                    };
                    st.slots.push((cstr, slot_ptr));
                }
            }
            for &(idx, m) in wasm_short_slots {
                let slot_ptr = unsafe { wasm_data.add(offsets[idx]) } as *mut c_void;
                unsafe { super::CL_FinalizeShortReloc(m, slot_ptr) };
                let nm = unsafe { super::CL_RelocName(m) };
                let cstr = if nm.is_null() {
                    CString::new("").unwrap()
                } else {
                    unsafe { std::ffi::CStr::from_ptr(nm) }.to_owned()
                };
                st.slots.push((cstr, slot_ptr));
            }
            for (m, tname, _cnt) in jmp_tables {
                let idx = *data_by_name.get(tname).unwrap();
                let addr = unsafe { wasm_data.add(offsets[idx]) } as *mut c_void;
                unsafe { super::CL_FinalizeJmpTab(*m, addr) };
            }
        }
    }

    // 4. Reserve ordinal & emit WASM function body.
    let ordinal = {
        let st = BUNDLE.lock().unwrap();
        st.bodies.len() as u64
    };
    let table_index = (BUNDLE_BASE as u64) + ordinal;
    let body = prepare_and_emit(
        f,
        isa,
        EmitMode::Bundle { self_index: table_index },
        &sym_addrs,
        JitPollInfo::default(),
        display_name,
    )
    .map_err(|e| format!("Cranelift WASM bundle emit failed in '{display_name}': {e}"))?;

    // 5. Commit body and record exported AOT function name -> table index.
    {
        let mut st = BUNDLE.lock().unwrap();
        st.bodies.push(body);
        st.body_names.push(display_name.to_string());
        if !aot_fun_name.is_null() {
            let cs = unsafe { std::ffi::CStr::from_ptr(aot_fun_name) };
            if !cs.to_bytes().is_empty() {
                if let Some(entry) = st.funcs.iter_mut().find(|(n, _)| n.as_c_str() == cs) {
                    entry.1 = table_index;
                } else {
                    st.funcs.push((cs.to_owned(), table_index));
                }
            }
        }
    }

    if !res_sz.is_null() {
        unsafe { *res_sz = 0 };
    }
    Ok(table_index as usize as *mut c_void)
}

#[cfg(not(feature = "wasm-hcrt"))]
pub(super) unsafe fn compile_aot_bundle_func(
    _f: &Function,
    _isa: &dyn cranelift_codegen::isa::TargetIsa,
    _be: &super::Backend,
    _display_name: &str,
    _aot_fun_name: *const c_char,
    _res_sz: *mut i64,
) -> Result<*mut c_void> {
    Err("wasm-hcrt feature not enabled".into())
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotBundleBegin() {
    let mut st = BUNDLE.lock().unwrap();
    st.active = true;
    st.bodies.clear();
    st.body_names.clear();
    st.funcs.clear();
    st.finished.clear();
    unsafe { AiwnWasmDataMark() };
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotBundleActive() -> i32 {
    if BUNDLE.lock().unwrap().active { 1 } else { 0 }
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotBundleBase() -> u64 {
    BUNDLE_BASE as u64
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotFuncAdd(name: *const c_char, index: u64) {
    if name.is_null() {
        return;
    }
    let cs = unsafe { std::ffi::CStr::from_ptr(name) };
    if cs.to_bytes().is_empty() {
        return;
    }
    let mut st = BUNDLE.lock().unwrap();
    if let Some(entry) = st.funcs.iter_mut().find(|(n, _)| n.as_c_str() == cs) {
        entry.1 = index;
    } else {
        st.funcs.push((cs.to_owned(), index));
    }
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotFuncCount() -> i32 {
    BUNDLE.lock().unwrap().funcs.len() as i32
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotFuncName(k: i32) -> *const c_char {
    let st = BUNDLE.lock().unwrap();
    if k >= 0 && (k as usize) < st.funcs.len() {
        st.funcs[k as usize].0.as_ptr()
    } else {
        c"".as_ptr()
    }
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotFuncIndex(k: i32) -> u64 {
    let st = BUNDLE.lock().unwrap();
    if k >= 0 && (k as usize) < st.funcs.len() {
        st.funcs[k as usize].1
    } else {
        0
    }
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotBundleFinish(len: *mut usize, nfuncs: *mut i32) -> *mut u8 {
    let mut st = BUNDLE.lock().unwrap();
    st.active = false;
    let count = st.bodies.len() as i32;
    let data_base = unsafe { AiwnWasmDataBase() as usize + AiwnWasmDataStart() } as u64;
    let data_len = unsafe { AiwnWasmDataUsed() - AiwnWasmDataStart() };
    let data_slice = if data_len > 0 {
        unsafe { std::slice::from_raw_parts(data_base as usize as *const u8, data_len) }
    } else {
        &[]
    };
    st.finished = assemble_bundle_module(&st.bodies, &st.body_names, data_base, data_slice);
    if !len.is_null() {
        unsafe { *len = st.finished.len() };
    }
    if !nfuncs.is_null() {
        unsafe { *nfuncs = count };
    }
    st.finished.as_mut_ptr()
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotSlotReset() {
    BUNDLE.lock().unwrap().slots.clear();
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotSlotCount() -> i32 {
    BUNDLE.lock().unwrap().slots.len() as i32
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotSlotName(k: i32) -> *const c_char {
    let st = BUNDLE.lock().unwrap();
    if k >= 0 && (k as usize) < st.slots.len() {
        st.slots[k as usize].0.as_ptr()
    } else {
        c"".as_ptr()
    }
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_AotSlotAddress(k: i32) -> *mut c_void {
    let st = BUNDLE.lock().unwrap();
    if k >= 0 && (k as usize) < st.slots.len() {
        st.slots[k as usize].1
    } else {
        std::ptr::null_mut()
    }
}

#[cfg(target_family = "wasm")]
unsafe extern "C" {
    fn AiwnWasmLateLink() -> i32;
    fn AiwnWasmPollFlagAddr() -> i64;
}

#[cfg(target_family = "wasm")]
static PENDING_WASM: Mutex<Vec<u8>> = Mutex::new(Vec::new());

#[cfg(target_family = "wasm")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn MIR_wasm_pending(len: *mut usize) -> *mut u8 {
    let mut v = PENDING_WASM.lock().unwrap();
    if !len.is_null() {
        unsafe { *len = v.len() };
    }
    v.as_mut_ptr()
}

#[cfg(target_family = "wasm")]
pub(super) unsafe fn compile_wasm_jit_func(
    f: &Function,
    isa: &dyn cranelift_codegen::isa::TargetIsa,
    be: &super::Backend,
    display_name: &str,
    res_sz: *mut i64,
) -> Result<*mut c_void> {
    let data = &be.data;
    let data_by_name = &be.data_by_name;
    let jmp_tables = &be.jmp_tables;
    let mut offsets = Vec::with_capacity(data.len());
    let mut cur = 0usize;
    for d in data {
        let a = d.align.max(1);
        cur = (cur + a - 1) & !(a - 1);
        offsets.push(cur);
        cur += d.bytes.len();
    }
    let total_data = (cur + 15) & !15;
    let wasm_data = if total_data > 0 {
        let layout = std::alloc::Layout::from_size_align(total_data, 16)
            .map_err(|_| "invalid data layout")?;
        let p = unsafe { std::alloc::alloc_zeroed(layout) };
        if p.is_null() {
            return Err("out of memory for WASM JIT data blob".into());
        }
        for (i, d) in data.iter().enumerate() {
            if !d.bytes.is_empty() {
                unsafe {
                    std::ptr::copy_nonoverlapping(
                        d.bytes.as_ptr(),
                        p.add(offsets[i]),
                        d.bytes.len(),
                    );
                }
            }
        }
        p
    } else {
        std::ptr::null_mut()
    };

    let mut sym_addrs = HashMap::with_capacity(data_by_name.len());
    if !wasm_data.is_null() {
        for (k, &idx) in data_by_name {
            let addr = unsafe { wasm_data.add(offsets[idx]) } as usize as i64;
            sym_addrs.insert(k.to_string(), addr);
        }
        for (i, d) in data.iter().enumerate() {
            if let Some(m) = d.misc {
                let slot_ptr = unsafe { wasm_data.add(offsets[i]) } as *mut c_void;
                unsafe { super::CL_FinalizeRelocEx(m, slot_ptr, 0) };
            }
        }
        for (m, tname, _cnt) in jmp_tables {
            let idx = *data_by_name.get(tname).unwrap();
            let addr = unsafe { wasm_data.add(offsets[idx]) } as *mut c_void;
            unsafe { super::CL_FinalizeJmpTab(*m, addr) };
        }
    }

    let sym = |n: &std::ffi::CStr| -> i64 {
        unsafe { super::CL_SymValByName(n.as_ptr()) as usize as i64 }
    };
    let poll = JitPollInfo {
        poll_flag: unsafe { AiwnWasmPollFlagAddr() },
        break_check: sym(c"AiwnWasmBreakCheck"),
        yield_fn: sym(c"Yield"),
        wasm_yield: sym(c"AiwnWasmYield"),
        prof_start: sym(c"AiwnWasmProfStart"),
        prof_stop: sym(c"AiwnWasmProfStop"),
    };

    let module_bytes = prepare_and_emit(f, isa, EmitMode::WasmJit, &sym_addrs, poll, display_name)
        .map_err(|e| format!("Cranelift WASM JIT emit failed in '{display_name}': {e}"))?;
    let module_len = module_bytes.len();
    {
        let mut pending = PENDING_WASM.lock().unwrap();
        *pending = module_bytes;
    }
    let idx = unsafe { AiwnWasmLateLink() };
    if idx <= 0 {
        return Err(format!("AiwnWasmLateLink failed for '{display_name}'"));
    }
    if !res_sz.is_null() {
        unsafe { *res_sz = module_len as i64 };
    }
    Ok(idx as usize as *mut c_void)
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn AiwnWasmLastModuleBytes() -> *mut u8 {
    #[cfg(target_family = "wasm")]
    {
        PENDING_WASM.lock().unwrap().as_mut_ptr()
    }
    #[cfg(not(target_family = "wasm"))]
    {
        std::ptr::null_mut()
    }
}

#[cfg(feature = "wasm-hcrt")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn AiwnWasmLastModuleLen() -> usize {
    #[cfg(target_family = "wasm")]
    {
        PENDING_WASM.lock().unwrap().len()
    }
    #[cfg(not(target_family = "wasm"))]
    {
        0
    }
}

#[cfg(test)]
mod tests {
    use super::export;
    use cranelift_codegen::ir::condcodes::{FloatCC, IntCC};
    use cranelift_codegen::ir::{
        AbiParam, Function, InstBuilder, MemFlagsData, Signature, StackSlotData, StackSlotKind,
        types,
    };
    use cranelift_codegen::isa::CallConv;
    use cranelift_codegen::settings::{self, Configurable};
    use cranelift_frontend::{FunctionBuilder, FunctionBuilderContext};

    fn test_isa() -> std::sync::Arc<dyn cranelift_codegen::isa::TargetIsa> {
        let mut fb = settings::builder();
        fb.set("opt_level", "none").unwrap();
        cranelift_codegen::isa::lookup_by_name("x86_64")
            .unwrap()
            .finish(settings::Flags::new(fb))
            .unwrap()
    }

    #[test]
    fn wasm_export_int_f64_control_flow_and_stack() {
        let isa = test_isa();
        let mut sig = Signature::new(CallConv::SystemV);
        sig.params.push(AbiParam::new(types::I64));
        sig.params.push(AbiParam::new(types::I64));
        sig.returns.push(AbiParam::new(types::I64));
        sig.returns.push(AbiParam::new(types::F64));

        let mut func = Function::with_name_signature(
            cranelift_codegen::ir::UserFuncName::testcase("test_wasm_fn"),
            sig,
        );
        let mut fbctx = FunctionBuilderContext::new();
        {
            let mut b = FunctionBuilder::new(&mut func, &mut fbctx);
            let entry = b.create_block();
            let then_b = b.create_block();
            let else_b = b.create_block();
            let merge = b.create_block();
            b.append_block_params_for_function_params(entry);
            b.append_block_param(merge, types::I64);
            b.switch_to_block(entry);
            b.seal_block(entry);

            let a = b.block_params(entry)[0];
            let c = b.block_params(entry)[1];
            let slot = b.create_sized_stack_slot(StackSlotData::new(
                StackSlotKind::ExplicitSlot,
                8,
                3,
            ));
            let addr = b.ins().stack_addr(types::I64, slot, 0);
            b.ins().store(MemFlagsData::new(), a, addr, 0);
            let loaded = b.ins().load(types::I64, MemFlagsData::new(), addr, 0);
            let cond = b.ins().icmp(IntCC::SignedGreaterThan, loaded, c);
            b.ins().brif(cond, then_b, &[], else_b, &[]);

            b.switch_to_block(then_b);
            b.seal_block(then_b);
            let fa = b.ins().fcvt_from_sint(types::F64, loaded);
            let fc = b.ins().fcvt_from_sint(types::F64, c);
            let fsum = b.ins().fadd(fa, fc);
            let _fcmp = b.ins().fcmp(FloatCC::GreaterThan, fsum, fa);
            let bits = b.ins().bitcast(types::I64, MemFlagsData::new(), fsum);
            b.ins().jump(merge, &[bits.into()]);

            b.switch_to_block(else_b);
            b.seal_block(else_b);
            let sum = b.ins().iadd(loaded, c);
            b.ins().jump(merge, &[sum.into()]);

            b.switch_to_block(merge);
            b.seal_block(merge);
            let res = b.block_params(merge)[0];
            let fzero = b.ins().f64const(0.0);
            b.ins().return_(&[res, fzero]);
            b.finalize(isa.frontend_config());
        }

        let standalone = export(&func, &*isa, false).expect("standalone wasm export");
        assert!(standalone.starts_with(b"\0asm\x01\x00\x00\x00"));
        assert!(standalone.len() > 32);

        let runtime = export(&func, &*isa, true).expect("runtime wasm export");
        assert!(runtime.starts_with(b"\0asm\x01\x00\x00\x00"));
        assert!(runtime.len() > 32);
    }

    #[test]
    fn wasm_export_all_alu_bitwise_narrow_mem_f64_and_select() {
        let isa = test_isa();
        let mut sig = Signature::new(CallConv::SystemV);
        sig.params.push(AbiParam::new(types::I64));
        sig.params.push(AbiParam::new(types::I64));
        sig.returns.push(AbiParam::new(types::I64));
        sig.returns.push(AbiParam::new(types::F64));

        let mut func = Function::with_name_signature(
            cranelift_codegen::ir::UserFuncName::testcase("test_alu"),
            sig,
        );
        let mut fbctx = FunctionBuilderContext::new();
        {
            let mut b = FunctionBuilder::new(&mut func, &mut fbctx);
            let entry = b.create_block();
            b.append_block_params_for_function_params(entry);
            b.switch_to_block(entry);
            b.seal_block(entry);

            let a = b.block_params(entry)[0];
            let c = b.block_params(entry)[1];
            let one = b.ins().iconst(types::I64, 1);
            let nonzero = b.ins().bor(c, one);

            // Integer ALU, bitwise, shifts, div/rem, unary.
            let mut acc = b.ins().iadd(a, c);
            acc = b.ins().isub(acc, c);
            acc = b.ins().imul(acc, nonzero);
            acc = b.ins().sdiv(acc, nonzero);
            acc = b.ins().udiv(acc, nonzero);
            acc = b.ins().srem(acc, nonzero);
            acc = b.ins().urem(acc, nonzero);
            acc = b.ins().band(acc, a);
            acc = b.ins().bor(acc, c);
            acc = b.ins().bxor(acc, one);
            acc = b.ins().bnot(acc);
            acc = b.ins().ineg(acc);
            acc = b.ins().ishl(acc, one);
            acc = b.ins().ushr(acc, one);
            acc = b.ins().sshr(acc, one);
            acc = b.ins().clz(acc);
            acc = b.ins().ctz(acc);
            acc = b.ins().popcnt(acc);

            // Narrow loads/stores + sextend/uextend/ireduce.
            let slot = b.create_sized_stack_slot(StackSlotData::new(
                StackSlotKind::ExplicitSlot,
                16,
                3,
            ));
            let ptr = b.ins().stack_addr(types::I64, slot, 0);
            let v8 = b.ins().ireduce(types::I8, acc);
            let v16 = b.ins().ireduce(types::I16, acc);
            let v32 = b.ins().ireduce(types::I32, acc);
            b.ins().store(MemFlagsData::new(), v8, ptr, 0);
            b.ins().store(MemFlagsData::new(), v16, ptr, 2);
            b.ins().store(MemFlagsData::new(), v32, ptr, 4);
            let l8s = b.ins().load(types::I8, MemFlagsData::new(), ptr, 0);
            let l16u = b.ins().load(types::I16, MemFlagsData::new(), ptr, 2);
            let l32s = b.ins().load(types::I32, MemFlagsData::new(), ptr, 4);
            let e1 = b.ins().sextend(types::I64, l8s);
            let e2 = b.ins().uextend(types::I64, l16u);
            let e3 = b.ins().sextend(types::I64, l32s);
            acc = b.ins().iadd(acc, e1);
            acc = b.ins().iadd(acc, e2);
            acc = b.ins().iadd(acc, e3);

            // Comparisons + select.
            let cmp_eq = b.ins().icmp(IntCC::Equal, a, c);
            let cmp_ne = b.ins().icmp(IntCC::NotEqual, a, c);
            let cmp_lt = b.ins().icmp(IntCC::SignedLessThan, a, c);
            let cmp_le = b.ins().icmp(IntCC::SignedLessThanOrEqual, a, c);
            let cmp_ge = b.ins().icmp(IntCC::SignedGreaterThanOrEqual, a, c);
            let cmp_ult = b.ins().icmp(IntCC::UnsignedLessThan, a, c);
            let cmp_ule = b.ins().icmp(IntCC::UnsignedLessThanOrEqual, a, c);
            let cmp_ugt = b.ins().icmp(IntCC::UnsignedGreaterThan, a, c);
            let cmp_uge = b.ins().icmp(IntCC::UnsignedGreaterThanOrEqual, a, c);
            let sel = b.ins().select(cmp_eq, acc, a);
            let sel2 = b.ins().select(cmp_ne, sel, c);
            let _ = (cmp_lt, cmp_le, cmp_ge, cmp_ult, cmp_ule, cmp_ugt, cmp_uge);

            // F64 arithmetic, unary, comparisons, conversions.
            let fa = b.ins().fcvt_from_sint(types::F64, a);
            let fc = b.ins().fcvt_from_uint(types::F64, nonzero);
            let mut f = b.ins().fsub(fa, fc);
            f = b.ins().fmul(f, fc);
            f = b.ins().fdiv(f, fc);
            f = b.ins().fneg(f);
            f = b.ins().fabs(f);
            f = b.ins().sqrt(f);
            let _feq = b.ins().fcmp(FloatCC::Equal, f, fa);
            let _fne = b.ins().fcmp(FloatCC::NotEqual, f, fa);
            let _flt = b.ins().fcmp(FloatCC::LessThan, f, fa);
            let _fle = b.ins().fcmp(FloatCC::LessThanOrEqual, f, fa);
            let _fge = b.ins().fcmp(FloatCC::GreaterThanOrEqual, f, fa);
            let fi = b.ins().fcvt_to_sint_sat(types::I64, f);
            let fu = b.ins().fcvt_to_uint_sat(types::I64, f);
            let fsum = b.ins().iadd(fi, fu);
            let out = b.ins().iadd(sel2, fsum);
            b.ins().return_(&[out, f]);
            b.finalize(isa.frontend_config());
        }

        let bytes = export(&func, &*isa, true).expect("alu wasm export");
        assert!(bytes.starts_with(b"\0asm\x01\x00\x00\x00"));
    }

    #[test]
    fn wasm_export_loop_and_br_table_and_calls() {
        use cranelift_codegen::ir::{BlockCall, JumpTableData};
        let isa = test_isa();
        let mut sig = Signature::new(CallConv::SystemV);
        sig.params.push(AbiParam::new(types::I64));
        sig.returns.push(AbiParam::new(types::I64));
        sig.returns.push(AbiParam::new(types::F64));

        let mut func = Function::with_name_signature(
            cranelift_codegen::ir::UserFuncName::testcase("test_cfg"),
            sig.clone(),
        );
        let mut fbctx = FunctionBuilderContext::new();
        {
            let mut b = FunctionBuilder::new(&mut func, &mut fbctx);
            let entry = b.create_block();
            let loop_hdr = b.create_block();
            let case0 = b.create_block();
            let case1 = b.create_block();
            let exit = b.create_block();
            b.append_block_params_for_function_params(entry);
            b.append_block_param(loop_hdr, types::I64);
            b.append_block_param(exit, types::I64);

            b.switch_to_block(entry);
            b.seal_block(entry);
            let n = b.block_params(entry)[0];
            // Indirect call through function table + loop + br_table.
            let mut callee_sig = Signature::new(CallConv::SystemV);
            callee_sig.params.push(AbiParam::new(types::I64));
            callee_sig.returns.push(AbiParam::new(types::I64));
            let callee_sig_ref = b.import_signature(callee_sig);
            let call_inst = b.ins().call_indirect(callee_sig_ref, n, &[n]);
            let call_res = b.inst_results(call_inst)[0];
            let init = b.ins().iadd(n, call_res);
            b.ins().jump(loop_hdr, &[init.into()]);

            b.switch_to_block(loop_hdr);
            let i = b.block_params(loop_hdr)[0];
            let idx = b.ins().ireduce(types::I32, i);
            let def_call = BlockCall::new(exit, [i.into()], &mut b.func.dfg.value_lists);
            let c0_call = BlockCall::new(case0, [], &mut b.func.dfg.value_lists);
            let c1_call = BlockCall::new(case1, [], &mut b.func.dfg.value_lists);
            let jt_data = JumpTableData::new(def_call, &[c0_call, c1_call]);
            let jt = b.create_jump_table(jt_data);
            b.ins().br_table(idx, jt);

            b.switch_to_block(case0);
            b.seal_block(case0);
            let next0 = b.ins().iadd_imm_s(i, 1);
            b.ins().jump(loop_hdr, &[next0.into()]);

            b.switch_to_block(case1);
            b.seal_block(case1);
            let next1 = b.ins().iadd_imm_s(i, 2);
            b.ins().jump(exit, &[next1.into()]);

            b.seal_block(loop_hdr);
            b.switch_to_block(exit);
            b.seal_block(exit);
            let res = b.block_params(exit)[0];
            let fzero = b.ins().f64const(0.0);
            b.ins().return_(&[res, fzero]);
            b.finalize(isa.frontend_config());
        }

        let bytes = export(&func, &*isa, true).expect("cfg wasm export");
        assert!(bytes.starts_with(b"\0asm\x01\x00\x00\x00"));
    }

    #[cfg(feature = "wasm-hcrt")]
    #[test]
    fn wasm_bundle_assemble_module() {
        let bodies = vec![vec![0x00, 0x42, 0x2a, 0x0b]]; // 0 locals, i64.const 42, end
        let names = vec!["TestFn".to_string()];
        let data = b"hello\0";
        let module = super::assemble_bundle_module(&bodies, &names, 0x200000, data);
        assert!(module.starts_with(b"\0asm\x01\x00\x00\x00"));
        assert!(module.len() > 64);

        unsafe {
            super::CL_AotBundleBegin();
            super::CL_AotSlotReset();
            assert_eq!(super::CL_AotFuncCount(), 0);
            assert_eq!(super::CL_AotSlotCount(), 0);
            assert!(super::CL_AotSlotAddress(0).is_null());
            assert_eq!(super::CL_AotFuncIndex(0), 0);

            super::CL_AotFuncAdd(c"Foo".as_ptr(), 1048576);
            super::CL_AotFuncAdd(c"Foo".as_ptr(), 1048577); // update existing
            assert_eq!(super::CL_AotFuncCount(), 1);
            assert_eq!(super::CL_AotFuncIndex(0), 1048577);
            assert_eq!(
                std::ffi::CStr::from_ptr(super::CL_AotFuncName(0))
                    .to_str()
                    .unwrap(),
                "Foo"
            );

            let mut len = 0usize;
            let mut nfuncs = -1i32;
            let ptr = super::CL_AotBundleFinish(&mut len, &mut nfuncs);
            assert!(!ptr.is_null());
            assert!(len >= 8);
            assert_eq!(nfuncs, 0);
            super::CL_AotBundleBegin(); // reset state
        }
    }
}
