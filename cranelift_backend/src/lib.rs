// Cranelift backend for Aiwnios's HolyC IR.
//
// The C frontend (`c/`) and the self-hosted frontend (`Src/`) both ultimately
// call `Compile()` which lowers to a flat, index-based IR and then calls
// `OptPassFinal()`.  The whole IR is snapshot into a CLFlatNode array with one
// FFI call; this module replaces the old x86-64 emitter for the JIT path.
//
// All HolyC values are 64-bit bit patterns.  Generated functions use the
// *platform* integer calling convention: SystemV on Linux/BSD, the Microsoft
// x64 ABI on Windows (rcx/rdx/r8/r9, 32-byte shadow space).  i64 params, i64
// return; F64 values are bit-cast at the boundary.  Using the native ABI makes
// C imports, helper calls and libcalls agree with the mingw-compiled C side.
#![allow(non_snake_case, dead_code, unsafe_op_in_unsafe_fn)]

// The C symbol table: one hashbrown map per task (see hash.rs).
mod hash;
// AIWN: HolyC inlining heuristic on top of Cranelift's inlining library.
mod inline;

#[cfg(all(not(test), not(miri), not(target_family = "wasm")))]
#[inline]
fn bc_config() -> (u64, u64, u64, u64) {
    unsafe extern "C" {
        static aiwn_bc_base: usize;
        static aiwn_bc_span: usize;
        static aiwn_bc_shadow: *const u8;
        fn AiwnBoundsFail(ptr: usize, width: i64);
    }
    unsafe {
        (
            aiwn_bc_base as u64,
            aiwn_bc_span as u64,
            aiwn_bc_shadow as usize as u64,
            AiwnBoundsFail as *const () as usize as u64,
        )
    }
}

#[cfg(any(test, miri, target_family = "wasm"))]
#[inline]
fn bc_config() -> (u64, u64, u64, u64) {
    (0, 0, 0, 0)
}
// Route all Rust-side allocations through mimalloc (the Cargo feature also
// overrides the process malloc).  The allocator churn from compiling 27k+
// functions is a large part of bootstrap time.
#[cfg(all(not(target_family = "wasm"), not(target_os = "macos"), not(miri)))]
use mimalloc::MiMalloc;
#[cfg(all(not(target_family = "wasm"), not(target_os = "macos"), not(miri)))]
#[global_allocator]
static GLOBAL: MiMalloc = MiMalloc;

/// cbindgen:ignore
#[cfg(target_family = "wasm")]
mod wasm_alloc {
    use std::alloc::{GlobalAlloc, Layout};
    use std::ffi::c_void;
    unsafe extern "C" {
        fn memalign(align: usize, size: usize) -> *mut c_void;
        fn free(ptr: *mut c_void);
    }
    pub struct EmscriptenAlloc;
    unsafe impl GlobalAlloc for EmscriptenAlloc {
        unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
            let align = layout.align().max(std::mem::size_of::<usize>());
            let size = layout.size().max(1);
            unsafe { memalign(align, size) as *mut u8 }
        }
        unsafe fn dealloc(&self, ptr: *mut u8, _layout: Layout) {
            unsafe { free(ptr as *mut c_void) }
        }
    }
}
#[cfg(target_family = "wasm")]
#[global_allocator]
static GLOBAL: wasm_alloc::EmscriptenAlloc = wasm_alloc::EmscriptenAlloc;

mod arch;
mod wasm_export;

use hashbrown::{HashMap, HashSet};
use std::cell::Cell;
use std::ffi::{c_char, c_void};
use std::ptr;
use std::rc::Rc;
use std::sync::{Arc, OnceLock};

const PINNED_R15_ID: i64 = -1001;
// AIWN: architecture-dependent ABI and reg-var rules live in arch.rs, the
// Rust mirror of c/aiwn_arch.h.  Raw physical register ids in IC_IREG nodes
// are direct hardware references and must never be pinned.
#[cfg(target_arch = "x86_64")]
use arch::MAX_FP_REG_ARGS;
use arch::{TLS_SCRATCH_REG, check_target_abi, regvar_reg};

use cranelift_codegen::Context;
use cranelift_codegen::ir::SourceLoc;
use cranelift_codegen::ir::condcodes::{FloatCC, IntCC};
use cranelift_codegen::ir::immediates::Imm64;
use cranelift_codegen::ir::{
    AbiParam, Block, BlockArg, ExternalName, GlobalValueData, InstBuilder, JumpTableData, MemFlagsData, Signature,
    StackSlot, Value, types,
};
use cranelift_codegen::isa::CallConv;
use cranelift_codegen::settings::{self, Configurable};
#[cfg(not(target_family = "wasm"))]
use cranelift_control::ControlPlane;
use cranelift_frontend::{FunctionBuilder, FunctionBuilderContext, Variable};

// Reuse Cranelift's scratch objects across the 27k+ compiles a bootstrap does.
// `Context::new()`/`FunctionBuilderContext::new()`/ ISA construction reallocate
// a lot of machinery on every call; Cranelift documents that these are meant
// to be reused.  `Context::clear()` and `FunctionBuilder::finalize()` keep the
// allocations but reset the state, so successive compiles are independent.
// Per-thread because each C task compiles on its own thread.
struct ReuseState {
    ctx: Context,
    fbctx: FunctionBuilderContext,
    #[cfg(not(target_family = "wasm"))]
    ctrl: ControlPlane,
    // ISAs are rebuilt only when --verify-code or the opt level changes.
    // A second ISA has the pinned register enabled for HolyC `reg R15`
    // functions; normal code keeps R15 allocatable with the stock ISA.
    verify: Option<bool>,
    // ISAs cached by (32-bit pinned-GPR mask, C-frontend bootstrap flag, opt level).
    // RV64 needs all 32 bits; x86 uses only the low 16.
    isa_map: HashMap<(u32, bool, i32), Arc<dyn cranelift_codegen::isa::TargetIsa>>,
}

impl ReuseState {
    fn new() -> Self {
        Self {
            ctx: Context::new(),
            fbctx: FunctionBuilderContext::new(),
            #[cfg(not(target_family = "wasm"))]
            ctrl: ControlPlane::default(),
            verify: None,
            isa_map: HashMap::new(),
        }
    }
}

thread_local! {
    static REUSE_PTR: Cell<*mut ReuseState> = const { Cell::new(ptr::null_mut()) };
    static REUSE_BUSY: Cell<bool> = const { Cell::new(false) };
}

// Hand out the per-thread scratch state.  compile_impl never calls itself
// (Cranelift does not call back into the compiler), so one &mut is safe; the
// busy flag turns an accidental reentry into a loud panic instead of UB.
fn reuse_state() -> &'static mut ReuseState {
    let p = REUSE_PTR.with(|c| {
        let p = c.get();
        if p.is_null() {
            let p = Box::into_raw(Box::new(ReuseState::new()));
            c.set(p);
            p
        } else {
            p
        }
    });
    assert!(
        !REUSE_BUSY.with(|b| b.replace(true)),
        "reentrant compile_impl"
    );
    unsafe { &mut *p }
}

struct ReuseGuard;
impl Drop for ReuseGuard {
    fn drop(&mut self) {
        REUSE_BUSY.with(|b| b.set(false));
    }
}
#[cfg(not(target_family = "wasm"))]
use cranelift_native::builder as native_builder;
#[cfg(target_family = "wasm")]
fn native_builder() -> Result<cranelift_codegen::isa::Builder, String> {
    cranelift_codegen::isa::lookup_by_name("x86_64").map_err(|e| e.to_string())
}

// ---------------------------------------------------------------------------
// C bridge
// ---------------------------------------------------------------------------
/// Opaque C handles.  These are `cbindgen:no-export` so the generated header
/// refers to them as `struct CCmpCtrl *` etc. and the concrete definitions stay
/// in C's aiwn_hash.h / aiwn_lexparser.h.  Rust only ever passes the pointers
/// back to the C bridge; it never inspects their layout.
/// cbindgen:no-export
#[repr(C)]
pub struct CCmpCtrl {
    _p: *mut c_void,
}
/// cbindgen:no-export
#[repr(C)]
pub struct CCodeMisc {
    _p: *mut c_void,
}
/// cbindgen:no-export
#[repr(C)]
pub struct CHeapCtrl {
    _p: *mut c_void,
}
/// cbindgen:no-export
#[repr(C)]
pub struct CHashGlblVar {
    _p: *mut c_void,
}
/// cbindgen:no-export
#[repr(C)]
pub struct CHashFun {
    _p: *mut c_void,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct FuncInfo {
    frame_size: i64,
    param_count: i64,
    is_vargs: i32,
    has_cur_fun: i32,
    strings_on_heap: i32,
    is_aot: i32,
}

/// Mirror of C's CAsmReloc POD.  Keep byte-for-byte in sync; cbindgen exports
/// this type so the C side can static-assert its size/offsets.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct AsmRelocOut {
    pub off: u32,
    pub width: u8,
    pub kind: u8,
    pub flags: u8,
    pub pad: u8,
    pub addend: i64,
    pub name: [u8; 64],
}

unsafe extern "C" {
    fn CL_IrArrayBuild(cc: *mut CCmpCtrl) -> CLIrArray;
    fn CL_GetFuncInfo(cc: *mut CCmpCtrl, out: *mut FuncInfo);
    fn CL_FunMemberCount(cc: *mut CCmpCtrl) -> i64;
    fn CL_FunMemberSlot(cc: *mut CCmpCtrl, i: i64, out: *mut i64) -> i32;
    fn CL_FunMemberRaw(cc: *mut CCmpCtrl, i: i64) -> i32;
    fn CL_CurFuncName(cc: *mut CCmpCtrl) -> *const c_char;
    // AIWN: stable enclosing-function name of an AOT statement compile (set
    // through CL_AotSetFunName), or NULL for non-function AOT compiles.
    fn CL_AotFunName(cc: *mut CCmpCtrl) -> *const c_char;
    fn CL_ProArgIndex(cc: *mut CCmpCtrl, i: i64) -> u32;
    fn CL_ProArgCount(cc: *mut CCmpCtrl) -> i64;

    fn CL_MiscLo(m: *mut CCodeMisc) -> i64;
    fn CL_MiscHi(m: *mut CCodeMisc) -> i64;
    fn CL_MiscInteger(m: *mut CCodeMisc) -> i64;
    fn CL_MiscStrLen(m: *mut CCodeMisc) -> i64;
    fn CL_MiscStr(m: *mut CCodeMisc) -> *mut c_char;
    fn CL_MiscDft(m: *mut CCodeMisc) -> *mut CCodeMisc;
    fn CL_MiscJmpCount(m: *mut CCodeMisc) -> i64;
    fn CL_MiscJmpAt(m: *mut CCodeMisc, i: i64) -> *mut CCodeMisc;
    fn CL_MiscStealStr(m: *mut CCodeMisc);

    // Global/function accessors now take the pointer cached in CLFlatNode,
    // not an opaque node pointer (no per-node traversal in the backend).
    fn CL_GlobalKind(g: *mut CHashGlblVar) -> i32;
    fn CL_GlobalPtr(g: *mut CHashGlblVar) -> *mut c_void;
    fn CL_GlobalOrigPtr(g: *mut CHashGlblVar) -> *mut c_void;
    fn CL_GlobalRawType(g: *mut CHashGlblVar) -> i32;
    fn CL_GlobalFunFlags(g: *mut CHashGlblVar) -> i32;
    fn CL_GlobalFunArity(g: *mut CHashGlblVar) -> i32;
    fn CL_GlobalFunArgRaw(g: *mut CHashGlblVar, i: i64) -> i32;
    fn CL_GlobalFunRetRaw(g: *mut CHashGlblVar) -> i32;
    fn CL_GlobalName(g: *mut CHashGlblVar) -> *const c_char;
    fn CL_RelocMiscForName(cc: *mut CCmpCtrl, name: *const c_char) -> *mut CCodeMisc;
    fn CL_GlobalRelocMisc(cc: *mut CCmpCtrl, g: *mut CHashGlblVar) -> *mut CCodeMisc;
    fn CL_RelocName(m: *mut CCodeMisc) -> *const c_char;
    fn CL_FunArityByName(name: *const c_char) -> i32;
    fn CL_FunVargsByName(name: *const c_char) -> i32;
    // AIWN: declared signature by stable symbol name.  F64 parameters and
    // results must be typed as F64 so Cranelift puts them in XMM registers;
    // the HolyC IR itself only carries I64 bit patterns.
    fn CL_FunArgRawByName(name: *const c_char, i: i64) -> i32;
    fn CL_FunCImportKindByName(name: *const c_char) -> i32;
    fn CL_FunCImportKindByAddr(addr: *mut c_void) -> i32;
    fn CL_FunArgRawByAddr(addr: *mut c_void, i: i64) -> i32;
    fn CL_FunVargsByAddr(addr: *mut c_void) -> i32;
    fn CL_FunArgDefaultByName(name: *const c_char, i: i64, out: *mut i64) -> i32;
    fn CL_SymValByName(name: *const c_char) -> *mut c_void;

    // Inline-asm relocation accessors (field-by-field POD copy; Rust never
    // reads C's CAsmReloc layout directly).
    fn CL_AsmRelocCount(relocs: *mut c_void) -> i32;
    fn CL_AsmRelocAt(relocs: *mut c_void, i: i32, out: *mut AsmRelocOut);
    fn CL_AsmAddExport(name: *const c_char, val: u64, is_export: i32);
    // AOT asm relocation side-table (scalar API; C bridge).
    fn CL_AotAsmRelocClear();
    fn CL_AotAsmRelocAdd(site: *mut c_void, name: *const c_char, offset: i64, typ: i64, width: i64);

    fn CL_FunNodeArity(fun: *mut CHashFun) -> i32;

    fn CL_CodeAlloc(heap: *mut CHeapCtrl, sz: i64) -> *mut c_void;
    fn CL_CodeWritePtr(exec: *mut c_void) -> *mut c_void;
    fn CL_FinalizeRelocEx(m: *mut CCodeMisc, exec_slot: *mut c_void, is_aot: i32);
    fn CL_FinalizeShortReloc(m: *mut CCodeMisc, exec_slot: *mut c_void);
    fn CL_RelocAddend(m: *mut CCodeMisc) -> i64;
    fn CL_AddShortRef(m: *mut CCodeMisc, exec_addr: *mut c_void);
    fn CL_FinalizeJmpTab(m: *mut CCodeMisc, exec_addr: *mut c_void);
    fn CL_DbgInfoSlots(dbg_info: *mut c_void) -> i64;

    fn CL_DoNothingAddr() -> *mut c_void;

    // C helpers.  The math/segment ones are called directly via function
    // pointers from `helpers()`; declaring all of them here lets cbindgen
    // emit their prototypes into cl_bridge_generated.h.
    fn __HC_NoteBadNode(p: *mut c_void, ty: i64);
    fn CL_MakeFFIThunk(heap: *mut CHeapCtrl, fptr: *mut c_void, arity: i64) -> *mut c_void;
    fn CL_FFI_Dispatch(fptr: *mut c_void, nargs: i64, args: *mut i64) -> i64;
    fn CL_Addr_FFIDispatch() -> *mut c_void;
    fn CL_Sin(x: f64) -> f64;
    fn CL_Cos(x: f64) -> f64;
    fn CL_Tan(x: f64) -> f64;
    fn CL_Atan(x: f64) -> f64;
    fn CL_Pow(x: f64, y: f64) -> f64;
}

// libc memory intrinsics used by Cranelift's `call_memcpy`/etc.  Keep this
// extern block separate so cbindgen does not emit declarations that clash
// with <string.h> in the generated header (these are resolved by the system
// linker in any normal aiwnios build).
unsafe extern "C" {
    fn memcpy(dst: *mut c_void, src: *const c_void, n: usize) -> *mut c_void;
    fn memset(dst: *mut c_void, c: i32, n: usize) -> *mut c_void;
    fn memmove(dst: *mut c_void, src: *const c_void, n: usize) -> *mut c_void;
    fn memcmp(a: *const c_void, b: *const c_void, n: usize) -> i32;
}

// Helper functions guaranteed to exist in every aiwnios build.  The tuple is
// (AOT relocation name, JIT address), indexed by the helper id used by the
// IR opcodes and `helper_call`.  These replace CL_Helper/CL_HelperName.
fn helpers() -> &'static [(&'static str, usize); 5] {
    static T: OnceLock<[(&'static str, usize); 5]> = OnceLock::new();
    T.get_or_init(|| {
        [
            ("CL_Sin", CL_Sin as *const () as usize),
            ("CL_Cos", CL_Cos as *const () as usize),
            ("CL_Tan", CL_Tan as *const () as usize),
            ("CL_Atan", CL_Atan as *const () as usize),
            ("CL_Pow", CL_Pow as *const () as usize),
        ]
    })
}

// Cranelift LibCall -> (name for diagnostics, address), indexed by the
// `which` values used in the relocation loop.  Replaces CL_LibCallAddr.
fn libcalls() -> &'static [(&'static str, usize); 4] {
    static T: OnceLock<[(&'static str, usize); 4]> = OnceLock::new();
    T.get_or_init(|| {
        [
            ("memcpy", memcpy as *const () as usize),
            ("memset", memset as *const () as usize),
            ("memmove", memmove as *const () as usize),
            ("memcmp", memcmp as *const () as usize),
        ]
    })
}

// Zero-copy IR view (must match CLFlatNode/CLIrArray in c/cl_bridge.h).  One
// FFI call hands Rust the borrowed CIRArray's chunk table and execution-order
// list; nodes are read in place and never copied or translated.
// Public so cbindgen emits the C #define too -- one source of truth.
pub const CL_NODE_NONE: u32 = 0xFFFF_FFFF;
const CIR_CHUNK_BITS: u32 = 5;
const CIR_CHUNK_MASK: u32 = (1u32 << CIR_CHUNK_BITS) - 1;
#[repr(C)]
#[derive(Clone, Copy)]
struct ClFlatNode {
    idx: i32,
    order_pos: i32,
    op: i32,
    next: i32,
    prev: i32,
    fwd: i32,
    arg1: i32,
    arg2: i32,
    callee: i32,
    length: i32,
    raw: i32,
    flags: i32,
    line: i32,
    pad: i32,
    integer: u64,
    misc2: *mut c_void,
    misc3: *mut c_void,
    misc4: *mut c_void,
}
#[repr(C)]
struct CLIrArray {
    chunks: *const *const ClFlatNode,
    order: *const i32,
    n: i32,
    n_order: i32,
}

impl ClFlatNode {
    // CIRNode's payload union aliases the pointer members (`misc`, `global`)
    // with `integer`; Rust cannot spell overlapping named fields, so use an
    // accessor instead of a second (wrongly offset) pointer slot.
    #[inline(always)]
    fn misc(&self) -> *mut c_void {
        self.integer as *mut c_void
    }
}

// Index space is unchanged: a node handle is a slot in CIRArray.order, and
// `flat[i]` resolves that slot straight into the compiler's chunk arena.
struct Ir<'a> {
    chunks: *const *const ClFlatNode,
    order: &'a [i32],
    n: usize,
}
impl<'a> Ir<'a> {
    #[inline(always)]
    fn from_arr(arr: &CLIrArray) -> Ir<'a> {
        Ir {
            chunks: arr.chunks,
            order: unsafe {
                std::slice::from_raw_parts(arr.order, arr.n_order.max(0) as usize)
            },
            n: arr.n.max(0) as usize,
        }
    }
    #[inline(always)]
    fn phys(&self, p: u32) -> &'a ClFlatNode {
        debug_assert!((p as usize) <= self.n);
        unsafe {
            let chunk = *self.chunks.add((p >> crate::CIR_CHUNK_BITS) as usize);
            &*chunk.add((p & crate::CIR_CHUNK_MASK) as usize)
        }
    }
    #[inline(always)]
    fn at(&self, exec: usize) -> &'a ClFlatNode {
        self.phys(unsafe { *self.order.get_unchecked(exec) } as u32)
    }
    #[inline(always)]
    fn len(&self) -> usize {
        self.order.len()
    }
    #[inline(always)]
    fn get(&self, exec: usize) -> Option<&'a ClFlatNode> {
        if exec < self.order.len() {
            Some(self.at(exec))
        } else {
            None
        }
    }
    // A CIRNode tree link is an arena index.  Keep it only if it still names a
    // node emitted by this compile (the old generation-tagged remap did the
    // same thing without clearing ~500k stale arena slots).
    #[inline(always)]
    fn link(&self, p: i32) -> u32 {
        if p <= 0 {
            return CL_NODE_NONE;
        }
        let nd = self.phys(p as u32);
        let pos = nd.order_pos;
        if pos > 0 && (pos as usize) < self.order.len() && self.order[pos as usize] == p {
            pos as u32
        } else {
            CL_NODE_NONE
        }
    }
    // Previous live execution slot (tombstoned order[] entries are skipped).
    #[inline(always)]
    fn prev_exec(&self, exec: u32) -> u32 {
        let mut e = exec;
        while e > 1 {
            e -= 1;
            if unsafe { *self.order.get_unchecked(e as usize) } != 0 {
                return e;
            }
        }
        CL_NODE_NONE
    }
}
impl std::ops::Index<usize> for Ir<'_> {
    type Output = ClFlatNode;
    #[inline(always)]
    fn index(&self, exec: usize) -> &ClFlatNode {
        self.at(exec)
    }
}

// IR opcodes, raw types and flags are generated from the C headers by
// build.rs -- c/aiwn_lexparser.h and c/aiwn_hash.h remain the single source of
// truth.  The generated file also has a sanity check that the required names
// still exist, so a C-side rename fails the build instead of silently changing
// the backend's behaviour.
include!(concat!(env!("OUT_DIR"), "/ir_constants.rs"));

// ---------------------------------------------------------------------------

struct ScActive {
    after: Block,
}

// Env flags are read tens of thousands of times per bootstrap; `std::env::var`
// takes a lock and scans the environment every call.  Cache at first use.
static CL_DEBUG_CACHE: OnceLock<bool> = OnceLock::new();
static CL_DUMP_CACHE: OnceLock<bool> = OnceLock::new();
static CL_DUMP_FAIL_CACHE: OnceLock<bool> = OnceLock::new();
static DUMP_IR_CACHE: OnceLock<bool> = OnceLock::new();
static VERIFY_CACHE: OnceLock<bool> = OnceLock::new();

#[inline]
fn cl_debug() -> bool {
    *CL_DEBUG_CACHE.get_or_init(|| std::env::var_os("AIWN_CL_DEBUG").is_some())
}
#[inline]
fn cl_dump() -> bool {
    *CL_DUMP_CACHE.get_or_init(|| std::env::var_os("AIWN_CL_DUMP").is_some())
}
#[inline]
fn cl_dump_fail() -> bool {
    *CL_DUMP_FAIL_CACHE.get_or_init(|| std::env::var_os("AIWN_CL_DUMP_FAIL").is_some())
}
#[inline]
fn dump_ir() -> bool {
    *DUMP_IR_CACHE.get_or_init(|| std::env::var_os("AIWN_DUMP_IR").is_some())
}
#[inline]
fn env_verify() -> bool {
    *VERIFY_CACHE.get_or_init(|| std::env::var_os("AIWN_VERIFY_CODE").is_some_and(|v| v != "0"))
}

// AIWN: the declared signature of a HolyC function, keyed by its stable symbol
// name.  Both frontends lower calls with plain I64 bit patterns; only the
// declaration says which of those bits are really F64.  Typing them as F64 in
// the Cranelift signature is what makes the host ABI put them in XMM registers
// (and publish an F64 result in XMM0).  AOT statement compiles have no
// `cur_fun`, so the C bridge resolves AOT names in the HolyC hash table too.
fn declared_sig(name: &[u8]) -> Vec<i32> {
    let Ok(cname) = std::ffi::CString::new(name) else {
        return Vec::new();
    };
    unsafe {
        let arity = CL_FunArityByName(cname.as_ptr()).max(0) as usize;
        let mut args = Vec::with_capacity(arity);
        for i in 0..arity {
            args.push(CL_FunArgRawByName(cname.as_ptr(), i as i64));
        }
        args
    }
}

// AIWN: the self-hosted frontend compiles with no `cur_fun` and no stable
// symbol name on either the function or its call sites.  Recover the same
// types from the IR: the prologue destinations carry each parameter's declared
// raw type, and a stack walk over the execution-order snapshot finds the raw
// type of the value IC_RET consumes.  The frontends have already inserted the
// IC_TO_F64/IC_TO_I64 conversions required by the declaration, so these are
// the types the host ABI must see.
fn ir_declared(flat: &Ir<'_>, cc: *mut CCmpCtrl, info: &FuncInfo) -> Vec<i32> {
    let mut args = Vec::with_capacity(info.param_count.max(0) as usize);
    if info.has_cur_fun != 0 {
        for i in 0..info.param_count {
            args.push(unsafe { CL_FunMemberRaw(cc, i) });
        }
    } else {
        for i in 0..info.param_count {
            let argi = unsafe { CL_ProArgIndex(cc, i) };
            let dest = if argi > 1 {
                argi as usize - 1
            } else {
                usize::MAX
            };
            args.push(flat.get(dest).map(|nd| nd.raw).unwrap_or(RT_I64I));
        }
    }
    args
}

fn fun_is_vargs(name: &[u8]) -> bool {
    let Ok(cname) = std::ffi::CString::new(name) else {
        return false;
    };
    unsafe { CL_FunVargsByName(cname.as_ptr()) != 0 }
}

// AIWN: see CL_FunCImportKindByName in c/cl_bridge.c.
fn fun_cimport_kind(name: &[u8]) -> i32 {
    let Ok(cname) = std::ffi::CString::new(name) else {
        return 0;
    };
    unsafe { CL_FunCImportKindByName(cname.as_ptr()) }
}

// AIWN: the target ABI is a COMPILE-TIME choice (arch.rs), never a runtime
// branch.  AArch64 is AAPCS64: x0-x7 integer, v0-v7 FP/HFA, x0/v0 results,
// with x28 reserved for HolyC's __fsgs[2] TLS pair.  Win64/SysV keep their
// existing dual I64+F64 result signature.

// IC_IREG/IC_FREG ids are abstract virtual-register numbers from the
// frontends.  They are mapped to Cranelift SSA Variables (see the pre-scan
// in compile_impl) so Cranelift's regalloc is the sole allocator -- both of
// registers and of spills to the stack.  Ids that never appear as an
// IREG/FREG node (e.g. an address-taken local the frontend left on the frame)
// still fall back to a stack slot in ireg_lvalue/freg_lvalue.

#[derive(Clone)]
struct Val {
    bits: Option<Value>,
    addr: Option<Value>,
    // An SSA variable backing an IC_IREG/IC_FREG.  Mutually exclusive with
    // `addr`: a register value has no machine address (taking one is an
    // error), while a stack slot has one.
    var: Option<Variable>,
    // Shadow stack slot for a `reg R15` local; reads use get_pinned_reg,
    // defs write both the slot (for &i/debug) and set_pinned_reg.
    pinned: Option<StackSlot>,
    // Physical GPR index for a pinned reg var (None = the legacy R15 pin).
    pin_idx: Option<u8>,
    raw: i32,
    origin: u32,
    chain_hi: Option<Value>,
    chain_hi_raw: i32,
    chain_bool: Option<Value>,
    // Set when this lvalue is a direct HolyC `FRAME(off)` slot.  F64 slots are
    // kept in SSA (XMM) registers; an `&local` or an inline-asm frame reloc
    // forces the current value back to memory before the address is exposed.
    frame_off: Option<i64>,
    // Set when `bits` came from a compile-time-known absolute address in the
    // low 2 GiB code heap: the call lowering can then emit a real `E8 rel32`
    // instead of a register-indirect call.
    known_addr: Option<usize>,
    // Set by IC_RELOC so a call can recognise the Fs/Gs helper symbols.
}

impl Val {
    // All constructors share the same empty state; each only fills in the one
    // field that defines its kind.
    fn base(raw: i32, origin: u32) -> Val {
        Val {
            bits: None,
            addr: None,
            var: None,
            pinned: None,
            pin_idx: None,
            raw,
            origin,
            chain_hi: None,
            chain_hi_raw: 0,
            chain_bool: None,
            frame_off: None,
            known_addr: None,
        }
    }
    fn rvalue(v: Value, raw: i32, origin: u32) -> Val {
        Val {
            bits: Some(v),
            ..Val::base(raw, origin)
        }
    }
    fn rvalue_known(v: Value, raw: i32, origin: u32, addr: usize) -> Val {
        Val {
            bits: Some(v),
            known_addr: Some(addr),
            ..Val::base(raw, origin)
        }
    }
    fn lvalue(addr: Value, raw: i32, origin: u32) -> Val {
        Val {
            addr: Some(addr),
            ..Val::base(raw, origin)
        }
    }
    fn frame_lvalue(addr: Value, raw: i32, origin: u32, off: i64) -> Val {
        Val {
            addr: Some(addr),
            frame_off: Some(off),
            ..Val::base(raw, origin)
        }
    }
    fn reg(var: Variable, raw: i32, origin: u32) -> Val {
        Val {
            var: Some(var),
            ..Val::base(raw, origin)
        }
    }
    fn pinned(slot: StackSlot, raw: i32, origin: u32) -> Val {
        Val {
            pinned: Some(slot),
            ..Val::base(raw, origin)
        }
    }
    fn pinned_n(slot: StackSlot, idx: u8, raw: i32, origin: u32) -> Val {
        Val {
            pinned: Some(slot),
            pin_idx: Some(idx),
            ..Val::base(raw, origin)
        }
    }
}

pub(crate) struct DataItem {
    pub(crate) bytes: Vec<u8>,
    pub(crate) align: usize,
    pub(crate) misc: Option<*mut CCodeMisc>,
}

// Rust-owned copy of one CAsmReloc.  Resolved values are absolute addresses
// except for LOCAL/EXPORT labels, whose `addend` is a blob-relative offset
// (the HolyC thunk sees the label before its final address is known).
#[derive(Clone)]
struct AsmReloc {
    off: u32,
    width: u8,
    kind: u8,
    flags: u8,
    addend: i64,
    name: String,
}

const ASM_RELOC_ABS: u8 = 0;
const ASM_RELOC_REL: u8 = 1;
const ASM_RELOC_EXPORT: u8 = 2;
const ASM_RELOC_FRAME: u8 = 3;
const ASM_RELOC_LOCAL: u8 = 4;
const ASM_RELOC_F_EXPORT: u8 = 1; // symbol was declared with `::`
const ASM_RELOC_F_REL: u8 = 2; // a LOCAL label reference is relative
// IET patch-table entry types (match Src/KernelA.HH and c/loader.c).
const IET_REL_I32: i64 = 8;
const IET_ASM_IMM32: i64 = 13;
const IET_ASM_IMM64: i64 = 14;

struct Backend {
    cc: *mut CCmpCtrl,
    // Only `strings_on_heap` is needed after construction; `is_aot` has its
    // own bool and the rest of FuncInfo stays local to compile_impl.
    strings_on_heap: bool,
    frame_base: Value,
    ireg_slots: HashMap<i64, StackSlot>,
    freg_slots: HashMap<i64, StackSlot>,
    // Opt-in SSA mapping for IREG/FREG ids (AIWN_IREG_SSA=1).  Cranelift's
    // regalloc then decides where these values live; the stack-slot maps
    // above remain the fallback for address-taken locals.
    ireg_vars: HashMap<i64, Variable>,
    freg_vars: HashMap<i64, Variable>,
    // AIWN: F64 `FRAME(off)` slots held as SSA F64 values (XMM registers).
    f64_frame_vars: HashMap<i64, Variable>,
    // Slots whose address escaped to memory (`&x`, inline asm, debug): writes
    // are mirrored to the frame slot so a pointer sees the current value.
    f64_frame_escaped: HashSet<i64>,
    label_blocks: HashMap<usize, Block>,
    data: Vec<DataItem>,
    // Generated names (`dataN`, `__shortcall_N`) are shared via Rc<str>: a
    // cache insert is a refcount bump, not a fresh String allocation.
    data_by_name: HashMap<Rc<str>, usize>,
    str_syms: HashMap<usize, Rc<str>>,
    reloc_syms: HashMap<usize, Rc<str>>,
    sub_ret: Variable,
    sub_conts: HashMap<i32, Block>,
    sub_call_cont: HashMap<u32, (i32, Block)>,
    sub_next: i32,
    argv_slot: Option<StackSlot>,
    data_seq: usize,
    statics_sym: Option<Rc<str>>,
    statics_idx: usize,
    is_aot: bool,
    is_wasm_aot: bool,
    wasm_short_syms: HashMap<usize, Rc<str>>,
    wasm_short_slots: Vec<(usize, *mut CCodeMisc)>,
    short_syms: HashMap<Rc<str>, *mut CCodeMisc>,
    short_by_misc: HashMap<usize, Rc<str>>,
    short_seq: usize,
    jmp_tables: Vec<(*mut CCodeMisc, Rc<str>, i64)>,
    // Symbolic direct-call targets: name -> absolute code-heap address.
    // Filled by call_known() and patched by the reloc loop with E8 rel32.
    call_targets: HashMap<String, usize>,
    // One name per distinct known address, so repeated calls to the same
    // target don't allocate a fresh formatted String and map entry each time.
    call_names: HashMap<usize, String>,
    // AIWN: per-site serial for call names that carry a stable HolyC symbol
    // key.  The serial is only a CLIF/relocation key; the inliner uses the
    // hex-encoded symbol suffix, never a recycled code address.
    inline_call_seq: u64,
    // Stack slot holding the incoming pinned-reg value across a reg-var
    // function.  R15 is callee-saved under the native ABI, but Cranelift's
    // pinned ISA excludes it from callee-save, so the function must save it
    // itself in the prologue and restore it before every return.
    saved_pinned: Vec<(StackSlot, u8)>,
    // Physical GPRs used by proxy `reg Rn` vars (sorted), for asm sync.
    regvar_regs: Vec<u8>,
    // Byte offset from frame_base of the first regvar slot (16+neg_span).
    regvar_off_base: i64,
    // Inline-asm blobs that carry relocation records, keyed by the data-item
    // index assigned by add_data().  Applied after the blob is placed in the
    // code heap, when the blob base (needed for RIP-relative/label fixups) is
    // known.  Patch-free blobs (PAUSE/NOP) keep the original movabs path.
    asm_relocs: Vec<(usize, Vec<AsmReloc>)>,
    // Distance from the preserved RBP to the HolyC frame base.  A frame-local
    // at HolyC offset `off` lives at RBP - (frame_delta + off).
    asm_frame_delta: i64,
    // Native ABI for this target (SystemV / WindowsFastcall).  Every signature
    // we build -- generated functions, helper calls, C imports -- uses it so
    // generated code agrees with the C compiler on where arguments live.
    call_conv: CallConv,
    // AIWN: every generated function publishes its I64 result bits in XMM0
    // as well as RAX.  The self-hosted compiler often drops the declared
    // return class from the IR, so an IR-only test would miss real F64
    // results; the extra result is harmless for I64 callers.
    ret_f64: bool,
    // Declared parameter types, cached per compile: every call site of the
    // same callee needs the same argument types.
    declared: HashMap<Vec<u8>, Vec<i32>>,
    // AIWN: remember the original F64 value for each I64 bit pattern made by
    // `from_f64` so `to_f64`/`as_f64` can reuse it instead of emitting a pair
    // of `vmovq` instructions just to reinterpret the same bits.
    f64_of_bits: HashMap<Value, Value>,
    // FFI-thunk addresses resolved by the self-hosted compiler (no symbol
    // name on the call).  The scan is cached per compile.
    cimport_addr: HashMap<usize, i32>,
    // Declared argument raws of unnamed HolyC callees, keyed by (address, index).
    arg_raw_addr: HashMap<(usize, usize), i32>,
}

impl Backend {
    fn is_f64(raw: i32) -> bool {
        raw == RT_F64
    }

    fn add_data(&mut self, bytes: Vec<u8>, align: usize, misc: Option<*mut CCodeMisc>) -> Rc<str> {
        let name: Rc<str> = format!("data{}", self.data_seq).into();
        self.data_seq += 1;
        self.data_by_name.insert(name.clone(), self.data.len());
        self.data.push(DataItem { bytes, align, misc });
        name
    }

    fn data_symbol(&mut self, b: &mut FunctionBuilder, name: &str) -> Value {
        let gv = b.create_global_value(GlobalValueData::Symbol {
            name: ExternalName::testcase(name),
            offset: Imm64::new(0),
            // AOT modules are position-independent: data lives in the same
            // copied blob, so use RIP-relative (PCRel4) references.
            colocated: self.is_aot,
            tls: false,
        });
        b.ins().symbol_value(types::I64, gv)
    }

    fn sym_ref(&mut self, b: &mut FunctionBuilder, name: &str) -> Value {
        let gv = b.create_global_value(GlobalValueData::Symbol {
            name: ExternalName::testcase(name),
            offset: Imm64::new(0),
            colocated: true,
            tls: false,
        });
        b.ins().symbol_value(types::I64, gv)
    }

    fn helper_call(
        &mut self,
        b: &mut FunctionBuilder,
        id: i32,
        args: &[Value],
        f64_args: &[bool],
        ret_f64: bool,
    ) -> Option<Value> {
        let (name, addr) = helpers().get(id as usize)?;
        let addr = if self.is_aot {
            let cc = self.cc;
            // C's hash table keys on the raw CP437 bytes; do not UTF-8 it.
            let cname = std::ffi::CString::new(*name).unwrap();
            let m = unsafe { CL_RelocMiscForName(cc, cname.as_ptr()) };
            let sym = self.reloc_symbol(m).ok()?;
            let slot = self.data_symbol(b, &sym);
            b.ins().load(types::I64, MemFlagsData::new(), slot, 0)
        } else {
            b.ins().iconst(types::I64, *addr as i64)
        };
        let sig = self.build_sig(b, 0, Some(f64_args), ret_f64);
        self.call_addr(b, addr, args, sig)
    }

    fn ensure_bits(&mut self, b: &mut FunctionBuilder, v: &mut Val) -> Value {
        if let Some(x) = v.bits {
            return x;
        }
        // An SSA register has no address; read its current definition.  Do
        // not cache in v.bits -- a later def_var to the same variable would
        // make the cached value stale.
        if let Some(var) = v.var {
            return b.use_var(var);
        }
        if let Some(idx) = v.pin_idx {
            return b.ins().get_pinned_reg_n(types::I64, idx as i64);
        }
        if let Some(_slot) = v.pinned {
            return b.ins().get_pinned_reg(types::I64);
        }
        // AIWN: read an F64 frame local from its SSA/XMM value, not from the
        // frame slot (an escaped slot must be read back from memory).  Keep
        // this independent of `v.raw`: `x(I64)` is a bit-reinterpreting cast
        // of storage and must see the same bits held in XMM.
        if let Some(off) = v.frame_off
            && !self.f64_frame_escaped.contains(&off)
            && let Some(x) = self.f64_frame_load(b, off)
        {
            return x;
        }
        let addr = v.addr.expect("lvalue without address");
        let flags = if v.frame_off.is_some() {
            MemFlagsData::new().with_notrap()
        } else {
            MemFlagsData::new()
        };
        let x = self.load_from_flags(b, addr, v.raw, flags);
        v.bits = Some(x);
        x
    }

    fn emit_bounds_check(&mut self, b: &mut FunctionBuilder, addr: Value, raw: i32) {
        if self.is_aot || raw == RT_U0 {
            return;
        }
        let (base, span, shadow, fail_fn) = bc_config();
        if base == 0 {
            return;
        }
        let width: i64 = match raw {
            RT_I8I | RT_U8I => 1,
            RT_I16I | RT_U16I => 2,
            RT_I32I | RT_U32I => 4,
            _ => 8,
        };
        let base_v = b.ins().iconst(types::I64, base as i64);
        let off = b.ins().isub(addr, base_v);
        let in_arena = b.ins().icmp_imm_s(IntCC::UnsignedLessThan, off, span as i64);
        let chk_blk = b.create_block();
        let fail_blk = b.create_block();
        let ok_blk = b.create_block();
        b.ins().brif(in_arena, chk_blk, &[], ok_blk, &[]);
        b.switch_to_block(chk_blk);
        let g = b.ins().ushr_imm_u(off, 3);
        let sh_base = b.ins().iconst(types::I64, shadow as i64);
        let sh_ptr = b.ins().iadd(sh_base, g);
        let sh_byte = b.ins().sload8(types::I64, MemFlagsData::trusted(), sh_ptr, 0);
        let lane = b.ins().band_imm_u(off, 7);
        let end_lane = b.ins().iadd_imm_s(lane, width);
        let is_bad = b.ins().icmp(IntCC::SignedGreaterThan, end_lane, sh_byte);
        b.ins().brif(is_bad, fail_blk, &[], ok_blk, &[]);
        b.switch_to_block(fail_blk);
        let sig = self.build_sig(b, 2, None, false);
        let mut void_sig = b.func.dfg.signatures[sig].clone();
        void_sig.returns.clear();
        let void_sig_ref = b.import_signature(void_sig);
        let fn_v = b.ins().iconst(types::I64, fail_fn as i64);
        let w_v = b.ins().iconst(types::I64, width);
        b.ins().call_indirect(void_sig_ref, fn_v, &[addr, w_v]);
        b.ins().jump(ok_blk, &[]);
        b.switch_to_block(ok_blk);
        b.seal_block(chk_blk);
        b.seal_block(fail_blk);
        b.seal_block(ok_blk);
    }

    fn load_from(&mut self, b: &mut FunctionBuilder, addr: Value, raw: i32) -> Value {
        self.load_from_flags(b, addr, raw, MemFlagsData::new())
    }

    fn load_from_flags(
        &mut self,
        b: &mut FunctionBuilder,
        addr: Value,
        raw: i32,
        flags: MemFlagsData,
    ) -> Value {
        if !flags.notrap() {
            self.emit_bounds_check(b, addr, raw);
        }
        // Narrow loads are sign- or zero-extended to HolyC's uniform i64 word.
        let (ty, signed) = match raw {
            RT_I8I => (types::I8, true),
            RT_U8I => (types::I8, false),
            RT_I16I => (types::I16, true),
            RT_U16I => (types::I16, false),
            RT_I32I => (types::I32, true),
            RT_U32I => (types::I32, false),
            _ => (types::I64, true),
        };
        let x = b.ins().load(ty, flags, addr, 0);
        if ty == types::I64 {
            x
        } else if signed {
            b.ins().sextend(types::I64, x)
        } else {
            b.ins().uextend(types::I64, x)
        }
    }

    fn store_to(&mut self, b: &mut FunctionBuilder, addr: Value, raw: i32, bits: Value) {
        self.store_to_flags(b, addr, raw, bits, MemFlagsData::new());
    }

    fn store_to_flags(
        &mut self,
        b: &mut FunctionBuilder,
        addr: Value,
        raw: i32,
        bits: Value,
        flags: MemFlagsData,
    ) {
        if !flags.notrap() {
            self.emit_bounds_check(b, addr, raw);
        }
        let ty = match raw {
            RT_U0 => return,
            RT_I8I | RT_U8I => types::I8,
            RT_I16I | RT_U16I => types::I16,
            RT_I32I | RT_U32I => types::I32,
            _ => types::I64,
        };
        let v = if ty == types::I64 {
            bits
        } else {
            b.ins().ireduce(ty, bits)
        };
        b.ins().store(flags, v, addr, 0);
    }

    // Store through an lvalue.  SSA register lvalues use def_var; everything
    // else uses the existing address-based store (with raw-type narrowing).
    fn store_lvalue(
        &mut self,
        b: &mut FunctionBuilder,
        v: &Val,
        raw: i32,
        bits: Value,
    ) -> Result<(), String> {
        // AIWN: F64 frame locals live in XMM SSA variables; only an escaped
        // slot is mirrored into memory.  This keeps `x op= y` and `x++` off
        // the GPR<->XMM round trip too.
        if Backend::is_f64(raw) {
            if let Some(off) = v.frame_off
                && self.f64_frame_store(b, off, bits)
            {
                return Ok(());
            }
        } else if let Some(off) = v.frame_off {
            // AIWN: a non-F64 store through a cast of an F64 local needs the
            // real frame slot; publish the SSA value there before storing.
            if self.f64_frame_vars.contains_key(&off) {
                self.f64_frame_escape(b, off);
            }
        }
        let vty = b.func.dfg.value_type(bits);
        let word = if vty == types::F64 {
            self.f64_to_bits(b, bits)
        } else {
            bits
        };
        if let Some(var) = v.var {
            b.def_var(var, word);
            Ok(())
        } else if let Some(slot) = v.pinned {
            let addr = b.ins().stack_addr(types::I64, slot, 0);
            b.ins().store(MemFlagsData::trusted(), word, addr, 0);
            if let Some(idx) = v.pin_idx {
                b.ins().set_pinned_reg_n(word, idx);
            } else {
                b.ins().set_pinned_reg(word);
            }
            Ok(())
        } else if let Some(addr) = v.addr {
            let flags = if v.frame_off.is_some() {
                MemFlagsData::new().with_notrap()
            } else {
                MemFlagsData::new()
            };
            self.store_to_flags(b, addr, raw, bits, flags);
            Ok(())
        } else {
            Err("store to non-lvalue".into())
        }
    }

    // AIWN: declared parameter types cache (see `declared_sig`).  A compile
    // may contain dozens of calls to the same symbol; look it up once.
    fn declared(&mut self, name: &[u8]) -> Vec<i32> {
        if let Some(v) = self.declared.get(name) {
            return v.clone();
        }
        let v = declared_sig(name);
        self.declared.insert(name.to_vec(), v.clone());
        v
    }

    // AIWN: HolyC returns an F64 as an I64 bit pattern in RAX, but host-ABI
    // callers read F64 results from XMM0.  Publish both: the function's
    // signature has I64 as its first result (RAX) and, for declared F64
    // functions, F64 as its second result (XMM0).
    fn emit_return(&mut self, b: &mut FunctionBuilder, bits: Value) {
        self.restore_pinned(b);
        if self.ret_f64 {
            let f = self.bits_to_f64(b, bits);
            b.ins().return_(&[bits, f]);
        } else {
            b.ins().return_(&[bits]);
        }
    }

    // AIWN: SysV requires AL = the number of vector registers used for a
    // variadic call; HolyC additionally carries its argument count in AH.
    // Emit `mov eax, imm32` right before the call so AX holds both bytes.
    // Cranelift has no variadic signature, so this is the minimal explicit
    // encoding of the two conventions in one register.  MAX_XMM_ARGS is a
    // compile-time ABI constant: 8 on SysV (XMM0-7), 4 on Win64 (XMM0-3).
    fn emit_ax_override(&self, b: &mut FunctionBuilder, argc: i64, vec_args: usize) {
        // Only x86-64 uses the SysV/Win64 AL/AH vector-count convention.
        // AAPCS64, RV64, and WASM pass argc/argv explicitly as normal arguments.
        #[cfg(target_arch = "x86_64")]
        {
            let argc = argc.clamp(0, 256) as u32;
            let vec = vec_args.min(MAX_FP_REG_ARGS) as u32;
            let ax = (argc << 8) | vec;
            let mut bytes = vec![0xb8]; // mov eax, imm32
            bytes.extend_from_slice(&ax.to_le_bytes());
            let c = b
                .func
                .dfg
                .constants
                .insert(cranelift_codegen::ir::ConstantData::from(bytes.as_slice()));
            // AIWN: the blob is a plain `mov eax,imm32`.  Mark RAX as clobbered so
            // Cranelift cannot keep a live value there across it: otherwise it
            // may copy the AX payload into an argument register after the blob
            // (e.g. `dc` of GrPrint3 becomes 0x100 and faults in the WM).
            b.ins().asm_bytes_clobber_rax(c);
        }
        #[cfg(not(target_arch = "x86_64"))]
        let _ = (b, argc, vec_args);
    }

    // Restore the incoming pinned-reg value saved in the prologue.  Must run
    // before every return because the pinned ISA excludes R15 from callee-save.
    fn restore_pinned(&self, b: &mut FunctionBuilder) {
        for &(slot, idx) in &self.saved_pinned {
            let addr = b.ins().stack_addr(types::I64, slot, 0);
            let v = b.ins().load(types::I64, MemFlagsData::new(), addr, 0);
            if cfg!(target_arch = "x86_64") && idx == 15 {
                b.ins().set_pinned_reg(v);
            } else {
                b.ins().set_pinned_reg_n(v, idx);
            }
        }
    }

    fn frame_addr(&mut self, b: &mut FunctionBuilder, off: i64) -> Value {
        if off == 0 {
            return self.frame_base;
        }
        let imm = b.ins().iconst(types::I64, off);
        b.ins().isub(self.frame_base, imm)
    }

    // AIWN: F64 frame slots live in SSA/XMM registers.  `store_to` mirrors
    // the value into the frame slot only once its address has escaped, so a
    // pointer or an inline-asm blob sees current bits and no ordinary F64
    // local pays a store/load round trip through a GPR.
    fn f64_frame_store(&mut self, b: &mut FunctionBuilder, off: i64, bits: Value) -> bool {
        let Some(&v) = self.f64_frame_vars.get(&off) else {
            return false;
        };
        let f = self.bits_to_f64(b, bits);
        b.def_var(v, f);
        if self.f64_frame_escaped.contains(&off) {
            let addr = self.frame_addr(b, off);
            self.store_to(b, addr, RT_F64, bits);
        }
        true
    }

    fn f64_frame_load(&mut self, b: &mut FunctionBuilder, off: i64) -> Option<Value> {
        let &v = self.f64_frame_vars.get(&off)?;
        let f = b.use_var(v);
        Some(self.f64_to_bits(b, f))
    }

    // AIWN: `&some_struct` exposes the whole object, not just the frame slot
    // named by the ADDR_OF operand.  Escape every F64 slot in the function so
    // a callee (or inline asm) writing through that pointer is observed.
    fn f64_frame_escape_all(&mut self, b: &mut FunctionBuilder) {
        let offs: Vec<i64> = self.f64_frame_vars.keys().copied().collect();
        for off in offs {
            self.f64_frame_escape(b, off);
        }
    }

    fn f64_frame_escape(&mut self, b: &mut FunctionBuilder, off: i64) {
        let Some(&v) = self.f64_frame_vars.get(&off) else {
            return;
        };
        if self.f64_frame_escaped.insert(off) {
            // Publish the value held in XMM so memory reads see it.
            let f = b.use_var(v);
            let bits = self.f64_to_bits(b, f);
            let addr = self.frame_addr(b, off);
            self.store_to(b, addr, RT_F64, bits);
        }
    }

    // Lazily allocate an 8-byte slot for an abstract IREG/FREG id.
    fn reg_addr(map: &mut HashMap<i64, StackSlot>, b: &mut FunctionBuilder, id: i64) -> Value {
        let slot = *map.entry(id).or_insert_with(|| scratch_slot(b, 8));
        b.ins().stack_addr(types::I64, slot, 0)
    }
    fn ireg_addr(&mut self, b: &mut FunctionBuilder, id: i64) -> Value {
        Self::reg_addr(&mut self.ireg_slots, b, id)
    }
    fn freg_addr(&mut self, b: &mut FunctionBuilder, id: i64) -> Value {
        Self::reg_addr(&mut self.freg_slots, b, id)
    }

    // IREG/FREG lvalues.  With AIWN_IREG_SSA=1 a pre-declared id becomes an
    // SSA Variable, letting Cranelift's regalloc give it a real register.
    // Otherwise (and for any id not pre-declared, e.g. an address-taken
    // local) it stays a stack slot, which is the conservative fallback.
    fn ireg_lvalue(&mut self, b: &mut FunctionBuilder, id: i64, raw: i32, origin: u32) -> Val {
        if !self.is_wasm_aot && id == PINNED_R15_ID && !cfg!(target_arch = "riscv64") {
            let slot = *self
                .ireg_slots
                .entry(id)
                .or_insert_with(|| scratch_slot(b, 8));
            return Val::pinned(slot, raw, origin);
        }
        if !self.is_wasm_aot
            && let Some(n) = regvar_reg(id)
        {
            // True reg var: value lives in physical Rn.  A shadow slot keeps
            // &i / debug working; reads/writes use the indexed pinned opcodes.
            // R15 shares the -1001 slot key with the Fs/Gs segment-load path
            // so a segment load clobbering R15 restores the same shadow value.
            let key = if n == 15 { PINNED_R15_ID } else { id };
            let slot = *self
                .ireg_slots
                .entry(key)
                .or_insert_with(|| scratch_slot(b, 8));
            return Val::pinned_n(slot, n, raw, origin);
        }
        if let Some(&v) = self.ireg_vars.get(&id) {
            Val::reg(v, raw, origin)
        } else {
            Val::lvalue(self.ireg_addr(b, id), raw, origin)
        }
    }
    fn freg_lvalue(&mut self, b: &mut FunctionBuilder, id: i64, raw: i32, origin: u32) -> Val {
        if let Some(&v) = self.freg_vars.get(&id) {
            Val::reg(v, raw, origin)
        } else {
            Val::lvalue(self.freg_addr(b, id), raw, origin)
        }
    }

    // Emit a direct `E8 rel32` call to an AOT "short" symbol.  Cranelift
    // reports a `Reloc::X86CallPCRel4`; the reloc loop registers a C-side
    // short ref on the disp32 field, which the AOT writer turns into an
    // IET_REL_I32 entry and FillInShortCalls patches to the real target.
    // This is what makes the disassembler show `CALL &HashFind+0x0000`
    // instead of an anonymous register-indirect call.
    fn call_short(
        &mut self,
        b: &mut FunctionBuilder,
        misc: *mut CCodeMisc,
        args: &[Value],
        sig: cranelift_codegen::ir::SigRef,
        stable_key: &str,
    ) -> Option<Value> {
        // AIWN: when the callee has a stable HolyC symbol name, put it in the
        // CLIF call name (hex-encoded: ExternalName::testcase is ASCII-only).
        // That name, not the AOT short-ref token, is the inliner's identity.
        // The short-ref symbol must still be registered per name below so the
        // AOT writer patches each disp32 site.
        let key = misc as usize;
        let name = if stable_key.is_empty() {
            // Reuse one synthetic name per CCodeMisc for unnamed calls.
            if let Some(n) = self.short_by_misc.get(&key) {
                n.clone()
            } else {
                let n: Rc<str> = format!("__shortcall_{}", self.short_syms.len()).into();
                self.short_syms.insert(n.clone(), misc);
                self.short_by_misc.insert(key, n.clone());
                n
            }
        } else {
            let n: Rc<str> = format!("__ishort_{}_{}", self.inline_call_seq, stable_key).into();
            self.inline_call_seq += 1;
            self.short_syms.insert(n.clone(), misc);
            n
        };
        let fref = direct_ref(b, &name, sig);
        let inst = b.ins().call(fref, args);
        first_result(b, inst)
    }

    fn label_block(&mut self, b: &mut FunctionBuilder, m: *mut CCodeMisc) -> Block {
        let key = m as usize;
        if let Some(x) = self.label_blocks.get(&key) {
            return *x;
        }
        let blk = b.create_block();
        self.label_blocks.insert(key, blk);
        blk
    }

    fn bits_to_f64(&mut self, b: &mut FunctionBuilder, v: Value) -> Value {
        // AIWN: if these bits were produced by `f64_to_bits`, the F64 SSA value
        // is already available -- reuse it instead of reinterpreting via GPR.
        if let Some(&f) = self.f64_of_bits.get(&v) {
            return f;
        }
        b.ins().bitcast(types::F64, MemFlagsData::new(), v)
    }
    //
    // Value of an operand viewed as an F64.  When the operand already is an
    // F64 this is the bit-preserving bitcast; otherwise the machine integer
    // is *converted* (fcvt), which is what mixed I64/F64 arithmetic needs.
    //
    fn as_f64(&mut self, b: &mut FunctionBuilder, v: Value, raw: i32) -> Value {
        if Backend::is_f64(raw) {
            self.bits_to_f64(b, v)
        } else {
            self.int_to_f64(b, v, raw)
        }
    }
    fn f64_to_bits(&mut self, b: &mut FunctionBuilder, v: Value) -> Value {
        let bits = b.ins().bitcast(types::I64, MemFlagsData::new(), v);
        // AIWN: remember the reverse mapping so a later `bits_to_f64` reuses `v`
        // and no GPR<->XMM `vmovq` round trip is emitted for a pure reinterp.
        self.f64_of_bits.insert(bits, v);
        bits
    }
    //
    // Box a float *result* back into the 64-bit word the destination raw type
    // expects.  When the destination is an F64 the word already is the double,
    // so this is the bit-preserving bitcast.  When it is an integer variable
    // the value must be *converted* -- `I64 m[16]; m[i] *= 2.5;` truncates to
    // 2.5*old, it does not reinterpret the double's bits (which is what
    // bitcast did, corrupting every HCRT2 4x4 matrix).
    //
    fn box_float(&mut self, b: &mut FunctionBuilder, v: Value, dest_raw: i32) -> Value {
        if Backend::is_f64(dest_raw) {
            self.f64_to_bits(b, v)
        } else {
            self.f64_to_int(b, v, dest_raw)
        }
    }
    // F64 `%` = a - trunc(a/b)*b, inline so AOT needs no reloc to host fmod.
    // The quotient uses a saturating I64 cast: supported for |a/b| <= 2^63
    // (see tests/t124_mod.HC for the boundary cases).
    fn fmod_inline(&mut self, b: &mut FunctionBuilder, a: Value, c: Value, dest_raw: i32) -> Value {
        let q = b.ins().fdiv(a, c);
        let qi = b.ins().fcvt_to_sint_sat(types::I64, q);
        let qf = b.ins().fcvt_from_sint(types::F64, qi);
        let prod = b.ins().fmul(qf, c);
        let rem = b.ins().fsub(a, prod);
        self.box_float(b, rem, dest_raw)
    }

    fn int_to_f64(&mut self, b: &mut FunctionBuilder, v: Value, raw: i32) -> Value {
        if raw_is_unsigned(raw) {
            b.ins().fcvt_from_uint(types::F64, v)
        } else {
            b.ins().fcvt_from_sint(types::F64, v)
        }
    }
    fn f64_to_int(&mut self, b: &mut FunctionBuilder, v: Value, raw: i32) -> Value {
        if raw_is_unsigned(raw) {
            b.ins().fcvt_to_uint_sat(types::I64, v)
        } else {
            b.ins().fcvt_to_sint_sat(types::I64, v)
        }
    }

    fn boolify(&mut self, b: &mut FunctionBuilder, v: &mut Val) -> Value {
        let bits = self.ensure_bits(b, v);
        if Backend::is_f64(v.raw) {
            let f = self.bits_to_f64(b, bits);
            let zero = b.ins().f64const(0.0);
            let c = b.ins().fcmp(FloatCC::NotEqual, f, zero);
            b.ins().uextend(types::I64, c)
        } else {
            let zero = b.ins().iconst(types::I64, 0);
            let c = b.ins().icmp(IntCC::NotEqual, bits, zero);
            b.ins().uextend(types::I64, c)
        }
    }

    //
    // BT/BTS/BTR/BTC and their locked LB* variants.
    //
    // x86 uses qword bit semantics: addr + (bit>>6)*8 and 1<<(bit&63),
    // exactly what `BT r/m64, r64` computes.  AArch64 uses BYTE semantics
    // (asm/miscAARCH64.s): addr + (bit>>3), mask = 1<<(bit&7), with
    // ldaxrb/stlxrb retry loops for the L variants.  Cranelift's I8
    // `atomic_rmw` lowers to exactly those acquire/release byte loops on
    // aarch64, so the same IR shape is faithful on both targets.
    //
    fn emit_bitstring(
        &mut self,
        b: &mut FunctionBuilder,
        addr: Value,
        bit: Value,
        ty: i32,
    ) -> Value {
        // which bit operation: 0 = test only, 1 = set, 2 = clear, 3 = complement
        let op: i32 = match ty {
            IC_BT => 0,
            IC_BTS | IC_LBTS => 1,
            IC_BTR | IC_LBTR => 2,
            _ => 3, // BTC / LBTC
        };
        let is_lock = matches!(ty, IC_LBTC | IC_LBTS | IC_LBTR);

        if cfg!(target_arch = "riscv64") {
            // stock asm/miscRISCV.s: align the address down to a 32-bit word,
            // fold (addr&3)*8 into the bit index, then use bit&31 and LR/AMO.W.
            // This is deliberately not the x86 qword BT fallback.
            let flags = MemFlagsData::new();
            let three = b.ins().iconst(types::I64, 3);
            let five = b.ins().iconst(types::I64, 5);
            let two = b.ins().iconst(types::I64, 2);
            let neg_four = b.ins().iconst(types::I64, -4);
            let thirty1 = b.ins().iconst(types::I64, 31);
            let one32 = b.ins().iconst(types::I32, 1);
            let zero32 = b.ins().iconst(types::I32, 0);
            let base = b.ins().band(addr, neg_four);
            let byte_in_word = b.ins().band(addr, three);
            let extra = b.ins().ishl(byte_in_word, three);
            let bit = b.ins().iadd(bit, extra);
            let word_index = b.ins().ushr(bit, five);
            let word_off = b.ins().ishl(word_index, two);
            let a2 = b.ins().iadd(base, word_off);
            let bitpos64 = b.ins().band(bit, thirty1);
            let bitpos = b.ins().ireduce(types::I32, bitpos64);
            let mask = b.ins().ishl(one32, bitpos);
            use cranelift_codegen::ir::AtomicRmwOp;
            if !is_lock {
                let word = b.ins().load(types::I32, flags, a2, 0);
                let oldbit = bit_test(b, word, mask, zero32);
                match op {
                    0 => {}
                    1 => {
                        let nv = b.ins().bor(word, mask);
                        b.ins().store(flags, nv, a2, 0);
                    }
                    2 => {
                        let nm = b.ins().bnot(mask);
                        let nv = b.ins().band(word, nm);
                        b.ins().store(flags, nv, a2, 0);
                    }
                    _ => {
                        let nv = b.ins().bxor(word, mask);
                        b.ins().store(flags, nv, a2, 0);
                    }
                }
                return oldbit;
            }
            let rmw = match op {
                1 => AtomicRmwOp::Or,
                2 => AtomicRmwOp::And,
                3 => AtomicRmwOp::Xor,
                _ => AtomicRmwOp::Or,
            };
            let input = match op {
                1 | 3 => mask,
                2 => b.ins().bnot(mask),
                _ => zero32,
            };
            let prev = b.ins().atomic_rmw(types::I32, flags, rmw, a2, input);
            return bit_test(b, prev, mask, zero32);
        }

        if cfg!(target_arch = "aarch64") || self.is_wasm_aot {
            // AIWN: byte-index semantics and I8 atomics (ldaxrb/stlxrb / wasm rmw8).
            let flags = MemFlagsData::new();
            let three = b.ins().iconst(types::I64, 3);
            let seven = b.ins().iconst(types::I64, 7);
            let one8 = b.ins().iconst(types::I8, 1);
            let zero8 = b.ins().iconst(types::I8, 0);
            let byteoff = b.ins().ushr(bit, three);
            let a2 = b.ins().iadd(addr, byteoff);
            let bitpos64 = b.ins().band(bit, seven);
            let bitpos = b.ins().ireduce(types::I8, bitpos64);
            let mask8 = b.ins().ishl(one8, bitpos);
            use cranelift_codegen::ir::AtomicRmwOp;
            if !is_lock {
                let byte = b.ins().load(types::I8, flags, a2, 0);
                let oldbit = bit_test(b, byte, mask8, zero8);
                match op {
                    0 => {}
                    1 => {
                        let nv = b.ins().bor(byte, mask8);
                        b.ins().store(flags, nv, a2, 0);
                    }
                    2 => {
                        let nm = b.ins().bnot(mask8);
                        let nv = b.ins().band(byte, nm);
                        b.ins().store(flags, nv, a2, 0);
                    }
                    _ => {
                        let nv = b.ins().bxor(byte, mask8);
                        b.ins().store(flags, nv, a2, 0);
                    }
                }
                return oldbit;
            }
            let rmw = match op {
                1 => AtomicRmwOp::Or,
                2 => AtomicRmwOp::And,
                3 => AtomicRmwOp::Xor,
                _ => AtomicRmwOp::Or,
            };
            let input = match op {
                1 | 3 => mask8,
                2 => b.ins().bnot(mask8),
                _ => zero8,
            };
            let prev = b.ins().atomic_rmw(types::I8, flags, rmw, a2, input);
            return bit_test(b, prev, mask8, zero8);
        }

        let flags = MemFlagsData::new();
        let six = b.ins().iconst(types::I64, 6);
        let three = b.ins().iconst(types::I64, 3);
        let sixty3 = b.ins().iconst(types::I64, 63);
        let one = b.ins().iconst(types::I64, 1);
        let zero = b.ins().iconst(types::I64, 0);

        let qoff = b.ins().ushr(bit, six);
        let byteoff = b.ins().ishl(qoff, three);
        let a2 = b.ins().iadd(addr, byteoff);
        let bitpos = b.ins().band(bit, sixty3);
        let mask = b.ins().ishl(one, bitpos);

        if !is_lock {
            let word = b.ins().load(types::I64, flags, a2, 0);
            let oldbit = bit_test(b, word, mask, zero);
            match op {
                0 => {}
                1 => {
                    let nv = b.ins().bor(word, mask);
                    b.ins().store(flags, nv, a2, 0);
                }
                2 => {
                    let nm = b.ins().bnot(mask);
                    let nv = b.ins().band(word, nm);
                    b.ins().store(flags, nv, a2, 0);
                }
                _ => {
                    let nv = b.ins().bxor(word, mask);
                    b.ins().store(flags, nv, a2, 0);
                }
            }
            return oldbit;
        }

        //
        // Locked path.  `atomic_rmw` returns the value the location held
        // *before* the RMW, which is exactly what BT reports, so all four
        // locked forms read the old bit the same way.  IC_LBT is a pure test:
        // we `or` with zero, which is a genuine atomic read (the x86 LOCK
        // prefix makes even a no-modify access a bus transaction).
        //
        use cranelift_codegen::ir::AtomicRmwOp;
        let rmw = match op {
            1 => AtomicRmwOp::Or,
            2 => AtomicRmwOp::And,
            3 => AtomicRmwOp::Xor,
            _ => AtomicRmwOp::Or,
        };
        let input = match op {
            1 | 3 => mask,
            2 => b.ins().bnot(mask),
            _ => zero,
        };
        let prev = b.ins().atomic_rmw(types::I64, flags, rmw, a2, input);
        bit_test(b, prev, mask, zero)
    }

    fn build_sig(
        &mut self,
        b: &mut FunctionBuilder,
        n: usize,
        f64_args: Option<&[bool]>,
        ret_f64: bool,
    ) -> cranelift_codegen::ir::SigRef {
        self.build_sig_ex(b, n, f64_args, ret_f64, false)
    }

    // AIWN: `dual_ret` builds a HolyC function's own convention: the I64 bit
    // pattern is the first result (RAX) and, when `ret_f64`, an F64 second
    // result carries the same bits in XMM0.  Host-ABI calls (C imports and
    // helpers) keep a single F64/I64 result instead.
    fn build_sig_ex(
        &mut self,
        b: &mut FunctionBuilder,
        n: usize,
        f64_args: Option<&[bool]>,
        ret_f64: bool,
        dual_ret: bool,
    ) -> cranelift_codegen::ir::SigRef {
        let mut sig = Signature::new(self.call_conv);
        if let Some(fs) = f64_args {
            for &f in fs {
                sig.params
                    .push(AbiParam::new(if f { types::F64 } else { types::I64 }));
            }
        } else {
            for _ in 0..n {
                sig.params.push(AbiParam::new(types::I64));
            }
        }
        if dual_ret {
            sig.returns.push(AbiParam::new(types::I64));
            if ret_f64 {
                sig.returns.push(AbiParam::new(types::F64));
            }
        } else {
            sig.returns
                .push(AbiParam::new(if ret_f64 { types::F64 } else { types::I64 }));
        }
        b.import_signature(sig)
    }

    // Lower HolyC's MemCpy/MemSet/MemCmp calls (C imports) to Cranelift's
    // memory intrinsics.  The `emit_small_*` helpers take a compile-time size
    // and already fall back to the appropriate libc LibCall internally once
    // the copy/set/compare is too large, so no `size <= N` guard is needed.
    //
    // `cranelift-frontend`'s API has a `u64` size, not a dynamic `Value`: when
    // the HolyC IR node is an `IC_I64` constant we read it from the original
    // Val's `origin` (never from Cranelift's DFG).  For genuinely dynamic sizes
    // we emit the same libc call the fallback would have emitted.
    unsafe fn mem_intrinsic(
        &mut self,
        b: &mut FunctionBuilder,
        isa: &dyn cranelift_codegen::isa::TargetIsa,
        name: &str,
        args: &[Value],
        orig: &[Val],
        flat: &Ir<'_>,
    ) -> Option<Value> {
        let cfg = isa.frontend_config();
        let const_arg = |idx: usize, allow_chr: bool| -> Option<i64> {
            let o = orig.get(idx)?.origin;
            if o == CL_NODE_NONE {
                return None;
            }
            let nd = &flat[o as usize];
            if nd.op == IC_I64 || (allow_chr && nd.op == IC_CHR) {
                Some(nd.integer as i64)
            } else {
                None
            }
        };
        let const_size = |idx: usize| -> Option<u64> {
            const_arg(idx, false).filter(|&s| s >= 0).map(|s| s as u64)
        };
        match name {
            "MemCpy" => {
                if args.len() >= 3 {
                    if let Some(sz) = const_size(2) {
                        // HolyC's MemCpy wraps libc memmove (overlap allowed),
                        // so request the overlapping-safe lowering.
                        b.emit_small_memory_copy(
                            cfg,
                            args[0],
                            args[1],
                            sz,
                            1,
                            1,
                            false,
                            MemFlagsData::new(),
                        );
                    } else {
                        b.call_memmove(cfg, args[0], args[1], args[2]);
                    }
                    return Some(args[0]);
                }
            }
            "MemSet" => {
                if args.len() >= 3 {
                    if let (Some(sz), Some(c)) = (const_size(2), const_arg(1, true))
                        && (0..=255).contains(&c)
                    {
                        b.emit_small_memset(cfg, args[0], c as u8, sz, 1, MemFlagsData::new());
                        return Some(args[0]);
                    }
                    let ch8 = b.ins().ireduce(types::I8, args[1]);
                    b.call_memset(cfg, args[0], ch8, args[2]);
                    return Some(args[0]);
                }
            }
            "MemCmp" => {
                if args.len() >= 3 {
                    // `emit_small_memory_compare` yields an I8 boolean; widen
                    // it to HolyC's I64 result.  `NotEqual` keeps memcmp's
                    // truthiness (0 when equal, nonzero when different).
                    let cmp = if let Some(sz) = const_size(2) {
                        b.emit_small_memory_compare(
                            cfg,
                            IntCC::NotEqual,
                            args[0],
                            args[1],
                            sz,
                            std::num::NonZeroU8::new(1).unwrap(),
                            std::num::NonZeroU8::new(1).unwrap(),
                            MemFlagsData::new(),
                        )
                    } else {
                        let raw = b.call_memcmp(cfg, args[0], args[1], args[2]);
                        b.ins().icmp_imm_s(IntCC::NotEqual, raw, 0)
                    };
                    return Some(b.ins().uextend(types::I64, cmp));
                }
            }
            "MemMove" if args.len() >= 3 => {
                if let Some(sz) = const_size(2) {
                    b.emit_small_memory_copy(
                        cfg,
                        args[0],
                        args[1],
                        sz,
                        1,
                        1,
                        false,
                        MemFlagsData::new(),
                    );
                } else {
                    b.call_memmove(cfg, args[0], args[1], args[2]);
                }
                return Some(args[0]);
            }
            _ => {}
        }
        None
    }

    fn call_addr(
        &mut self,
        b: &mut FunctionBuilder,
        addr: Value,
        args: &[Value],
        sig: cranelift_codegen::ir::SigRef,
    ) -> Option<Value> {
        let inst = b.ins().call_indirect(sig, addr, args);
        first_result(b, inst)
    }

    fn wasm_intrinsic_call(
        &mut self,
        b: &mut FunctionBuilder,
        name: &str,
        args: &[Value],
    ) -> Value {
        let mut sig = Signature::new(self.call_conv);
        for _ in args {
            sig.params.push(AbiParam::new(types::I64));
        }
        sig.returns.push(AbiParam::new(types::I64));
        let sig_ref = b.import_signature(sig);
        let func_ref = b.import_function(cranelift_codegen::ir::ExtFuncData {
            name: ExternalName::testcase(name),
            signature: sig_ref,
            colocated: false,
            patchable: false,
        });
        let inst = b.ins().call(func_ref, args);
        first_result(b, inst).unwrap()
    }

    fn wasm_short_symbol(&mut self, m: *mut CCodeMisc) -> Rc<str> {
        let key = m as usize;
        if let Some(existing) = self.wasm_short_syms.get(&key) {
            return existing.clone();
        }
        let idx = self.data.len();
        let name = self.add_data(vec![0u8; 8], 8, None);
        self.wasm_short_syms.insert(key, name.clone());
        self.wasm_short_slots.push((idx, m));
        name
    }

    // HolyC Fs/Gs access is a segment-relative load.  With the forked
    // Cranelift this is a first-class CLIF instruction that lowers directly
    // to `mov dst, gs:[off]` -- no movabs placeholder, no post-link byte
    // patching, and no sequence-point/egraph workaround.  On Linux/FreeBSD/
    // Windows both HolyFs and HolyGs live in GS; OpenBSD/NetBSD use FS for
    // HolyGs (handled by the emitter's segment prefix).
    fn fsgs_load(&mut self, b: &mut FunctionBuilder, _is_gs: bool, off: i64) -> Value {
        if cfg!(target_arch = "riscv64") {
            // RISC-V SysV reserves tp (x4) for native TLS.  GetHoly{Fs,Gs}Ptr
            // return the byte offset of their __thread pointer slots from tp.
            // Load through reserved t4 (x29), then expose it as an SSA value.
            assert!((-2048..2048).contains(&off), "RV64 TLS offset out of range");
            let insn = ((off as u32) << 20)
                | (4u32 << 15)
                | (3u32 << 12)
                | ((TLS_SCRATCH_REG as u32) << 7)
                | 0x03;
            let c = b
                .func
                .dfg
                .constants
                .insert(cranelift_codegen::ir::ConstantData::from(insn.to_le_bytes().as_slice()));
            b.ins().asm_bytes(c);
            return b.ins().get_pinned_reg_n(types::I64, TLS_SCRATCH_REG as i64);
        }
        if cfg!(target_arch = "aarch64") {
            // Stock AArch64 semantics (stock-aiwnios/c/arm_backend.c:4472-4505):
            // x28 is the base of the per-thread __fsgs[2] array; `off` selects
            // slot 0 (Fs/CTask*) or 1 (Gs/CCPU*), and the loaded word is the
            // pointer.  The fork's raw asm writes pinned scratch x9, which is
            // then read as an SSA value with get_pinned_reg_n.
            // 64-bit unsigned-offset LDR: 0xf9400000 | (imm12 << 10) | (Rn << 5) | Rt
            let imm = (off as u32 / 8) & 0xfff;
            let insn: u32 =
                0xf940_0000u32 | (imm << 10) | (u32::from(arch::TLS_REG) << 5) | u32::from(TLS_SCRATCH_REG);
            let c = b
                .func
                .dfg
                .constants
                .insert(cranelift_codegen::ir::ConstantData::from(insn.to_le_bytes().as_slice()));
            b.ins().asm_bytes(c);
            return b.ins().get_pinned_reg_n(types::I64, TLS_SCRATCH_REG as i64);
        }
        // Proper Fs/Gs load via the fork: emit `mov r15, gs:[off]` with the
        // working asm_bytes instruction, then read R15 with get_pinned_reg.
        // This gives Cranelift a real SSA value with no movabs placeholder or
        // post-link byte patching.  R15 is reserved in functions with Fs/Gs
        // (has_pinned above), and saved/restored at the function boundary.
        let mut bytes = vec![
            0x65, // GS segment prefix (Linux/Windows; both HolyFs/Gs use GS)
            0x4c, 0x8b, // REX.WR + MOV r64, r/m64
            0x3c, 0x25, // ModRM reg=R15, rm=SIB; SIB base=disp32
        ];
        bytes.extend_from_slice(&(off as u32).to_le_bytes());
        let c = b
            .func
            .dfg
            .constants
            .insert(cranelift_codegen::ir::ConstantData::from(bytes.as_slice()));
        b.ins().asm_bytes(c);
        let v = b.ins().get_pinned_reg(types::I64);
        // If this function also has a `reg R15` local, restore its value from
        // the shadow slot after the segment load clobbered the pinned register.
        if let Some(&slot) = self.ireg_slots.get(&PINNED_R15_ID) {
            let addr = b.ins().stack_addr(types::I64, slot, 0);
            let rv = b.ins().load(types::I64, MemFlagsData::new(), addr, 0);
            b.ins().set_pinned_reg(rv);
        }
        v
    }

    // Emit a *direct* call (`E8 rel32`) to a known code-heap address.  Only
    // call this for addresses inside [0, 2GiB): the code heap is mapped with
    // MAP_32BIT, so any two code addresses are within signed-32-bit range of
    // each other, while host C functions (0x55...) are not.
    fn call_known(
        &mut self,
        b: &mut FunctionBuilder,
        addr: usize,
        args: &[Value],
        sig: cranelift_codegen::ir::SigRef,
        stable_key: &str,
    ) -> Option<Value> {
        if addr as u64 >= 0x8000_0000 {
            // AIWN: Cranelift's inliner only visits direct `call`
            // instructions; a host address (C import / helper thunk) stays an
            // indirect call and therefore a call.  Such callees have no
            // HolyC CLIF body to inline anyway.
            let v = b.ins().iconst(types::I64, addr as i64);
            return self.call_addr(b, v, args, sig);
        }
        let name = if stable_key.is_empty() {
            if !self.call_names.contains_key(&addr) {
                let n = format!("__call_{}_{}", addr, self.call_targets.len());
                self.call_targets.insert(n.clone(), addr);
                self.call_names.insert(addr, n);
            }
            self.call_names[&addr].clone()
        } else {
            // AIWN: a fresh per-site CLIF name carrying the stable symbol; the
            // serial is a relocation key only, never used to identify a
            // callee.  Anonymous address-derived names stay for calls whose
            // HolyC symbol is not present in the IR.
            let n = format!("__icall_{}_{}", self.inline_call_seq, stable_key);
            self.inline_call_seq += 1;
            self.call_targets.insert(n.clone(), addr);
            n
        };
        let fref = direct_ref(b, &name, sig);
        let inst = b.ins().call(fref, args);
        first_result(b, inst)
    }
}

// A colocated, non-patchable FuncRef -- the shape every direct call in this
// backend uses (short calls, known code-heap targets, asm blob wrappers).
#[inline]
fn direct_ref(
    b: &mut FunctionBuilder,
    name: &str,
    sig: cranelift_codegen::ir::SigRef,
) -> cranelift_codegen::ir::FuncRef {
    b.import_function(cranelift_codegen::ir::ExtFuncData {
        name: ExternalName::testcase(name),
        signature: sig,
        colocated: true,
        patchable: false,
    })
}

// BT-style boolean: is any bit of `word & mask` set?  Shared by the plain
// load/modify/store and the atomic RMW paths in emit_bitstring.
#[inline]
fn bit_test(b: &mut FunctionBuilder, word: Value, mask: Value, zero: Value) -> Value {
    let masked = b.ins().band(word, mask);
    let c = b.ins().icmp(IntCC::NotEqual, masked, zero);
    b.ins().uextend(types::I64, c)
}

// A call's first result, if it has one (HolyC functions return exactly one i64).
#[inline]
fn first_result(b: &mut FunctionBuilder, inst: cranelift_codegen::ir::Inst) -> Option<Value> {
    let res = b.inst_results(inst);
    if res.is_empty() { None } else { Some(res[0]) }
}

// A 16-byte-aligned scratch slot holding n i64 arguments.
#[inline]
fn arg_array_slot(b: &mut FunctionBuilder, n: usize) -> StackSlot {
    scratch_slot(b, ((n.max(1) * 8) as u32 + 15) & !15)
}

// Every scratch slot this backend creates is 8-byte aligned (align log2 = 3).
#[inline]
fn scratch_slot(b: &mut FunctionBuilder, size: u32) -> StackSlot {
    b.create_sized_stack_slot(cranelift_codegen::ir::StackSlotData::new(
        cranelift_codegen::ir::StackSlotKind::ExplicitSlot,
        size,
        3,
    ))
}

fn raw_is_unsigned(raw: i32) -> bool {
    raw == RT_U8I || raw == RT_U16I || raw == RT_U32I || raw == RT_U64I || raw == RT_PTR
}

// Atomic RMWs must use a memory width matching the HolyC raw type.
fn atomic_type(raw: i32) -> cranelift_codegen::ir::Type {
    match raw {
        RT_I8I | RT_U8I => types::I8,
        RT_I16I | RT_U16I => types::I16,
        RT_I32I | RT_U32I => types::I32,
        _ => types::I64,
    }
}

// One atomic RMW, widened back to the I64 bit pattern the IR expects (sign or
// zero extension per the raw type).  Shared by `lock x op= y` and `lock x++`.
fn atomic_rmw_widen(
    b: &mut FunctionBuilder,
    raw: i32,
    addr: Value,
    op: cranelift_codegen::ir::AtomicRmwOp,
    val: Value,
) -> Value {
    let ty = atomic_type(raw);
    let narrow = if ty == types::I64 {
        val
    } else {
        b.ins().ireduce(ty, val)
    };
    let prev = b
        .ins()
        .atomic_rmw(ty, MemFlagsData::new(), op, addr, narrow);
    match ty {
        types::I8 if raw == RT_I8I => b.ins().sextend(types::I64, prev),
        types::I8 => b.ins().uextend(types::I64, prev),
        types::I16 if raw == RT_I16I => b.ins().sextend(types::I64, prev),
        types::I16 => b.ins().uextend(types::I64, prev),
        types::I32 if raw == RT_I32I => b.ins().sextend(types::I64, prev),
        types::I32 => b.ins().uextend(types::I64, prev),
        _ => prev,
    }
}

// HolyC strings are CP437, not UTF-8: every byte in 0x80..=0xFF is a valid
// character (π is 0xE3, Θ is 0xE9, Φ is 0xE8, ...).  `to_string_lossy()` would
// turn each of those bytes into U+FFFD, which makes a CP437 symbol name unusable
// as a Rust/Cranelift identifier and corrupts diagnostics.  Decode the high half
// with the standard IBM CP437 table instead; ASCII passes through unchanged.
fn cp437_to_utf8(bytes: &[u8]) -> String {
    // Indexed by byte - 0x80, straight out of the CP437 character ROM.
    const HIGH: [char; 128] = [
        '\u{00C7}', '\u{00FC}', '\u{00E9}', '\u{00E2}', '\u{00E4}', '\u{00E0}', '\u{00E5}',
        '\u{00E7}', '\u{00EA}', '\u{00EB}', '\u{00E8}', '\u{00EF}', '\u{00EE}', '\u{00EC}',
        '\u{00C4}', '\u{00C5}', '\u{00C9}', '\u{00E6}', '\u{00C6}', '\u{00F4}', '\u{00F6}',
        '\u{00F2}', '\u{00FB}', '\u{00F9}', '\u{00FF}', '\u{00D6}', '\u{00DC}', '\u{00F8}',
        '\u{00A3}', '\u{00D8}', '\u{00D7}', '\u{0192}', '\u{00E1}', '\u{00ED}', '\u{00F3}',
        '\u{00FA}', '\u{00F1}', '\u{00D1}', '\u{00AA}', '\u{00BA}', '\u{00BF}', '\u{00AE}',
        '\u{00AC}', '\u{00BD}', '\u{00BC}', '\u{00A1}', '\u{00AB}', '\u{00BB}', '\u{2591}',
        '\u{2592}', '\u{2593}', '\u{2502}', '\u{2524}', '\u{2561}', '\u{2562}', '\u{2556}',
        '\u{2555}', '\u{2563}', '\u{2551}', '\u{2557}', '\u{255D}', '\u{255C}', '\u{255B}',
        '\u{2510}', '\u{2514}', '\u{2534}', '\u{252C}', '\u{251C}', '\u{2500}', '\u{253C}',
        '\u{255E}', '\u{255F}', '\u{255A}', '\u{2554}', '\u{2569}', '\u{2566}', '\u{2560}',
        '\u{2550}', '\u{256C}', '\u{2567}', '\u{2568}', '\u{2564}', '\u{2565}', '\u{2559}',
        '\u{2558}', '\u{2552}', '\u{2553}', '\u{256B}', '\u{256A}', '\u{2518}', '\u{250C}',
        '\u{2588}', '\u{2584}', '\u{258C}', '\u{2590}', '\u{2580}', '\u{03B1}', '\u{00DF}',
        '\u{0393}', '\u{03C0}', '\u{03A3}', '\u{03C3}', '\u{00B5}', '\u{03C4}', '\u{03A6}',
        '\u{0398}', '\u{03A9}', '\u{03B4}', '\u{221E}', '\u{03C6}', '\u{03B5}', '\u{2229}',
        '\u{2261}', '\u{00B1}', '\u{2265}', '\u{2264}', '\u{2320}', '\u{2321}', '\u{00F7}',
        '\u{2248}', '\u{00B0}', '\u{2219}', '\u{00B7}', '\u{221A}', '\u{207F}', '\u{00B2}',
        '\u{25A0}', '\u{00A0}',
    ];
    let mut out = String::with_capacity(bytes.len());
    for &b in bytes {
        if b < 0x80 {
            out.push(b as char);
        } else {
            out.push(HIGH[(b - 0x80) as usize]);
        }
    }
    out
}

// Raw CP437 bytes for names that go *back* into C: CL_RelocMiscForName,
// CL_SymValByName, CL_FunArityByName, CL_FunVargsByName, etc. all hash the
// unmodified byte string.  Encoding a CP437 name to UTF-8 on that path would
// make the lookup miss.  Never run these bytes through cp437_to_utf8().
unsafe fn cstr_bytes<'a>(p: *const c_char) -> &'a [u8] {
    if p.is_null() {
        return &[];
    }
    std::ffi::CStr::from_ptr(p).to_bytes()
}

// CP437-decoded form, for Rust-side identifiers (Cranelift ExternalNames,
// debug names) and diagnostics.
unsafe fn cstr(p: *const c_char) -> String {
    cp437_to_utf8(cstr_bytes(p))
}

// The HolyC frontend lowers a C import to an `IC_I64` immediate holding its
// FFI-thunk address (there is no `IC_GLOBAL` node), so the `is_cimport` test
// in the CALL arm never sees MemCpy/MemSet/MemCmp from runtime JIT compiles.
// Resolve their thunk addresses once and use them to give those calls the
// same small-size inline lowering the C frontend already gets.
fn mem_builtin_name(addr: usize) -> Option<&'static str> {
    use std::sync::OnceLock;
    static ADDRS: OnceLock<[(usize, &'static str); 3]> = OnceLock::new();
    let addrs = ADDRS.get_or_init(|| {
        let mut out = [(0usize, ""); 3];
        for (slot, name) in out.iter_mut().zip(["MemCpy", "MemSet", "MemCmp"]) {
            let cs = std::ffi::CString::new(name).unwrap();
            *slot = (unsafe { CL_SymValByName(cs.as_ptr()) } as usize, name);
        }
        out
    });
    addrs
        .iter()
        .find(|&&(a, _)| a != 0 && a == addr)
        .map(|&(_, n)| n)
}

fn rpn_arity(ty: i32, len: i64) -> (usize, usize) {
    match ty {
        IC_I64 | IC_F64 | IC_STR | IC_CHR | IC_STATIC | IC_BASE_PTR | IC_IREG | IC_FREG
        | IC_GLOBAL | IC_RELOC | IC_SHORT_ADDR => (0, 1),
        IC_NOP | __IC_SET_FRAME_SIZE | IC_SUB_PROLOG | __IC_SET_STATIC_DATA | __IC_STATICS_SIZE
        | IC_LABEL | IC_GOTO | IC_SUB_CALL | IC_SUB_RET | IC_LOCK | IC_RAW_BYTES => (0, 0),
        IC_RET | IC_GOTO_IF => (1, 0),
        __IC_ARG | IC_GET_VARGS_PTR => (1, 0),
        IC_BOUNDED_SWITCH | IC_UNBOUNDED_SWITCH => (1, 0),
        IC_CALL | __IC_CALL => ((len.max(0) as usize) + 1, 1),
        __IC_VARGS => (len.max(0) as usize, 1),
        IC_STORE => (2, 0),
        // unary
        IC_NEG | IC_POS | IC_LNOT | IC_BNOT | IC_TO_I64 | IC_TO_F64 | IC_TO_BOOL | IC_TYPECAST
        | IC_SQRT | IC_SQR | IC_SQR_I64 | IC_SQR_U64 | IC_ABS | IC_SIGN_I64 | IC_SIN | IC_COS
        | IC_TAN | IC_ATAN | IC_DEREF | IC_ADDR_OF | IC_POST_INC | IC_POST_DEC | IC_PRE_INC
        | IC_PRE_DEC | IC_LOAD | IC_FS | IC_GS => (1, 1),
        // binary
        _ => (2, 1),
    }
}

enum WasmExportRequest {
    Function { name: String, path: std::path::PathBuf, runtime: bool },
    AuditAot,
}

fn wasm_export_request() -> Option<&'static WasmExportRequest> {
    static EXPORT: OnceLock<Option<WasmExportRequest>> = OnceLock::new();
    EXPORT
        .get_or_init(|| {
            if std::env::var_os("AIWN_CL_WASM_AUDIT_AOT").is_some() {
                return Some(WasmExportRequest::AuditAot);
            }
            Some(WasmExportRequest::Function {
                name: std::env::var("AIWN_CL_WASM_FUNCTION").ok()?,
                path: std::env::var_os("AIWN_CL_WASM_OUTPUT")?.into(),
                runtime: std::env::var_os("AIWN_CL_WASM_RUNTIME").is_some(),
            })
        })
        .as_ref()
}

unsafe fn compile_impl(
    cc: *mut CCmpCtrl,
    res_sz: *mut i64,
    dbg_info: *mut *mut c_char,
    heap: *mut CHeapCtrl,
) -> Result<*mut c_void, String> {
    let mut info = FuncInfo {
        frame_size: 0,
        param_count: 0,
        is_vargs: 0,
        has_cur_fun: 0,
        strings_on_heap: 0,
        is_aot: 0,
    };
    CL_GetFuncInfo(cc, &mut info);
    // One FFI call borrows the compiler's CIRArray for this compile: no node
    // snapshot, no translation.  The chunk table and order list stay valid
    // until the next build on this thread (compile_impl is guarded against
    // reentry).
    let flat_arr = unsafe { CL_IrArrayBuild(cc) };
    if flat_arr.order.is_null() || flat_arr.n_order <= 0 || flat_arr.chunks.is_null() {
        return Err("IR view empty".into());
    }
    let flat = Ir::from_arr(&flat_arr);
    // AIWN: statement/expression compiles have no `cur_fun` and no AOT
    // function name.  Give their debug lines a stable `__stmt_<line>` label;
    // this is display-only and never enters the inliner or the generated code.
    let mut stmt_line = 0i64;
    for i in 1..flat.len() {
        let l = flat[i].line as i64;
        if l > 0 && (stmt_line == 0 || l < stmt_line) {
            stmt_line = l;
        }
    }
    let cname0 = cstr(CL_CurFuncName(cc));
    let cname0 = if cname0.is_empty() {
        cstr(CL_AotFunName(cc))
    } else {
        cname0
    };
    let display_name = if cname0.is_empty() {
        format!("__stmt_{}", stmt_line)
    } else {
        cname0.clone()
    };
    if cl_debug() {
        eprintln!(
            "CL compile aot={} fun='{}' argc={}",
            info.is_aot, display_name, info.param_count
        );
    }

    // Reuse the Context, FunctionBuilderContext, ControlPlane and ISA across
    // the 27k+ compiles a bootstrap performs.  Cranelift documents these as
    // reusable: clear()/finalize() reset state while keeping the scratch
    // allocations.  Building all four fresh per function was measurable waste.
    let state = reuse_state();
    let _guard = ReuseGuard;
    let want_verify = verify_code();
    let want_opt = if info.is_aot != 0 {
        AOT_OPT_LEVEL.load(Ordering::Relaxed)
    } else {
        JIT_OPT_LEVEL.load(Ordering::Relaxed)
    };
    let is_wasm_aot = info.is_aot != 0 && wasm_export::aot_bundle_active();
    let is_wasm_target = cfg!(target_family = "wasm") || is_wasm_aot;
    // Detect a HolyC `reg R15` local: the frontend lowers it to IC_IREG with
    // PINNED_R15_ID.  Such functions use a separate ISA with enable_pinned_reg
    // so R15 is reserved and get/set_pinned_reg are legal; normal functions
    // keep the stock ISA with R15 fully allocatable.
    let mut has_pinned = false;
    // Collect distinct physical GPRs used by `reg Rn` proxy vars.  Each gets a
    // frame slot plus sync in the inline-asm blob prologue/epilogue.
    let mut regvar_regs: Vec<u8> = Vec::new();
    if !is_wasm_target {
        for i in 1..flat.len() {
            let n = &flat[i];
            if n.op == IC_IREG || n.op == IC_FREG {
                if n.integer as i64 == PINNED_R15_ID {
                    // On x86 R15 is the legacy single pin.  On AArch64 Cranelift's
                    // single pinned register is x21, chosen by arch.rs.
                    if cfg!(target_arch = "x86_64") {
                        has_pinned = true;
                    } else if let Some(r) = regvar_reg(n.integer as i64)
                        && !regvar_regs.contains(&r)
                    {
                        regvar_regs.push(r);
                    }
                }
                if let Some(r) = regvar_reg(n.integer as i64)
                    && !regvar_regs.contains(&r)
                {
                    regvar_regs.push(r);
                }
            } else if n.op == IC_FS || n.op == IC_GS {
                if cfg!(target_arch = "x86_64") {
                    has_pinned = true;
                } else if !regvar_regs.contains(&TLS_SCRATCH_REG) {
                    // Raw asm writes a reserved scratch GPR, then get_pinned_reg_n
                    // turns it into an SSA value.  RV64 uses t4 (x29), AArch64 x9.
                    regvar_regs.push(TLS_SCRATCH_REG);
                }
            }
        }
    }
    regvar_regs.sort_unstable();
    // Build the target's pin mask: reg vars plus the Fs/Gs scratch register.
    let mut pin_mask: u32 = 0;
    for &r in &regvar_regs {
        if r < 32 {
            pin_mask |= 1u32 << r;
        }
    }
    if has_pinned {
        pin_mask |= 1u32 << 15;
    }

    // `has_cur_fun != 0` identifies the C frontend (`c/`): this is the
    // bootstrap-only compiler that builds HCRT2.BIN, not the self-hosted
    // HolyC code generator in `Src/`.  Favour compile speed there -- the
    // generated code is a throwaway stage-0 compiler, not shipped runtime.
    let bootstrap_c = info.has_cur_fun != 0;
    let isa_key = (pin_mask, bootstrap_c, want_opt);

    // Embedded #exe statements can interleave JIT and AOT compiles. Keep an
    // ISA for each optimization level rather than rebuilding both on every
    // transition. The verifier flag is common to all cached ISAs.
    if state.verify != Some(want_verify) {
        state.isa_map.clear();
        state.verify = Some(want_verify);
    }
    let isa = if let Some(i) = state.isa_map.get(&isa_key) {
        i.clone()
    } else {
        let mut fb = settings::builder();
        fb.set("is_pic", "false").map_err(|e| e.to_string())?;
        fb.set("opt_level", opt_level_string(want_opt))
            .map_err(|e| e.to_string())?;
        fb.set("preserve_frame_pointers", "true")
            .map_err(|e| e.to_string())?;
        fb.set(
            "enable_verifier",
            if want_verify { "true" } else { "false" },
        )
        .map_err(|e| e.to_string())?;
        fb.set(
            "enable_pinned_reg",
            if pin_mask != 0 { "true" } else { "false" },
        )
        .map_err(|e| e.to_string())?;
        arch::configure_pinned_gprs(&mut fb, pin_mask)?;
        // These never help the HolyC runtime: no unwind tables are consumed,
        // and all code lives in a trusted in-process code heap.  Disable them
        // for every compile, including the self-hosted HCRT code generator.
        fb.set("unwind_info", "false").map_err(|e| e.to_string())?;
        fb.set("enable_heap_access_spectre_mitigation", "false")
            .map_err(|e| e.to_string())?;
        fb.set("enable_table_access_spectre_mitigation", "false")
            .map_err(|e| e.to_string())?;
        if bootstrap_c {
            // Only the throwaway stage-0 C compiler favours compile speed
            // over code quality; HCRT codegen keeps the backtracking allocator.
            fb.set("regalloc_algorithm", "single_pass")
                .map_err(|e| e.to_string())?;
        }
        let i: Arc<dyn cranelift_codegen::isa::TargetIsa> = native_builder()
            .map_err(|e| e.to_string())?
            .finish(settings::Flags::new(fb))
            .map_err(|e| e.to_string())?;
        state.isa_map.insert(isa_key, i.clone());
        i
    };
    let call_conv = isa.default_call_conv();
    check_target_abi(call_conv);
    let ctx = &mut state.ctx;
    ctx.clear();
    let fbctx = &mut state.fbctx;
    // AIWN: keep F64 frame locals/parameters in XMM registers.  The HolyC IR
    // addresses every scalar local as `FRAME(off)`; a bitcast to i64 followed
    // by a store/load and a bitcast back used to force a GPR<->XMM `movq`
    // round trip.  Map each purely-F64 frame slot to an SSA F64 Variable
    // instead.  Slots that are also referenced with another raw type stay in
    // memory (the inline-asm / address-taken escape paths are handled below).
    let mut f64_frame_offsets: Vec<i64> = Vec::new();
    {
        let mut bad: HashSet<i64> = HashSet::new();
        for i in 0..flat.len() {
            let nd = &flat[i];
            if nd.op == IC_BASE_PTR {
                let off = nd.integer as i64;
                if Backend::is_f64(nd.raw) {
                    if !f64_frame_offsets.contains(&off) && !bad.contains(&off) {
                        f64_frame_offsets.push(off);
                    }
                } else {
                    bad.insert(off);
                    f64_frame_offsets.retain(|&o| o != off);
                }
            }
        }
        f64_frame_offsets.sort_unstable();
    }

    // AIWN: type the function by its *declared* signature, not by the uniform
    // I64 HolyC IR.  F64 parameters live in XMM registers under the host ABI;
    // an F64 result is returned in XMM0 in addition to the I64 bits in RAX.
    let fun_name = cstr(CL_CurFuncName(cc));
    let fun_name = if fun_name.is_empty() {
        cstr(CL_AotFunName(cc))
    } else {
        fun_name
    };
    let mut declared_args = declared_sig(fun_name.as_bytes());
    if declared_args.len() < info.param_count.max(0) as usize {
        let ir_args = ir_declared(&flat, cc, &info);
        if declared_args.is_empty() {
            declared_args = ir_args;
        } else {
            while declared_args.len() < ir_args.len() {
                declared_args.push(ir_args[declared_args.len()]);
            }
        }
    }
    // AIWN: publish the I64 result bits in XMM0 for EVERY generated function
    // (see `Backend::ret_f64`).  The second result is harmless for I64 callers.
    let ret_f64 = true;
    let mut sig = Signature::new(call_conv);
    for i in 0..info.param_count {
        let raw = declared_args.get(i as usize).copied().unwrap_or(RT_I64I);
        sig.params.push(AbiParam::new(if Backend::is_f64(raw) {
            types::F64
        } else {
            types::I64
        }));
    }
    sig.returns.push(AbiParam::new(types::I64));
    if ret_f64 {
        sig.returns.push(AbiParam::new(types::F64));
    }
    ctx.func.signature = sig;

    // Determine the exact negative-offset span addressed through the frame
    // base.  Positive offsets (the C-frontend convention, frame_base - off)
    // cover the function's frame_size; OptPassMergeAddressOffsets can fold
    // pointer arithmetic onto IC_BASE_PTR nodes that addresses ABOVE the
    // base (negative offsets), so measure the real minimum instead of
    // reserving a blanket slab.
    let mut min_base_off: i64 = 0;
    {
        for r0 in 1..flat.len() as u32 {
            let nd0 = &flat[r0 as usize];
            if nd0.op == IC_BASE_PTR {
                let off = nd0.integer as i64;
                if off < min_base_off {
                    min_base_off = off;
                }
            }
        }
        if info.has_cur_fun == 0 {
            let n0 = CL_ProArgCount(cc);
            for i in 0..n0 {
                let argn0 = CL_ProArgIndex(cc, i);
                if argn0 == CL_NODE_NONE {
                    break;
                }
                // __IC_ARG destination is the preceding node in execution order.
                let dest0 = flat.prev_exec(argn0);
                if dest0 != CL_NODE_NONE {
                    let dn0 = &flat[dest0 as usize];
                    if dn0.op == IC_BASE_PTR {
                        let off = dn0.integer as i64;
                        if off < min_base_off {
                            min_base_off = off;
                        }
                    }
                }
            }
        }
    }
    let neg_span = (-min_base_off).max(0) as u32;
    // Layout: [frame_raw, frame_raw + frame_size) holds positive offsets.
    // The tail above frame_base holds negative offsets; +16 gives headroom
    // for an access exactly at frame_base and keeps the slot 16-aligned.
    // Reserve 16 bytes per proxy reg var in the tail above frame_base:
    // value slot at 16+16*idx, saved-incoming slot at 24+16*idx.
    let regvar_bytes = 16u32 * regvar_regs.len() as u32;
    let frame_bytes =
        (((info.frame_size.max(0) as u32) + neg_span + 16 + regvar_bytes + 15) & !15).max(16);
    let frame_slot = ctx
        .func
        .create_sized_stack_slot(cranelift_codegen::ir::StackSlotData::new(
            cranelift_codegen::ir::StackSlotKind::ExplicitSlot,
            frame_bytes,
            4,
        ));

    // HolyC treats every register used as a `reg Rn` variable as callee-saved:
    // stock saves the incoming value in the prologue and restores it before
    // every return, even for caller-saved GPRs such as R11.  Save every pinned
    // GPR (except the RSP/RBP stack pointers).  Create the save slots before
    // borrowing ctx.func with the FunctionBuilder.
    let pin_slots: Vec<(StackSlot, u8)> = (0u8..32)
        .filter(|&idx| (pin_mask & (1u32 << idx)) != 0 && arch::is_saveable_pin_reg(idx))
        .map(|idx| {
            (
                ctx.func
                    .create_sized_stack_slot(cranelift_codegen::ir::StackSlotData::new(
                        cranelift_codegen::ir::StackSlotKind::ExplicitSlot,
                        8,
                        3,
                    )),
                idx,
            )
        })
        .collect();

    let mut b = FunctionBuilder::new(&mut ctx.func, fbctx);
    let entry = b.create_block();
    b.append_block_params_for_function_params(entry);
    b.switch_to_block(entry);
    let params: Vec<Value> = b.block_params(entry).to_vec();
    let frame_raw = b.ins().stack_addr(types::I64, frame_slot, 0);
    let base_off = b.ins().iconst(types::I64, info.frame_size.max(0));
    let frame_base = b.ins().iadd(frame_raw, base_off);
    let sub_ret = b.declare_var(types::I64);
    let zero = b.ins().iconst(types::I64, 0);
    b.def_var(sub_ret, zero);
    let mut be = Backend {
        cc,
        strings_on_heap: info.strings_on_heap != 0,
        frame_base,
        ireg_slots: HashMap::new(),
        freg_slots: HashMap::new(),
        label_blocks: HashMap::new(),
        ireg_vars: HashMap::new(),
        freg_vars: HashMap::new(),
        f64_frame_vars: HashMap::new(),
        f64_frame_escaped: HashSet::new(),
        data: Vec::new(),
        data_by_name: HashMap::new(),
        str_syms: HashMap::new(),
        reloc_syms: HashMap::new(),
        sub_ret,
        sub_conts: HashMap::new(),
        sub_call_cont: HashMap::new(),
        sub_next: 0,
        argv_slot: None,
        data_seq: 0,
        statics_sym: None,
        statics_idx: usize::MAX,
        is_aot: info.is_aot != 0,
        is_wasm_aot: is_wasm_target,
        wasm_short_syms: HashMap::new(),
        wasm_short_slots: Vec::new(),
        short_syms: HashMap::new(),
        short_by_misc: HashMap::new(),
        short_seq: 0,
        jmp_tables: Vec::new(),
        call_targets: HashMap::new(),
        call_names: HashMap::new(),
        inline_call_seq: 0,
        saved_pinned: Vec::new(),
        regvar_regs,
        regvar_off_base: 16 + neg_span as i64,
        asm_relocs: Vec::new(),
        asm_frame_delta: 0,
        call_conv,
        ret_f64,
        declared: HashMap::new(),
        f64_of_bits: HashMap::new(),
        cimport_addr: HashMap::new(),
        arg_raw_addr: HashMap::new(),
    };

    // AIWN: declare every F64 frame slot at the entry block so `use_var` is
    // dominated in loops and on every branch.  Cranelift's regalloc keeps
    // these in XMM registers; the frame slot is only used if the address
    // escapes (see IC_ADDR_OF / inline-asm frame relocs).
    if !f64_frame_offsets.is_empty() {
        let fzero = b.ins().f64const(0.0);
        for &off in &f64_frame_offsets {
            let v = b.declare_var(types::F64);
            b.def_var(v, fzero);
            be.f64_frame_vars.insert(off, v);
        }
    }

    // Save the incoming values of all pinned callee-saved GPRs.
    for &(slot, idx) in &pin_slots {
        let addr = b.ins().stack_addr(types::I64, slot, 0);
        let v = if cfg!(target_arch = "x86_64") && idx == 15 {
            b.ins().get_pinned_reg(types::I64)
        } else {
            b.ins().get_pinned_reg_n(types::I64, idx as i64)
        };
        b.ins().store(MemFlagsData::new(), v, addr, 0);
    }
    be.saved_pinned = pin_slots;

    // Pre-declare SSA variables for every IREG/FREG id at function entry so
    // each use has a dominating definition (including loop headers).  Ids not
    // seen here fall back to the stack-slot mapping in ireg_lvalue/freg_lvalue.
    {
        let mut ids_i: Vec<i64> = Vec::new();
        let mut ids_f: Vec<i64> = Vec::new();
        for i in 0..flat.len() {
            let nd = &flat[i];
            let id = nd.integer as i64;
            match nd.op {
                IC_IREG if !ids_i.contains(&id) => ids_i.push(id),
                IC_FREG if !ids_f.contains(&id) => ids_f.push(id),
                _ => {}
            }
        }
        let zero = b.ins().iconst(types::I64, 0);
        for id in ids_i {
            let v = b.declare_var(types::I64);
            b.def_var(v, zero);
            be.ireg_vars.insert(id, v);
        }
        for id in ids_f {
            let v = b.declare_var(types::I64);
            b.def_var(v, zero);
            be.freg_vars.insert(id, v);
        }
    }

    // ---- prologue: put incoming params in their slots ----
    if info.has_cur_fun != 0 {
        for i in 0..info.param_count {
            let mut off: i64 = 0;
            let kind = CL_FunMemberSlot(cc, i, &mut off);
            let raw = CL_FunMemberRaw(cc, i);
            let dest = match kind {
                0 => Val::lvalue(be.frame_addr(&mut b, off), raw, 0),
                1 => be.ireg_lvalue(&mut b, off, raw, 0),
                2 => be.freg_lvalue(&mut b, off, raw, 0),
                _ => return Err(format!("bad member slot kind {} for arg {}", kind, i)),
            };
            let mut p = params[i as usize];
            // AIWN: an F64 parameter arrives in an XMM register.  Keep it in
            // the SSA F64 variable for its frame slot instead of bitcasting
            // to I64 and storing it to memory (a GPR round trip).
            let pf = if b.func.dfg.value_type(p) == types::F64 {
                Some(p)
            } else {
                None
            };
            if let Some(f) = pf {
                p = be.f64_to_bits(&mut b, f);
            }
            let ssa = match kind {
                0 => be.f64_frame_vars.get(&off).copied(),
                _ => None,
            };
            if let (Some(f), Some(v)) = (pf, ssa) {
                b.def_var(v, f);
            } else {
                be.store_lvalue(&mut b, &dest, raw, p)?;
            }
            if info.is_vargs != 0 && i == info.param_count - 1 {
                // Last member is argv: remember it for IC_GET_VARGS_PTR.
                let s = scratch_slot(&mut b, 8);
                let a = b.ins().stack_addr(types::I64, s, 0);
                b.ins().store(MemFlagsData::new(), p, a, 0);
                be.argv_slot = Some(s);
            }
        }
    } else {
        // HolyC frontend: program explicitly stores incoming args with __IC_ARG
        // and IC_GET_VARGS_PTR.  Their destination is the node preceding them
        // in execution order.
        let n = CL_ProArgCount(cc);
        if n != info.param_count {
            return Err(format!(
                "prologue arg mismatch {} vs {}",
                n, info.param_count
            ));
        }
        for i in 0..n {
            let argi = CL_ProArgIndex(cc, i);
            if argi == CL_NODE_NONE {
                return Err("prologue arg dest missing".into());
            }
            // destination is the preceding node in execution order
            let dest = flat.prev_exec(argi);
            if dest == CL_NODE_NONE {
                return Err("prologue arg dest out of range".into());
            }
            let dn = &flat[dest as usize];
            let dt = dn.op;
            let raw = dn.raw;
            let dest = match dt {
                IC_BASE_PTR => Val::lvalue(be.frame_addr(&mut b, dn.integer as i64), raw, 0),
                IC_IREG => be.ireg_lvalue(&mut b, dn.integer as i64, raw, 0),
                IC_FREG => be.freg_lvalue(&mut b, dn.integer as i64, raw, 0),
                _ => return Err(format!("unsupported prologue dest type {}", dt)),
            };
            let mut p = params[i as usize];
            let pf = if b.func.dfg.value_type(p) == types::F64 {
                Some(p)
            } else {
                None
            };
            if let Some(f) = pf {
                p = be.f64_to_bits(&mut b, f);
            }
            // AIWN: keep an F64 parameter in its frame slot's SSA variable.
            let ssa = if dt == IC_BASE_PTR {
                be.f64_frame_vars.get(&(dn.integer as i64)).copied()
            } else {
                None
            };
            let ssa_done = if let (Some(f), Some(v)) = (pf, ssa) {
                b.def_var(v, f);
                true
            } else {
                false
            };
            if flat[argi as usize].op == IC_GET_VARGS_PTR {
                let s = scratch_slot(&mut b, 8);
                let a = b.ins().stack_addr(types::I64, s, 0);
                b.ins().store(MemFlagsData::new(), p, a, 0);
                be.argv_slot = Some(s);
            }
            if !ssa_done {
                be.store_lvalue(&mut b, &dest, raw, p)?;
            }
        }
    }

    // CIRArray.order is the backend's execution-order node list; walk it
    // forward, skipping tombstoned slots exactly as the old snapshot did.
    let mut nodes: Vec<u32> = Vec::new();
    for e in 1..flat.len() as u32 {
        if flat.order[e as usize] != 0 {
            nodes.push(e);
        }
    }
    // FAST PATH: ~5000 of the 27k bootstrap compiles are a single IC_NOP
    // statement, which can only return 0.  Skip Cranelift entirely but
    // finalize the builder first so the reusable FunctionBuilderContext is
    // cleared for the next compile.
    if !is_wasm_target && nodes.len() == 1 && flat[nodes[0] as usize].op == IC_NOP {
        b.ins().trap(cranelift_codegen::ir::TrapCode::unwrap_user(1));
        b.seal_all_blocks();
        b.finalize(isa.frontend_config());
        let bytes = arch::NOP_STUB_BYTES;
        let total: i64 = bytes.len() as i64;
        let exec = CL_CodeAlloc(heap, total);
        if exec.is_null() {
            return Err("code allocation failed".into());
        }
        let wp = CL_CodeWritePtr(exec) as *mut u8;
        unsafe {
            ptr::copy_nonoverlapping(bytes.as_ptr(), wp, bytes.len());
            if !res_sz.is_null() {
                *res_sz = total;
            }
            if !dbg_info.is_null() {
                *dbg_info.add(0) = exec as *mut c_char;
            }
        }
        return Ok(exec);
    }

    // One pass over the execution-order nodes gathers SUB_CALL blocks, the
    // HolyC static area size, and the debug line range.  These were four
    // separate linear scans before; each node's fields are read once.
    let mut statics_size: i64 = 0;
    let mut dbg_min: i64 = 0;
    let mut dbg_max: i64 = 0;
    for &r in nodes.iter() {
        let nd = &flat[r as usize];
        if nd.op == IC_SUB_CALL {
            let id = be.sub_next;
            be.sub_next += 1;
            let blk = b.create_block();
            be.sub_conts.insert(id, blk);
            be.sub_call_cont.insert(r, (id, blk));
        }
        if nd.op == __IC_STATICS_SIZE {
            let sz = nd.integer as i64;
            if sz > statics_size {
                statics_size = sz;
            }
        }
        let ln = nd.line as i64;
        if ln != 0 {
            if dbg_min == 0 || ln < dbg_min {
                dbg_min = ln;
            }
            if ln > dbg_max {
                dbg_max = ln;
            }
        }
    }
    if statics_size > 0 {
        let name = be.add_data(vec![0u8; statics_size as usize], 8, None);
        be.statics_idx = be.data_by_name[&name];
        be.statics_sym = Some(name);
    }

    // Pre-scan short-circuit operators: find the execution-order range of the
    // RHS subtree for every && / || so we can skip it at runtime.
    // A label can be emitted more than once -- `default:` may appear several
    // times in one switch, and they all share one CCodeMisc.  Stock's x86
    // backend assigns `misc->addr = <here>` at every IC_LABEL, so the *last*
    // occurrence is the address every jump resolves to.  Mirror that: only the
    // last occurrence of a label fills its block, earlier ones are address
    // markers that leave the current block alone (code just falls through).
    let mut label_last: HashMap<usize, usize> = HashMap::new();
    for (idx, &r) in nodes.iter().enumerate() {
        if flat[r as usize].op == IC_LABEL {
            label_last.insert(flat[r as usize].misc() as usize, idx);
        }
    }
    let mut sc_pending: HashMap<usize, (usize, i32)> = HashMap::new();
    {
        let mut sim: Vec<usize> = Vec::new();
        for (idx, &r) in nodes.iter().enumerate() {
            let ty = flat[r as usize].op;
            let (pop, push) = rpn_arity(ty, flat[r as usize].length as i64);
            if (ty == IC_AND_AND || ty == IC_OR_OR) && sim.len() >= 2 {
                let rhs_start = *sim.last().unwrap();
                sc_pending.insert(rhs_start, (idx, ty));
            }
            if pop > 0 && pop <= sim.len() {
                let start = sim[sim.len() - pop];
                sim.truncate(sim.len() - pop);
                for _ in 0..push {
                    sim.push(start);
                }
            } else {
                for _ in 0..push {
                    sim.push(idx);
                }
            }
        }
    }

    // Chained relational comparisons: a < b < c == (a < b) && (b < c).
    // The old backend treats these specially; mark every comparison that is
    // the left operand of another relational comparison.
    let mut chain_links: HashSet<u32> = HashSet::new();
    for &r in nodes.iter() {
        let ty = flat[r as usize].op;
        if ty == IC_LT || ty == IC_GT || ty == IC_LE || ty == IC_GE {
            let nx = flat.prev_exec(r);
            let nxt = if nx == CL_NODE_NONE {
                CL_NODE_NONE
            } else {
                flat.link(flat[nx as usize].fwd)
            };
            if nxt != CL_NODE_NONE {
                let nt = flat[nxt as usize].op;
                if nt == IC_LT || nt == IC_GT || nt == IC_LE || nt == IC_GE {
                    let a1 = flat.link(flat[r as usize].arg1);
                    if a1 != CL_NODE_NONE {
                        chain_links.insert(a1);
                    }
                }
            }
        }
    }

    let mut sc_active: HashMap<usize, ScActive> = HashMap::new();
    let mut stack: Vec<Val> = Vec::new();
    let mut cur_block = entry;
    let mut terminated = false;
    let mut pending: Option<Block> = None;

    macro_rules! ensure_block {
        () => {
            if terminated {
                let blk = pending.take().unwrap_or_else(|| b.create_block());
                b.switch_to_block(blk);
                cur_block = blk;
                terminated = false;
                stack.clear();
            }
        };
    }

    for (idx, &node) in nodes.iter().enumerate() {
        let nd = &flat[node as usize];
        let ty = nd.op;
        let ln = nd.line;
        if ln != 0 {
            b.set_srcloc(SourceLoc::new(ln as u32));
        }
        // Finalize an active short-circuit RHS and merge its value.
        if let Some(active) = sc_active.remove(&idx) {
            let mut rv = stack.pop().ok_or("short-circuit rhs underflow")?;
            let rb = be.ensure_bits(&mut b, &mut rv);
            let zero = b.ins().iconst(types::I64, 0);
            let c = b.ins().icmp(IntCC::NotEqual, rb, zero);
            let r = b.ins().uextend(types::I64, c);
            b.ins().jump(active.after, &[BlockArg::Value(r)]);
            b.switch_to_block(active.after);
            cur_block = active.after;
            terminated = false;
            pending = None;
            let merged = b.block_params(active.after)[0];
            stack.push(Val::rvalue(merged, RT_I64I, node));
            continue;
        }
        // Enter a short-circuit RHS: branch around it when the LHS decides.
        if let Some((scidx, kind)) = sc_pending.remove(&idx) {
            let mut lhs = stack.pop().ok_or("short-circuit lhs underflow")?;
            let lb = be.ensure_bits(&mut b, &mut lhs);
            let zero = b.ins().iconst(types::I64, 0);
            let c = b.ins().icmp(IntCC::NotEqual, lb, zero);
            let rhs_blk = b.create_block();
            let skip_blk = b.create_block();
            let after = b.create_block();
            b.append_block_param(after, types::I64);
            if kind == IC_AND_AND {
                b.ins().brif(c, rhs_blk, &[], skip_blk, &[]);
            } else {
                b.ins().brif(c, skip_blk, &[], rhs_blk, &[]);
            }
            b.switch_to_block(skip_blk);
            let sv = b
                .ins()
                .iconst(types::I64, if kind == IC_AND_AND { 0 } else { 1 });
            b.ins().jump(after, &[BlockArg::Value(sv)]);
            b.switch_to_block(rhs_blk);
            cur_block = rhs_blk;
            terminated = false;
            pending = None;
            sc_active.insert(scidx, ScActive { after });
            // fall through and lower the first RHS node
        }
        if ty == IC_LABEL {
            let m = nd.misc() as *mut CCodeMisc;
            // One CCodeMisc can carry *several* IC_LABEL nodes: a `switch` with
            // a repeated `default:` (HolyC allows it and `PrsSwitch` only warns
            // -- "Repeat default in switch!") emits an IC_LABEL for each
            // occurrence, all sharing `lb_dft`.  Stock's x86 backend assigns
            // `misc->addr = bin + code_off` on every IC_LABEL, so the **last**
            // occurrence is the only one any jump resolves to and the earlier
            // ones are pure position markers that execution falls straight
            // through.  Mirror that: place the block at the last occurrence and
            // ignore the earlier ones (placing a second time would re-enter an
            // already-filled block, which the Cranelift verifier rejects with
            // "a terminator instruction was encountered before the end").
            if label_last.get(&(m as usize)) != Some(&idx) {
                continue;
            }
            let blk = be.label_block(&mut b, m);
            if terminated {
                if let Some(p) = pending.take() {
                    b.switch_to_block(p);
                    b.ins().jump(blk, &[]);
                }
            } else if cur_block != blk {
                // Already positioned in the label's block: fall through.
                // (Emitting the jump would be a self-loop and would leave the
                // block terminated with the following code appended to it.)
                b.ins().jump(blk, &[]);
            }
            if cur_block != blk {
                b.switch_to_block(blk);
                cur_block = blk;
            }
            stack.clear();
            terminated = false;
            pending = None;
            continue;
        }
        ensure_block!();

        match ty {
            IC_NOP | __IC_SET_FRAME_SIZE | __IC_ARG | IC_SUB_PROLOG | IC_LOCK => {}
            __IC_SET_STATIC_DATA => {
                let m = nd.misc() as *mut CCodeMisc;
                if be.statics_idx == usize::MAX {
                    return Err("__IC_SET_STATIC_DATA without statics area".into());
                }
                let off = CL_MiscInteger(m).max(0) as usize;
                let len = CL_MiscStrLen(m).max(0) as usize;
                let p = CL_MiscStr(m) as *const u8;
                if len != 0 {
                    let bytes = std::slice::from_raw_parts(p, len);
                    let dst = &mut be.data[be.statics_idx].bytes;
                    if off + len <= dst.len() {
                        dst[off..off + len].copy_from_slice(bytes);
                    } else {
                        return Err("__IC_SET_STATIC_DATA out of range".into());
                    }
                }
            }
            IC_I64 | IC_CHR => {
                // A constant's type comes from its *node kind*, exactly like
                // stock's backend (`ic_i64`/`ic_f64` force the raw type).
                // `AssignRawTypeToNode` can leave an IC_F64 constant tagged
                // RT_I64i (an integer 640/2 folded into an F64 context), and
                // treating that as an integer would fcvt the double's *bit
                // pattern* instead of using the double.  Likewise an IC_I64
                // that got folded in an F64 context is demoted here so the
                // backend never bitcasts an integer as a double.
                let raw = nd.raw;
                let raw = if raw == RT_F64 { RT_I64I } else { raw };
                let ip = nd.integer as i64;
                let v = b.ins().iconst(types::I64, ip);
                // A call callee is often an IC_I64 holding a JIT/HCRT function
                // or FFI-thunk address.  Mark any non-small positive address
                // as known (not just <2 GiB, because Linux/macOS AArch64 code
                // heaps live at 48-bit addresses) so `holyc` / `CL_FunArgRawByAddr`
                // / `CL_FunCImportKindByAddr` resolve its ABI; `call_known`
                // still uses register-indirect calls for >=2 GiB addresses.
                if ip >= 0x10000 && (ip as usize) != usize::MAX {
                    stack.push(Val::rvalue_known(v, raw, node, ip as usize));
                } else {
                    stack.push(Val::rvalue(v, raw, node));
                }
            }
            IC_F64 => {
                // AIWN: materialise F64 literals in XMM directly.  The I64
                // alias is kept for HolyC bit-reinterpretation casts, but
                // `to_f64` reuses this F64 value instead of a vmovq round trip.
                let f = b.ins().f64const(f64::from_bits(nd.integer));
                let bits = be.f64_to_bits(&mut b, f);
                stack.push(Val::rvalue(bits, RT_F64, node));
            }
            IC_STR => {
                let m = nd.misc() as *mut CCodeMisc;
                let raw = nd.raw;
                if be.strings_on_heap {
                    let p = CL_MiscStr(m) as i64;
                    CL_MiscStealStr(m);
                    stack.push(Val::rvalue(b.ins().iconst(types::I64, p), raw, node));
                } else {
                    let key = m as usize;
                    let name = if let Some(n) = be.str_syms.get(&key) {
                        n.clone()
                    } else {
                        let len = CL_MiscStrLen(m).max(1) as usize;
                        let p = CL_MiscStr(m) as *const u8;
                        let bytes = std::slice::from_raw_parts(p, len).to_vec();
                        let n = be.add_data(bytes, 1, None);
                        be.str_syms.insert(key, n.clone());
                        n
                    };
                    let addr = be.data_symbol(&mut b, &name);
                    stack.push(Val::rvalue(addr, raw, node));
                }
            }
            IC_BASE_PTR => {
                let off = nd.integer as i64;
                let addr = be.frame_addr(&mut b, off);
                stack.push(Val::frame_lvalue(addr, nd.raw, node, off));
            }
            IC_IREG => {
                stack.push(be.ireg_lvalue(&mut b, nd.integer as i64, nd.raw, node));
            }
            IC_FREG => {
                stack.push(be.freg_lvalue(&mut b, nd.integer as i64, nd.raw, node));
            }
            IC_STATIC => {
                let addr = b.ins().iconst(types::I64, nd.integer as i64);
                stack.push(Val::lvalue(addr, nd.raw, node));
            }
            __IC_STATIC_REF => {
                let name = be
                    .statics_sym
                    .clone()
                    .ok_or("__IC_STATIC_REF without statics area")?;
                let base = be.data_symbol(&mut b, &name);
                let off = nd.integer as i64;
                let addr = if off == 0 {
                    base
                } else {
                    let o = b.ins().iconst(types::I64, off);
                    b.ins().iadd(base, o)
                };
                stack.push(Val::lvalue(addr, nd.raw, node));
            }
            IC_GLOBAL => {
                let g = nd.misc() as *mut CHashGlblVar;
                let kind = CL_GlobalKind(g);
                match kind {
                    1 => {
                        let f = CL_GlobalPtr(g);
                        let raw = RT_FUNC;
                        // A known function address is usable directly whenever
                        // it is not null or INVALID_PTR.  `call_known` emits a
                        // direct rel32 call for low <2GiB x86-64 code-heap
                        // targets and a register-indirect call for high
                        // addresses (AArch64/RV64 JIT functions and host C
                        // imports).  Do NOT gate this on `< 0x8000_0000` or
                        // AArch64 JIT functions fall back to DoNothing slots.
                        if !f.is_null() && f as usize != usize::MAX {
                            stack.push(Val::rvalue_known(
                                b.ins().iconst(types::I64, f as i64),
                                raw,
                                node,
                                f as usize,
                            ));
                        } else {
                            let m = CL_GlobalRelocMisc(cc, g);
                            let name = be.reloc_symbol(m)?;
                            let slot = be.data_symbol(&mut b, &name);
                            let v = b.ins().load(types::I64, MemFlagsData::new(), slot, 0);
                            stack.push(Val::rvalue(v, raw, node));
                        }
                    }
                    2 => {
                        if cl_debug() {
                            eprintln!(
                                "GLBL-JIT name={:?} addr={:p} raw={}",
                                cstr(CL_GlobalName(g)),
                                CL_GlobalPtr(g),
                                CL_GlobalRawType(g)
                            );
                        }
                        if be.is_aot {
                            let m = CL_GlobalRelocMisc(cc, g);
                            let name = be.reloc_symbol(m)?;
                            let slot = be.data_symbol(&mut b, &name);
                            let addr = b.ins().load(types::I64, MemFlagsData::new(), slot, 0);
                            stack.push(Val::lvalue(addr, CL_GlobalRawType(g), node));
                        } else {
                            let p = CL_GlobalPtr(g);
                            if p.is_null() {
                                return Err(format!(
                                    "unresolved global '{}'",
                                    cstr(CL_GlobalName(g))
                                ));
                            }
                            let addr = b.ins().iconst(types::I64, p as i64);
                            stack.push(Val::lvalue(addr, CL_GlobalRawType(g), node));
                        }
                    }
                    _ => return Err("global kind unknown".into()),
                }
            }
            IC_RELOC => {
                let m = nd.misc() as *mut CCodeMisc;
                if !be.is_aot {
                    // JIT: mirror the stock backend — a symbol that is
                    // already defined gets its absolute address embedded
                    // directly; only undefined symbols (forward refs) use
                    // the patchable slot + CHashImport mechanism.
                    let raw = cstr_bytes(CL_RelocName(nd.misc() as *mut CCodeMisc));
                    if cl_debug() {
                        let nm = cp437_to_utf8(raw);
                        let p0 = if raw.is_empty() {
                            None
                        } else {
                            let cs0 = std::ffi::CString::new(raw).unwrap();
                            Some(unsafe { CL_SymValByName(cs0.as_ptr()) })
                        };
                        eprintln!("RELOC-JIT name={:?} symval={:?}", nm, p0);
                    }
                    if !raw.is_empty() {
                        let cs = std::ffi::CString::new(raw).unwrap();
                        let p = unsafe { CL_SymValByName(cs.as_ptr()) };
                        if !p.is_null() {
                            let mut v = b.ins().iconst(types::I64, p as i64);
                            if be.is_wasm_aot {
                                let addend = unsafe { CL_RelocAddend(m) };
                                if addend != 0 {
                                    let c = b.ins().iconst(types::I64, addend);
                                    v = b.ins().iadd(v, c);
                                }
                            }
                            let val = Val::rvalue(v, nd.raw, node);
                            stack.push(val);
                            continue;
                        }
                    }
                }
                let name = be.reloc_symbol(m)?;
                let slot = be.data_symbol(&mut b, &name);
                let mut v = b.ins().load(types::I64, MemFlagsData::new(), slot, 0);
                if be.is_wasm_aot {
                    let addend = unsafe { CL_RelocAddend(m) };
                    if addend != 0 {
                        let c = b.ins().iconst(types::I64, addend);
                        v = b.ins().iadd(v, c);
                    }
                }
                let val = Val::rvalue(v, nd.raw, node);
                stack.push(val);
            }
            IC_DEREF => {
                let mut src = stack.pop().ok_or("deref underflow")?;
                if nd.raw == RT_FUNC {
                    // Dereferencing a function pointer does not load code when
                    // the operand is storage for the pointer (e.g. `*fp`).
                    // An rvalue address, on the other hand, is the storage
                    // location itself (e.g. a function-pointer member).
                    if let Some(a) = src.addr {
                        let bits = be.ensure_bits(&mut b, &mut src);
                        stack.push(Val {
                            bits: Some(bits),
                            addr: Some(a),
                            var: None,
                            pinned: None,
                            pin_idx: None,
                            raw: RT_FUNC,
                            origin: node,
                            chain_hi: None,
                            chain_hi_raw: 0,
                            chain_bool: None,
                            frame_off: src.frame_off,
                            known_addr: src.known_addr,
                        });
                    } else {
                        let a = be.ensure_bits(&mut b, &mut src);
                        stack.push(Val::lvalue(a, RT_FUNC, node));
                    }
                } else {
                    let ptr = be.ensure_bits(&mut b, &mut src);
                    // Stock quirk repair: the Src compiler's IMM_I64->IMM_F64
                    // pass can hand us an F64 constant whose VALUE is the
                    // address to load from (the old backend's DerefToICArg →
                    // PutICArgIntoReg → ICMov materialized src->flt as a
                    // plain i64 in this exact situation).  When the operand
                    // is a non-negative integral F64 in userspace-pointer
                    // range, use its VALUE, not its bit pattern.
                    // NOTE: this applies regardless of the deref's own raw
                    // type — the operand is the address; the deref's raw type
                    // only decides the load width.
                    let src_nd = &flat[src.origin as usize];
                    if src_nd.op == IC_F64 {
                        let f = f64::from_bits(src_nd.integer);
                        if f.is_finite() && (65536.0..140737488355328.0).contains(&f) && f == f.trunc()
                        {
                            let addr = f as i64;
                            stack.push(Val::lvalue(
                                b.ins().iconst(types::I64, addr),
                                nd.raw,
                                node,
                            ));
                            continue;
                        }
                    }
                    stack.push(Val::lvalue(ptr, nd.raw, node));
                }
            }
            IC_ADDR_OF => {
                let src = stack.pop().ok_or("addr_of underflow")?;
                // AIWN: exposing the address of a local forces its F64 frame
                // slots back into memory; later stores mirror both copies.
                // A struct's fields have different offsets from `&struct`, so
                // escape the whole function's F64 frame state conservatively.
                if src.frame_off.is_some() {
                    be.f64_frame_escape_all(&mut b);
                }
                // A pinned reg var has no machine address, but it keeps a
                // shadow stack slot (written on every def) so `&i` works.
                let bits = if let Some(a) = src.addr {
                    a
                } else if let Some(slot) = src.pinned {
                    b.ins().stack_addr(types::I64, slot, 0)
                } else {
                    src.bits.ok_or("addr_of of value without address")?
                };
                stack.push(Val::rvalue(bits, nd.raw, node));
            }
            IC_COMMA => {
                let mut right = stack.pop().ok_or("comma underflow")?;
                let _left = stack.pop().ok_or("comma underflow")?;
                let bits = be.ensure_bits(&mut b, &mut right);
                stack.push(Val::rvalue(bits, nd.raw, node));
            }
            IC_EQ | IC_ADD_EQ | IC_SUB_EQ | IC_MUL_EQ | IC_DIV_EQ | IC_LSH_EQ | IC_RSH_EQ
            | IC_AND_EQ | IC_OR_EQ | IC_XOR_EQ | IC_MOD_EQ => {
                let mut right = stack.pop().ok_or("assign underflow rhs")?;
                let mut lhs = stack.pop().ok_or("assign underflow lhs")?;
                if lhs.addr.is_none()
                    && lhs.bits.is_none()
                    && lhs.var.is_none()
                    && lhs.pinned.is_none()
                {
                    return Err(format!(
                        "assignment to non-lvalue in {} (node type {}, raw {}, line {}, addr_of_prev={})",
                        cstr(CL_CurFuncName(cc)),
                        flat[lhs.origin as usize].op,
                        flat[lhs.origin as usize].raw,
                        flat[lhs.origin as usize].line,
                        lhs.bits.is_some()
                    ));
                }
                let lhs_raw = lhs.raw;
                let mut rbits = be.ensure_bits(&mut b, &mut right);
                // For plain `=` convert a mismatched F64/int rhs to the lhs
                // type once; both branches below use the same value.
                if ty == IC_EQ && Backend::is_f64(lhs_raw) != Backend::is_f64(right.raw) {
                    rbits = if Backend::is_f64(lhs_raw) {
                        be.int_to_f64(&mut b, rbits, right.raw)
                    } else {
                        let fv = be.bits_to_f64(&mut b, rbits);
                        be.f64_to_int(&mut b, fv, lhs_raw)
                    };
                }
                if lhs.var.is_some() || lhs.pinned.is_some() {
                    // SSA / pinned register lvalue: read-modify-write via
                    // ensure_bits + store_lvalue (which handles pins).
                    if ty != IC_EQ {
                        let old = be.ensure_bits(&mut b, &mut lhs);
                        rbits = be.compound_rhs(&mut b, ty, old, lhs_raw, rbits, right.raw)?;
                    }
                    be.store_lvalue(&mut b, &lhs, lhs_raw, rbits)?;
                } else {
                    match lhs.addr {
                        Some(addr) => {
                            if ty != IC_EQ
                                && nd.flags & ICF_LOCK_EXPR != 0
                                && !Backend::is_f64(lhs_raw)
                            {
                                // `lock glbl += x`: single atomic RMW.  Only the
                                // bit/logical/add ops have a LOCK-prefixed form.
                                use cranelift_codegen::ir::AtomicRmwOp;
                                let op = match ty {
                                    IC_ADD_EQ => Some(AtomicRmwOp::Add),
                                    IC_SUB_EQ => Some(AtomicRmwOp::Sub),
                                    IC_AND_EQ => Some(AtomicRmwOp::And),
                                    IC_OR_EQ => Some(AtomicRmwOp::Or),
                                    IC_XOR_EQ => Some(AtomicRmwOp::Xor),
                                    _ => None,
                                };
                                if let Some(op) = op {
                                    let prev64 = atomic_rmw_widen(&mut b, lhs_raw, addr, op, rbits);
                                    // The expression value of `a op= b` is the
                                    // new value, i.e. prev op rbits.
                                    rbits = match ty {
                                        IC_ADD_EQ => b.ins().iadd(prev64, rbits),
                                        IC_SUB_EQ => b.ins().isub(prev64, rbits),
                                        IC_AND_EQ => b.ins().band(prev64, rbits),
                                        IC_OR_EQ => b.ins().bor(prev64, rbits),
                                        _ => b.ins().bxor(prev64, rbits),
                                    };
                                    stack.push(Val::rvalue(rbits, lhs_raw, node));
                                    continue;
                                }
                            }
                            if ty != IC_EQ {
                                // AIWN: an F64 frame local is read from its XMM
                                // SSA variable; only escaped slots read memory.
                                let old = if Backend::is_f64(lhs_raw) && lhs.frame_off.is_some() {
                                    be.ensure_bits(&mut b, &mut lhs)
                                } else {
                                    be.load_from(&mut b, addr, lhs_raw)
                                };
                                rbits =
                                    be.compound_rhs(&mut b, ty, old, lhs_raw, rbits, right.raw)?;
                            }
                            // AIWN: keep the SSA/XMM value current; mirror to the
                            // frame slot only when the address escaped.
                            let ssa = if Backend::is_f64(lhs_raw) {
                                lhs.frame_off
                                    .map(|off| be.f64_frame_store(&mut b, off, rbits))
                                    .unwrap_or(false)
                            } else {
                                false
                            };
                            if !ssa {
                                be.store_to(&mut b, addr, lhs_raw, rbits);
                            }
                        }
                        None => {
                            //
                            // Assignment to something that is not an lvalue.
                            // Stock's `ic_eq` falls through to
                            // `__OptPassFinal(next)` + `ICMov(&next->res, ...)`,
                            // i.e. the "store" is a register-to-register move (a
                            // no-op), and `__SexyAssignOp`'s `default:` does the
                            // same after computing `lhs op rhs`.  So the store is
                            // discarded and the expression's value is the computed
                            // result.  This is reachable from perfectly ordinary
                            // HolyC: `=` is right-associative and `&&` binds
                            // tighter, so `A && b = c` parses as `(A && b) = c` --
                            // TempleCraft.HC:1201 is exactly that inside an `if`.
                            //
                            if ty != IC_EQ {
                                let old = be.ensure_bits(&mut b, &mut lhs);
                                rbits =
                                    be.compound_rhs(&mut b, ty, old, lhs_raw, rbits, right.raw)?;
                            }
                        }
                    }
                }
                stack.push(Val::rvalue(rbits, lhs_raw, node));
            }
            IC_POST_INC | IC_POST_DEC | IC_PRE_INC | IC_PRE_DEC => {
                let mut lhs = stack.pop().ok_or("incdec underflow")?;
                if lhs.var.is_some() {
                    // SSA register: no atomic path, just use_var / arithmetic /
                    // def_var (atomics need a real memory address).
                    let raw = lhs.raw;
                    let amt = nd.integer as i64;
                    let old = be.ensure_bits(&mut b, &mut lhs);
                    let nv = if Backend::is_f64(raw) {
                        let fv = be.bits_to_f64(&mut b, old);
                        let delta = b.ins().f64const(amt as f64);
                        let res = if ty == IC_POST_INC || ty == IC_PRE_INC {
                            b.ins().fadd(fv, delta)
                        } else {
                            b.ins().fsub(fv, delta)
                        };
                        be.f64_to_bits(&mut b, res)
                    } else {
                        let delta = b.ins().iconst(types::I64, amt);
                        if ty == IC_POST_INC || ty == IC_PRE_INC {
                            b.ins().iadd(old, delta)
                        } else {
                            b.ins().isub(old, delta)
                        }
                    };
                    let retval = if ty == IC_POST_INC || ty == IC_POST_DEC {
                        old
                    } else {
                        nv
                    };
                    be.store_lvalue(&mut b, &lhs, raw, nv)?;
                    stack.push(Val::rvalue(retval, raw, node));
                    continue;
                }
                let addr = lhs.addr.ok_or("incdec non-lvalue")?;
                let raw = lhs.raw;
                let amt = nd.integer as i64;
                if nd.flags & ICF_LOCK_EXPR != 0 && !Backend::is_f64(raw) {
                    // `lock glbl++` and friends: one atomic RMW instead of a
                    // load/add/store sequence.  Cranelift emits a real
                    // `lock add/sub` for the memory width of the lvalue.
                    use cranelift_codegen::ir::AtomicRmwOp;
                    let is_inc = ty == IC_POST_INC || ty == IC_PRE_INC;
                    let op = if is_inc {
                        AtomicRmwOp::Add
                    } else {
                        AtomicRmwOp::Sub
                    };
                    let wide = b.ins().iconst(types::I64, amt);
                    let prev64 = atomic_rmw_widen(&mut b, raw, addr, op, wide);
                    let retval = if ty == IC_POST_INC || ty == IC_POST_DEC {
                        prev64
                    } else if is_inc {
                        b.ins().iadd(prev64, wide)
                    } else {
                        b.ins().isub(prev64, wide)
                    };
                    stack.push(Val::rvalue(retval, raw, node));
                    continue;
                }
                // AIWN: F64 frame locals use their SSA/XMM value; escaped
                // slots are read/written through memory by ensure_bits /
                // store_lvalue.  Never round-trip a normal F64 local via GPR.
                let old = if Backend::is_f64(raw) {
                    be.ensure_bits(&mut b, &mut lhs)
                } else {
                    be.load_from(&mut b, addr, raw)
                };
                let retval = if Backend::is_f64(raw) {
                    let f = be.bits_to_f64(&mut b, old);
                    let delta = b.ins().f64const(amt as f64);
                    let nv = if ty == IC_POST_INC || ty == IC_PRE_INC {
                        b.ins().fadd(f, delta)
                    } else {
                        b.ins().fsub(f, delta)
                    };
                    let nv_bits = be.f64_to_bits(&mut b, nv);
                    be.store_lvalue(&mut b, &lhs, raw, nv_bits)?;
                    if ty == IC_POST_INC || ty == IC_POST_DEC {
                        old
                    } else {
                        nv_bits
                    }
                } else {
                    let delta = b.ins().iconst(types::I64, amt);
                    let nv = if ty == IC_POST_INC || ty == IC_PRE_INC {
                        b.ins().iadd(old, delta)
                    } else {
                        b.ins().isub(old, delta)
                    };
                    be.store_to(&mut b, addr, raw, nv);
                    if ty == IC_POST_INC || ty == IC_POST_DEC {
                        old
                    } else {
                        nv
                    }
                };
                stack.push(Val::rvalue(retval, raw, node));
            }
            IC_ADD | IC_SUB | IC_MUL | IC_DIV | IC_MOD | IC_AND | IC_OR | IC_XOR | IC_LSH
            | IC_RSH | IC_POW | IC_MAX_I64 | IC_MIN_I64 | IC_MAX_U64 | IC_MIN_U64 | IC_MAX_F64
            | IC_MIN_F64 | IC_BT | IC_BTC | IC_BTS | IC_BTR | IC_LBTC | IC_LBTS | IC_LBTR => {
                let mut right = stack.pop().ok_or("binop underflow rhs")?;
                let mut left = stack.pop().ok_or("binop underflow lhs")?;
                let lr = left.raw;
                let rr = right.raw;
                let lb = be.ensure_bits(&mut b, &mut left);
                let rb = be.ensure_bits(&mut b, &mut right);
                let is_bitop = matches!(
                    ty,
                    IC_BT | IC_BTC | IC_BTS | IC_BTR | IC_LBTC | IC_LBTS | IC_LBTR
                );
                let res = if is_bitop {
                    // BT/BTS/BTR/BTC read-and-modify the bit *addr*[bit], where
                    // bit may exceed 63 -- x86's `BT r/m64, r64` semantics.  The
                    // LB* forms are the same operation but must be atomic.
                    be.emit_bitstring(&mut b, lb, rb, ty)
                } else if ty == IC_POW {
                    let a = be.as_f64(&mut b, lb, lr);
                    let c = be.as_f64(&mut b, rb, rr);
                    let r = be
                        .helper_call(&mut b, 4, &[a, c], &[true, true], true)
                        .unwrap();
                    be.f64_to_bits(&mut b, r)
                } else if ty == IC_ADD || ty == IC_SUB || ty == IC_MUL || ty == IC_DIV {
                    let fop =
                        Backend::is_f64(nd.raw) || (Backend::is_f64(lr) && Backend::is_f64(rr));
                    let f64_byte_off = |bits: u64| -> Option<i64> {
                        let d = f64::from_bits(bits);
                        if d.is_finite()
                            && d == d.floor()
                            && d >= (i64::MIN as f64)
                            && d < 9223372036854775808.0
                        {
                            Some(d as i64)
                        } else {
                            None
                        }
                    };
                    let ptr_off = if fop && (ty == IC_ADD || ty == IC_SUB) {
                        let ln = flat.get(left.origin as usize);
                        let rn = flat.get(right.origin as usize);
                        match (ln, rn) {
                            (Some(l), Some(r)) if l.op == IC_ADDR_OF && r.op == IC_F64 => {
                                f64_byte_off(r.integer).map(|off| (lb, off, true))
                            }
                            (Some(l), Some(r))
                                if ty == IC_ADD && r.op == IC_ADDR_OF && l.op == IC_F64 =>
                            {
                                f64_byte_off(l.integer).map(|off| (rb, off, false))
                            }
                            _ => None,
                        }
                    } else {
                        None
                    };
                    if let Some((ptr_bits, off, addr_left)) = ptr_off {
                        let imm = b.ins().iconst(types::I64, off);
                        if ty == IC_SUB && addr_left {
                            b.ins().isub(ptr_bits, imm)
                        } else {
                            b.ins().iadd(ptr_bits, imm)
                        }
                    } else if fop {
                        let a = be.as_f64(&mut b, lb, lr);
                        let c = be.as_f64(&mut b, rb, rr);
                        let r = match ty {
                            IC_ADD => b.ins().fadd(a, c),
                            IC_SUB => b.ins().fsub(a, c),
                            IC_MUL => b.ins().fmul(a, c),
                            _ => b.ins().fdiv(a, c),
                        };
                        be.f64_to_bits(&mut b, r)
                    } else {
                        match ty {
                            IC_ADD => b.ins().iadd(lb, rb),
                            IC_SUB => b.ins().isub(lb, rb),
                            IC_MUL => b.ins().imul(lb, rb),
                            _ => {
                                if raw_is_unsigned(lr) || raw_is_unsigned(rr) {
                                    b.ins().udiv(lb, rb)
                                } else {
                                    b.ins().sdiv(lb, rb)
                                }
                            }
                        }
                    }
                } else {
                    match ty {
                        IC_AND => b.ins().band(lb, rb),
                        IC_OR => b.ins().bor(lb, rb),
                        IC_XOR => b.ins().bxor(lb, rb),
                        IC_LSH => b.ins().ishl(lb, rb),
                        IC_RSH => {
                            if raw_is_unsigned(lr) {
                                b.ins().ushr(lb, rb)
                            } else {
                                b.ins().sshr(lb, rb)
                            }
                        }
                        IC_MOD => {
                            // An integer `srem` on the raw bit patterns is
                            // meaningless (6.5 % 2*pi became 0, breaking
                            // Wrap() and Talons' roll); use fmod_inline().
                            if Backend::is_f64(nd.raw)
                                || (Backend::is_f64(lr) && Backend::is_f64(rr))
                            {
                                let a = be.as_f64(&mut b, lb, lr);
                                let c = be.as_f64(&mut b, rb, rr);
                                be.fmod_inline(&mut b, a, c, nd.raw)
                            } else if raw_is_unsigned(lr) || raw_is_unsigned(rr) {
                                b.ins().urem(lb, rb)
                            } else {
                                b.ins().srem(lb, rb)
                            }
                        }
                        IC_MAX_I64 | IC_MIN_I64 | IC_MAX_U64 | IC_MIN_U64 | IC_MAX_F64
                        | IC_MIN_F64 => {
                            let isf = Backend::is_f64(nd.raw);
                            let choose_left = if isf {
                                let a = be.as_f64(&mut b, lb, lr);
                                let c = be.as_f64(&mut b, rb, rr);
                                let cc = match ty {
                                    IC_MAX_F64 => FloatCC::GreaterThanOrEqual,
                                    _ => FloatCC::LessThanOrEqual,
                                };
                                b.ins().fcmp(cc, a, c)
                            } else {
                                let cc = match ty {
                                    IC_MAX_I64 => IntCC::SignedGreaterThanOrEqual,
                                    IC_MIN_I64 => IntCC::SignedLessThanOrEqual,
                                    IC_MAX_U64 => IntCC::UnsignedGreaterThanOrEqual,
                                    _ => IntCC::UnsignedLessThanOrEqual,
                                };
                                b.ins().icmp(cc, lb, rb)
                            };
                            b.ins().select(choose_left, lb, rb)
                        }
                        _ => return Err("pow unsupported".into()),
                    }
                };
                stack.push(Val::rvalue(res, nd.raw, node));
            }
            IC_EQ_EQ | IC_NE | IC_LT | IC_GT | IC_LE | IC_GE => {
                let mut right = stack.pop().ok_or("cmp underflow rhs")?;
                let mut left = stack.pop().ok_or("cmp underflow lhs")?;
                let rr = right.raw;
                let rb = be.ensure_bits(&mut b, &mut right);
                let is_link = chain_links.contains(&node) || left.chain_hi.is_some();
                if is_link {
                    let (lb, lr) = if let Some(hi) = left.chain_hi {
                        (hi, left.chain_hi_raw)
                    } else {
                        let lr = left.raw;
                        (be.ensure_bits(&mut b, &mut left), lr)
                    };
                    let r2 = be.emit_cmp(&mut b, ty, lb, lr, rb, rr);
                    let combined = if let Some(prev) = left.chain_bool {
                        b.ins().band(prev, r2)
                    } else {
                        r2
                    };
                    let mut v = Val::rvalue(combined, nd.raw, node);
                    v.chain_hi = Some(rb);
                    v.chain_hi_raw = rr;
                    v.chain_bool = Some(combined);
                    stack.push(v);
                } else {
                    let lr = left.raw;
                    let lb = be.ensure_bits(&mut b, &mut left);
                    let r = be.emit_cmp(&mut b, ty, lb, lr, rb, rr);
                    stack.push(Val::rvalue(r, nd.raw, node));
                }
            }
            IC_AND_AND | IC_OR_OR | IC_XOR_XOR => {
                let mut right = stack.pop().ok_or("logic underflow rhs")?;
                let mut left = stack.pop().ok_or("logic underflow lhs")?;
                let a = be.boolify(&mut b, &mut left);
                let c = be.boolify(&mut b, &mut right);
                let r = match ty {
                    IC_AND_AND => b.ins().band(a, c),
                    IC_OR_OR => b.ins().bor(a, c),
                    _ => b.ins().bxor(a, c),
                };
                stack.push(Val::rvalue(r, nd.raw, node));
            }
            IC_NEG | IC_POS | IC_LNOT | IC_BNOT | IC_TO_BOOL | IC_TO_I64 | IC_TO_F64
            | IC_TYPECAST | IC_SQRT | IC_SQR | IC_SQR_I64 | IC_SQR_U64 | IC_ABS | IC_SIGN_I64
            | IC_SIN | IC_COS | IC_TAN | IC_ATAN => {
                let mut src = stack.pop().ok_or("unop underflow")?;
                let srcraw = src.raw;
                let target_raw = nd.raw;
                let v = be.ensure_bits(&mut b, &mut src);
                let r = match ty {
                    IC_POS => {
                        if let Some(addr) = src.addr {
                            stack.push(Val::lvalue(addr, target_raw, node));
                            continue;
                        }
                        v
                    }
                    IC_NEG => {
                        if Backend::is_f64(srcraw) {
                            let f = be.bits_to_f64(&mut b, v);
                            let n = b.ins().fneg(f);
                            be.f64_to_bits(&mut b, n)
                        } else {
                            let z = b.ins().iconst(types::I64, 0);
                            b.ins().isub(z, v)
                        }
                    }
                    IC_LNOT => {
                        let bv = be.boolify(&mut b, &mut src);
                        let one = b.ins().iconst(types::I64, 1);
                        b.ins().bxor(bv, one)
                    }
                    IC_BNOT => b.ins().bnot(v),
                    IC_TO_BOOL => be.boolify(&mut b, &mut src),
                    IC_TO_I64 => {
                        if Backend::is_f64(srcraw) {
                            let f = be.bits_to_f64(&mut b, v);
                            be.f64_to_int(&mut b, f, target_raw)
                        } else {
                            v
                        }
                    }
                    IC_TO_F64 => {
                        if Backend::is_f64(srcraw) {
                            v
                        } else {
                            let f = be.int_to_f64(&mut b, v, srcraw);
                            be.f64_to_bits(&mut b, f)
                        }
                    }
                    IC_TYPECAST => {
                        // A cast is a bit reinterpretation.  If the source is
                        // an lvalue, keep its address so casts of storage can
                        // still be assigned to.
                        if let Some(addr) = src.addr {
                            // AIWN: preserve the F64 frame identity across a
                            // bit-reinterpreting cast so reads still come from
                            // the XMM SSA value (a write escapes it to memory).
                            let off = src.frame_off;
                            stack.push(Val {
                                frame_off: off,
                                ..Val::lvalue(addr, target_raw, node)
                            });
                            continue;
                        }
                        v
                    }
                    IC_SQRT => {
                        let f = be.as_f64(&mut b, v, srcraw);
                        let r = b.ins().sqrt(f);
                        be.f64_to_bits(&mut b, r)
                    }
                    IC_SQR | IC_SQR_I64 | IC_SQR_U64 => {
                        if Backend::is_f64(srcraw) || Backend::is_f64(target_raw) {
                            let f = be.as_f64(&mut b, v, srcraw);
                            let r = b.ins().fmul(f, f);
                            be.f64_to_bits(&mut b, r)
                        } else {
                            b.ins().imul(v, v)
                        }
                    }
                    IC_ABS => {
                        if Backend::is_f64(srcraw) {
                            let f = be.bits_to_f64(&mut b, v);
                            let z = b.ins().f64const(0.0);
                            let c = b.ins().fcmp(FloatCC::LessThan, f, z);
                            let n = b.ins().fneg(f);
                            let r = b.ins().select(c, n, f);
                            be.f64_to_bits(&mut b, r)
                        } else {
                            let zero = b.ins().iconst(types::I64, 0);
                            let c = b.ins().icmp(IntCC::SignedLessThan, v, zero);
                            let n = b.ins().ineg(v);
                            b.ins().select(c, n, v)
                        }
                    }
                    IC_SIGN_I64 => {
                        let zero = b.ins().iconst(types::I64, 0);
                        let one = b.ins().iconst(types::I64, 1);
                        let mone = b.ins().iconst(types::I64, -1);
                        let gt = b.ins().icmp(IntCC::SignedGreaterThan, v, zero);
                        let lt = b.ins().icmp(IntCC::SignedLessThan, v, zero);
                        let a = b.ins().select(gt, one, mone);
                        b.ins().select(lt, mone, a)
                    }
                    IC_SIN | IC_COS | IC_TAN | IC_ATAN => {
                        let f = be.as_f64(&mut b, v, srcraw);
                        let id = match ty {
                            IC_SIN => 0,
                            IC_COS => 1,
                            IC_TAN => 2,
                            _ => 3,
                        };
                        let r = be.helper_call(&mut b, id, &[f], &[true], true).unwrap();
                        be.f64_to_bits(&mut b, r)
                    }
                    _ => unreachable!(),
                };
                stack.push(Val::rvalue(r, target_raw, node));
            }
            IC_RET => {
                let mut v = stack.pop().ok_or("return underflow")?;
                let bits = be.ensure_bits(&mut b, &mut v);
                be.emit_return(&mut b, bits);
                terminated = true;
                pending = None;
            }
            IC_CALL | __IC_CALL => {
                let n = nd.length as usize;
                let funnode = flat.link(nd.callee);
                let funnode = if funnode == CL_NODE_NONE { 0 } else { funnode };
                // The callee node is read repeatedly below; borrow it once.
                let fnode = &flat[funnode as usize];
                let fglobal = fnode.misc() as *mut CHashGlblVar;
                let mut popped: Vec<Val> = Vec::with_capacity(n);
                for _ in 0..n {
                    let v = stack.pop().ok_or("call arg underflow")?;
                    popped.push(v);
                }
                let callee = stack.pop().ok_or("call callee underflow")?;
                popped.reverse();

                let mut bits_args: Vec<Value> = Vec::with_capacity(n);
                for v in popped.iter_mut() {
                    bits_args.push(be.ensure_bits(&mut b, v));
                }

                // AIWN: the callee's stable HolyC symbol (raw CP437 bytes).
                // It is the identity used by the inliner; the address-derived
                // or short-ref CLIF name remains only a relocation key.
                let mut callee_name: &[u8] = &[];
                match fnode.op {
                    IC_RELOC | IC_SHORT_ADDR => {
                        callee_name = cstr_bytes(CL_RelocName(fnode.misc() as *mut CCodeMisc));
                    }
                    IC_GLOBAL => callee_name = cstr_bytes(CL_GlobalName(fglobal)),
                    _ => {}
                }
                let stable_key = inline::encode_sym(callee_name);

                // Fill omitted default arguments for AOT calls.  The HolyC
                // frontend does not always materialize them (notably for
                // explicit empty-paren calls), and the new register ABI would
                // otherwise read garbage for the missing registers.
                {
                    // These arity/default lookups are C-side: feed them the
                    // raw CP437 name bytes, not a UTF-8 re-encoding.
                    let cname = callee_name;
                    if be.is_aot
                        && !cname.is_empty()
                        && let Ok(cs) = std::ffi::CString::new(cname)
                    {
                        let ar = CL_FunArityByName(cs.as_ptr());
                        if ar > n as i32 && CL_FunVargsByName(cs.as_ptr()) == 0 {
                            for i in n as i32..ar {
                                let mut bits: i64 = 0;
                                CL_FunArgDefaultByName(cs.as_ptr(), i as i64, &mut bits);
                                let v = b.ins().iconst(types::I64, bits);
                                bits_args.push(v);
                            }
                        }
                    }
                }
                let fty = fnode.op;
                let is_cimport = fty == IC_GLOBAL
                    && CL_GlobalKind(fglobal) == 1
                    && (CL_GlobalFunFlags(fglobal) & CLSF_CIMPORT) != 0;

                // Runtime JIT calls from the HolyC frontend use an `IC_I64`
                // callee (the import's FFI-thunk address) instead of an
                // `IC_GLOBAL` node, so `is_cimport` above is false for the
                // three memory builtins.  Match that address as well so JIT
                // takes the same inline path as the C frontend's compiles.
                if !be.is_wasm_aot && !is_cimport && !be.is_aot && fty == IC_I64 && n >= 3 {
                    let addr = flat[funnode as usize].integer as usize;
                    if let Some(name) = mem_builtin_name(addr)
                        && let Some(mem) =
                            be.mem_intrinsic(&mut b, &*isa, name, &bits_args, &popped, &flat)
                    {
                        stack.push(Val::rvalue(mem, nd.raw, node));
                        continue;
                    }
                }

                let ret = if be.is_wasm_aot
                    && matches!(
                        callee_name,
                        b"AIWNIOS_SetJmp"
                            | b"AIWNIOS_LongJmp"
                            | b"TaskContextSetRIP"
                            | b"AiwnWasmYield"
                    ) {
                    match callee_name {
                        b"AIWNIOS_SetJmp" => {
                            if bits_args.len() != 1 {
                                return Err("AIWNIOS_SetJmp expects 1 argument".into());
                            }
                            be.wasm_intrinsic_call(&mut b, "__wasm_setjmp", &bits_args)
                        }
                        b"AIWNIOS_LongJmp" => {
                            if bits_args.len() != 1 {
                                return Err("AIWNIOS_LongJmp expects 1 argument".into());
                            }
                            be.wasm_intrinsic_call(&mut b, "__wasm_longjmp", &bits_args);
                            b.ins().iconst(types::I64, 0)
                        }
                        b"TaskContextSetRIP" => {
                            if bits_args.len() != 2 {
                                return Err("TaskContextSetRIP expects 2 arguments".into());
                            }
                            be.wasm_intrinsic_call(&mut b, "__wasm_context_set_rip", &bits_args);
                            b.ins().iconst(types::I64, 0)
                        }
                        b"AiwnWasmYield" => {
                            if bits_args.len() != 2 {
                                return Err("AiwnWasmYield expects 2 arguments".into());
                            }
                            be.wasm_intrinsic_call(&mut b, "__wasm_yield", &bits_args)
                        }
                        _ => unreachable!(),
                    }
                } else if be.is_wasm_aot {
                    let mut callee2 = callee.clone();
                    let callee_bits = be.ensure_bits(&mut b, &mut callee2);
                    let argc = CL_FunNodeArity(fnode.misc3 as *mut CHashFun);
                    let mut pass = bits_args;
                    if argc > 0 && (argc as usize) != n {
                        if (argc as usize) > pass.len() {
                            while pass.len() < argc as usize {
                                pass.push(b.ins().iconst(types::I64, 0));
                            }
                        } else {
                            pass.truncate(argc as usize);
                        }
                    }
                    let f64s = vec![false; pass.len()];
                    let sig = be.build_sig_ex(&mut b, 0, Some(&f64s), false, true);
                    be.call_addr(&mut b, callee_bits, &pass, sig)
                        .unwrap_or_else(|| b.ins().iconst(types::I64, 0))
                } else if is_cimport {
                    let cname = cstr(CL_GlobalName(fglobal));
                    if let Some(mem) =
                        be.mem_intrinsic(&mut b, &*isa, &cname, &bits_args, &popped, &flat)
                    {
                        stack.push(Val::rvalue(mem, nd.raw, node));
                        continue;
                    }
                    let orig = CL_GlobalOrigPtr(fglobal);
                    let naked = (CL_GlobalFunFlags(fglobal) & CLSF_CIMPORT_NAKED) != 0;
                    if cl_debug() {
                        eprintln!(
                            "CL CIMPORT '{}' naked={} argc={}",
                            cname,
                            naked,
                            CL_GlobalFunArity(fglobal)
                        );
                    }
                    if orig.is_null() {
                        return Err(format!(
                            "C import '{}' has no original pointer",
                            cstr(CL_GlobalName(fglobal))
                        ));
                    }
                    let faddr = b.ins().iconst(types::I64, orig as i64);
                    if naked {
                        let argc = CL_GlobalFunArity(fglobal) as usize;
                        let mut f64s = Vec::with_capacity(argc);
                        let mut cargs: Vec<Value> = Vec::with_capacity(argc);
                        for i in 0..argc {
                            let ra = CL_GlobalFunArgRaw(fglobal, i as i64);
                            let isf = ra == RT_F64;
                            f64s.push(isf);
                            let idx = i;
                            let v = if idx < bits_args.len() {
                                bits_args[idx]
                            } else {
                                b.ins().iconst(types::I64, 0)
                            };
                            if isf {
                                cargs.push(be.bits_to_f64(&mut b, v));
                            } else {
                                cargs.push(v);
                            }
                        }
                        let ret_raw = CL_GlobalFunRetRaw(fglobal);
                        let retf = ret_raw == RT_F64;
                        let sig = be.build_sig(&mut b, 0, Some(&f64s), retf);
                        let r = be.call_addr(&mut b, faddr, &cargs, sig);
                        match r {
                            Some(x) if retf => be.f64_to_bits(&mut b, x),
                            Some(x) => x,
                            None => b.ins().iconst(types::I64, 0),
                        }
                    } else {
                        // STK_* wrapper takes a pointer to an i64 argument array.
                        let slot = arg_array_slot(&mut b, bits_args.len());
                        let base = b.ins().stack_addr(types::I64, slot, 0);
                        for (i, &v) in bits_args.iter().enumerate() {
                            b.ins().store(MemFlagsData::new(), v, base, (i * 8) as i32);
                        }
                        if cl_debug() {
                            eprintln!(
                                "CL STK call {} n={} orig={:?}",
                                cstr(CL_GlobalName(fglobal)),
                                n,
                                orig
                            );
                        }
                        let sig = be.build_sig(&mut b, 1, None, false);
                        be.call_addr(&mut b, faddr, &[base], sig)
                            .unwrap_or_else(|| b.ins().iconst(types::I64, 0))
                    }
                } else {
                    // AIWN: direct HolyC call.  F64 arguments go to XMM
                    // registers ONLY (host ABI); every other argument keeps
                    // its i64 bit pattern in a GPR.  The result is the i64 bit
                    // pattern in RAX, with the same bits in XMM0 when the
                    // callee declares an F64 result.
                    let mut callee2 = callee.clone();
                    let callee_bits = be.ensure_bits(&mut b, &mut callee2);
                    let argc = CL_FunNodeArity(fnode.misc3 as *mut CHashFun);
                    let mut pass = bits_args;
                    if argc > 0 && (argc as usize) != n {
                        // Pad/truncate to the declared arity so the signature
                        // matches the compiled callee.
                        if (argc as usize) > pass.len() {
                            while pass.len() < argc as usize {
                                pass.push(b.ins().iconst(types::I64, 0));
                            }
                        } else {
                            pass.truncate(argc as usize);
                        }
                    }
                    let dargs = be.declared(callee_name);
                    // Calls to a host C function/thunk (an IC_I64 callee with a
                    // host address) have no HolyC declaration; their argument
                    // bit patterns stay in GPRs.  Only a HolyC callee -- one
                    // with a declaration, a low code-heap address, or a
                    // CHashFun/AOT short ref -- gets the new F64/XMM convention.
                    let mut holyc = !dargs.is_empty()
                        || callee.known_addr.is_some()
                        || (be.is_aot && fnode.op == IC_SHORT_ADDR)
                        || (!fnode.misc3.is_null() && argc > 0);
                    // A non-naked C import still resolves to the legacy FFI
                    // thunk, which reads i64 bit patterns from GPRs.  Keep that
                    // convention until the c/ FFI_CALL_TOS_* call sites move
                    // to direct host-ABI calls; naked imports already are.
                    let mut cik = fun_cimport_kind(callee_name);
                    if cik == 0
                        && let Some(addr) = callee.known_addr
                    {
                        cik = *be.cimport_addr.entry(addr).or_insert_with(|| unsafe {
                            CL_FunCImportKindByAddr(addr as *mut c_void)
                        });
                    }
                    if cik == 1 {
                        holyc = false;
                    }
                    let mut f64s = vec![false; pass.len()];
                    if holyc {
                        for (i, f) in f64s.iter_mut().enumerate() {
                            // Declared types win; a self-hosted compile has no
                            // stable symbol, so the frontends' converted
                            // argument raw types are the declaration in IR.
                            let addr_raw = callee.known_addr.and_then(|addr| {
                                let k = (addr, i);
                                if let Some(&r) = be.arg_raw_addr.get(&k) {
                                    return (r != RT_UNDEF).then_some(r);
                                }
                                let r =
                                    unsafe { CL_FunArgRawByAddr(addr as *mut c_void, i as i64) };
                                be.arg_raw_addr.insert(k, r);
                                (r != RT_UNDEF).then_some(r)
                            });
                            let raw = if i < dargs.len() {
                                dargs[i]
                            } else if let Some(r) = addr_raw {
                                r
                            } else if i < popped.len() {
                                popped[i].raw
                            } else {
                                RT_I64I
                            };
                            *f = Backend::is_f64(raw);
                            if *f {
                                pass[i] = be.bits_to_f64(&mut b, pass[i]);
                            }
                        }
                    }
                    // Every HolyC callee publishes its RAX result bits in
                    // XMM0 too, so no declaration lookup is needed here.
                    let ret_f64 = holyc;
                    let sig = be.build_sig_ex(&mut b, 0, Some(&f64s), ret_f64, true);
                    // SysV varargs need AL = the XMM-register count; HolyC
                    // also carries argc (the IC_I64 node before argv) in AH.
                    // The frontends materialize varargs as an __IC_VARGS
                    // argument (the argv array) preceded by a constant argc.
                    // Detect it from the IR so unnamed self-hosted calls still
                    // get the AX override; the name/address lookups cover the
                    // cases where the argv array was folded away.
                    let argv_idx = popped.iter().rposition(|v| {
                        flat.get(v.origin as usize)
                            .is_some_and(|nd| nd.op == __IC_VARGS)
                    });
                    let is_vargs = fun_is_vargs(callee_name)
                        || argv_idx.is_some()
                        || callee.known_addr.is_some_and(|addr| unsafe {
                            CL_FunVargsByAddr(addr as *mut c_void) != 0
                        });
                    if holyc && is_vargs {
                        let ai = argv_idx
                            .map(|i| i.saturating_sub(1))
                            .unwrap_or(pass.len().saturating_sub(2));
                        let ai = ai.min(popped.len().saturating_sub(1));
                        let cnt = popped
                            .get(ai)
                            .and_then(|v| flat.get(v.origin as usize))
                            .filter(|nd| nd.op == IC_I64 || nd.op == IC_F64)
                            .map(|nd| nd.integer as i64)
                            .unwrap_or(0);
                        be.emit_ax_override(&mut b, cnt, f64s.iter().filter(|&&f| f).count());
                    }
                    // When the callee is a compile-time-known address in the
                    // low-2GiB code heap, emit a real PC-relative `E8` call;
                    // otherwise fall back to the register-indirect form.
                    let ret = if be.is_aot && fnode.op == IC_SHORT_ADDR {
                        // Direct call whose disp32 is patched by the AOT
                        // short-reloc writer, so the disassembler can show
                        // the resolved symbol name.
                        be.call_short(
                            &mut b,
                            fnode.misc() as *mut CCodeMisc,
                            &pass,
                            sig,
                            &stable_key,
                        )
                    } else {
                        match callee.known_addr {
                            Some(addr) => be.call_known(&mut b, addr, &pass, sig, &stable_key),
                            None => be.call_addr(&mut b, callee_bits, &pass, sig),
                        }
                    };
                    ret.unwrap_or_else(|| b.ins().iconst(types::I64, 0))
                };
                stack.push(Val::rvalue(ret, nd.raw, node));
            }
            __IC_VARGS => {
                let n = nd.length as usize;
                let mut vals: Vec<Val> = Vec::with_capacity(n);
                for _ in 0..n {
                    vals.push(stack.pop().ok_or("vargs underflow")?);
                }
                vals.reverse();
                let slot = arg_array_slot(&mut b, n);
                let base = b.ins().stack_addr(types::I64, slot, 0);
                for (i, v) in vals.iter_mut().enumerate() {
                    let bits = be.ensure_bits(&mut b, v);
                    b.ins()
                        .store(MemFlagsData::new(), bits, base, (i * 8) as i32);
                }
                stack.push(Val::rvalue(base, RT_I64I, node));
            }
            IC_GET_VARGS_PTR => {
                let dest = stack.pop().ok_or("getvargs underflow")?;
                let base = if let Some(s) = be.argv_slot {
                    b.ins().stack_addr(types::I64, s, 0)
                } else {
                    b.ins().iconst(types::I64, 0)
                };
                let v = b.ins().load(types::I64, MemFlagsData::new(), base, 0);
                be.store_lvalue(&mut b, &dest, RT_I64I, v)?;
            }
            IC_GOTO => {
                let m = nd.misc() as *mut CCodeMisc;
                let blk = be.label_block(&mut b, m);
                b.ins().jump(blk, &[]);
                terminated = true;
                pending = None;
            }
            IC_GOTO_IF => {
                let mut cond = stack.pop().ok_or("goto_if underflow")?;
                let bits = be.ensure_bits(&mut b, &mut cond);
                let zero = b.ins().iconst(types::I64, 0);
                let c = b.ins().icmp(IntCC::NotEqual, bits, zero);
                let m = nd.misc() as *mut CCodeMisc;
                let target = be.label_block(&mut b, m);
                let next = b.create_block();
                b.ins().brif(c, target, &[], next, &[]);
                terminated = true;
                pending = Some(next);
            }
            IC_BOUNDED_SWITCH | IC_UNBOUNDED_SWITCH => {
                let mut val = stack.pop().ok_or("switch underflow")?;
                let bits = be.ensure_bits(&mut b, &mut val);
                let m = nd.misc() as *mut CCodeMisc;
                let cnt = CL_MiscJmpCount(m);
                let lo = CL_MiscLo(m);
                let dft = CL_MiscDft(m);
                if be.is_aot && cnt > 0 {
                    let tname = be.add_data(vec![0u8; (cnt as usize) * 8], 8, None);
                    be.jmp_tables.push((m, tname, cnt));
                }
                let dftblk = if dft.is_null() {
                    // No default label: the jump table has no fall-back entry,
                    // so an unmatched value is stock's "jump through a NULL
                    // table slot".  Trap there, but do NOT leave the builder
                    // parked in the trap block -- the case chain below is
                    // emitted into the *current* block.
                    let cur = b.current_block().expect("no current block");
                    let blk = b.create_block();
                    b.switch_to_block(blk);
                    b.ins()
                        .trap(cranelift_codegen::ir::TrapCode::unwrap_user(1));
                    b.switch_to_block(cur);
                    blk
                } else {
                    be.label_block(&mut b, dft)
                };
                if (8..=4096).contains(&cnt) {
                    // The frontend has already materialized the contiguous
                    // range [lo, hi], including default entries for holes.
                    // Subtract in i64 and guard the full-width unsigned
                    // index *before* narrowing: e.g. lo + 2^32 must not
                    // silently select case zero.
                    let index = b.ins().iadd_imm_s(bits, lo.wrapping_neg());
                    let in_range = b.create_block();
                    let outside = b.ins().icmp_imm_s(
                        IntCC::UnsignedGreaterThanOrEqual, index, cnt,
                    );
                    b.ins().brif(outside, dftblk, &[], in_range, &[]);
                    b.switch_to_block(in_range);
                    let mut destinations = Vec::with_capacity(cnt as usize);
                    for i in 0..cnt {
                        let target = CL_MiscJmpAt(m, i);
                        let block = if target.is_null() {
                            dftblk
                        } else {
                            be.label_block(&mut b, target)
                        };
                        destinations.push(b.func.dfg.block_call(block, &[]));
                    }
                    let default = b.func.dfg.block_call(dftblk, &[]);
                    let table = b.create_jump_table(JumpTableData::new(default, &destinations));
                    let index32 = b.ins().ireduce(types::I32, index);
                    b.ins().br_table(index32, table);
                } else {
                    if ty == IC_BOUNDED_SWITCH {
                        let hi = CL_MiscHi(m);
                        let outside = b.create_block();
                        let lok = b.ins().iconst(types::I64, lo);
                        let hik = b.ins().iconst(types::I64, hi);
                        let below = b.ins().icmp(IntCC::SignedLessThan, bits, lok);
                        let above = b.ins().icmp(IntCC::SignedGreaterThan, bits, hik);
                        let oor = b.ins().bor(below, above);
                        b.ins().brif(oor, dftblk, &[], outside, &[]);
                        b.switch_to_block(outside);
                    }
                    for i in 0..cnt {
                        let targetm = CL_MiscJmpAt(m, i);
                        let target = if targetm.is_null() { dftblk } else { be.label_block(&mut b, targetm) };
                        let nxt = b.create_block();
                        let val_i = b.ins().iconst(types::I64, lo + i);
                        let c = b.ins().icmp(IntCC::Equal, bits, val_i);
                        b.ins().brif(c, target, &[], nxt, &[]);
                        b.switch_to_block(nxt);
                    }
                    b.ins().jump(dftblk, &[]);
                }
                terminated = true;
                pending = None;
            }
            IC_SUB_CALL => {
                let m = nd.misc() as *mut CCodeMisc;
                let target = be.label_block(&mut b, m);
                let (id, cont) = *be
                    .sub_call_cont
                    .get(&node)
                    .ok_or("missing SUB_CALL continuation")?;
                let cval = b.ins().iconst(types::I64, id as i64);
                b.def_var(be.sub_ret, cval);
                b.ins().jump(target, &[]);
                terminated = true;
                pending = Some(cont);
            }
            IC_SUB_RET => {
                let v = b.use_var(be.sub_ret);
                let mut ids: Vec<i32> = be.sub_conts.keys().cloned().collect();
                ids.sort_unstable();
                let dft = b.create_block();
                for id in ids {
                    let target = be.sub_conts[&id];
                    let nxt = b.create_block();
                    let idv = b.ins().iconst(types::I64, id as i64);
                    let c = b.ins().icmp(IntCC::Equal, v, idv);
                    b.ins().brif(c, target, &[], nxt, &[]);
                    b.switch_to_block(nxt);
                }
                b.ins().jump(dft, &[]);
                b.switch_to_block(dft);
                b.ins()
                    .trap(cranelift_codegen::ir::TrapCode::unwrap_user(2));
                terminated = true;
                pending = None;
            }
            IC_FS | IC_GS => {
                // HolyC TLS: the operand is the fixed offset (FS_OFF=0xF0 /
                // GS_OFF=0xF8 on x86-64) and the result is the pointer stored
                // at seg:[off].  Emit a tiny code-heap trampoline containing
                // the exact `mov rax, gs:[off]; ret`.  The offset is always
                // an IC_I64 constant; anything else is rejected.
                let op = stack.pop().ok_or("fs/gs underflow")?;
                let src = op.origin;
                let src_nd = &flat[src as usize];
                if src_nd.op == IC_I64 {
                    let off = src_nd.integer as i64;
                    let r = be.fsgs_load(&mut b, ty == IC_GS, off);
                    stack.push(Val::rvalue(r, RT_I64I, node));
                } else {
                    return Err("fs/gs offset must be a constant".to_string());
                }
            }
            IC_LOAD => {
                let mut src = stack.pop().ok_or("load underflow")?;
                let ssa = if Backend::is_f64(nd.raw) {
                    src.frame_off.and_then(|off| {
                        // An escaped slot is written by a pointer/asm; read
                        // the memory copy instead of the stale SSA value.
                        if be.f64_frame_escaped.contains(&off) {
                            None
                        } else {
                            be.f64_frame_load(&mut b, off)
                        }
                    })
                } else {
                    None
                };
                let v = if let Some(v) = ssa {
                    v
                } else {
                    let ptr = be.ensure_bits(&mut b, &mut src);
                    be.load_from(&mut b, ptr, nd.raw)
                };
                stack.push(Val::rvalue(v, nd.raw, node));
            }
            IC_STORE => {
                let mut val = stack.pop().ok_or("store underflow")?;
                let dest = stack.pop().ok_or("store underflow")?;
                let bits = be.ensure_bits(&mut b, &mut val);
                let ssa = if Backend::is_f64(nd.raw) {
                    dest.frame_off
                        .map(|off| be.f64_frame_store(&mut b, off, bits))
                        .unwrap_or(false)
                } else {
                    false
                };
                if !ssa {
                    be.store_lvalue(&mut b, &dest, nd.raw, bits)?;
                }
            }
            IC_SHORT_ADDR => {
                if !be.is_aot {
                    return Err("IC_SHORT_ADDR outside AOT".into());
                }
                let m = nd.misc() as *mut CCodeMisc;
                if be.is_wasm_aot {
                    let name = be.wasm_short_symbol(m);
                    let slot = be.data_symbol(&mut b, &name);
                    let addr = b.ins().load(types::I64, MemFlagsData::new(), slot, 0);
                    stack.push(Val::rvalue(addr, nd.raw, node));
                } else {
                    let name: Rc<str> = format!("short{}", be.short_seq).into();
                    be.short_seq += 1;
                    be.short_syms.insert(name.clone(), m);
                    let addr = be.sym_ref(&mut b, &name);
                    stack.push(Val::rvalue(addr, nd.raw, node));
                }
            }
            IC_LOCAL | IC_ARROW | IC_DOT | IC_ARRAY_ACC | IC_PAREN | IC_NAME
            | __IC_STATICS_SIZE => {
                return Err(format!("unsupported IC node {}", ty));
            }
            IC_RAW_BYTES => {
                // Inline asm has no CLIF representation and `nop()` emits no
                // bytes on x64.  The HolyC assembler forwards a flat relocation
                // array through the borrowed node's misc4 slot.
                let reloc_ptr = nd.misc4;
                let nreloc = if reloc_ptr.is_null() {
                    0
                } else {
                    unsafe { CL_AsmRelocCount(reloc_ptr) }
                };
                // JIT: emit the bytes directly in the function body.  A CALL
                // to &symbol resolves to the call instruction itself -- the
                // asm author supplies the calling-convention prerequisites.
                // Relocations are encoded in an AIWN header that the forked
                // emitter registers with finalize_relocs(), so the disp32 is
                // patched against the final code position with no wrapper.
                // AIWN: an inline-asm FRAME reloc addresses a raw frame slot.
                // Force any F64 SSA slot it names back into memory first.
                for i in 0..nreloc {
                    let mut out = std::mem::zeroed::<AsmRelocOut>();
                    unsafe { CL_AsmRelocAt(reloc_ptr, i, &mut out) };
                    if out.kind == ASM_RELOC_FRAME {
                        // AIWN: a raw frame reloc is an explicit memory
                        // constraint; treat the whole F64 frame state as
                        // escaped (a struct base can cover several slots).
                        be.f64_frame_escape_all(&mut b);
                    }
                }
                let mut inline_relocs: Vec<(u32, u8, u8, i64, String)> = Vec::new();
                let inline_ok = !be.is_aot;
                if inline_ok {
                    for i in 0..nreloc {
                        let mut out = std::mem::zeroed::<AsmRelocOut>();
                        unsafe { CL_AsmRelocAt(reloc_ptr, i, &mut out) };
                        // FRAME/LOCAL/EXPORT relocations are blob-relative;
                        // keep the legacy blob path for those rare cases.
                        if out.kind >= ASM_RELOC_EXPORT {
                            inline_relocs.clear();
                            break;
                        }
                        let sym = format!("__asmreloc_{}_{}", i, be.call_targets.len());
                        be.call_targets.insert(sym.clone(), out.addend as usize);
                        inline_relocs.push((out.off, out.width, out.kind, out.addend, sym));
                    }
                }
                let body = if nd.integer == 0 || nd.length <= 0 {
                    Vec::new()
                } else {
                    unsafe {
                        std::slice::from_raw_parts(nd.integer as *const u8, nd.length as usize)
                    }
                    .to_vec()
                };
                if inline_ok && (inline_relocs.len() == nreloc as usize || nreloc == 0) {
                    if body.is_empty() {
                        return Err("raw asm: null/empty blob".into());
                    }
                    let mut enc = Vec::with_capacity(body.len() + 32);
                    enc.extend_from_slice(b"AIWN");
                    enc.extend_from_slice(&(inline_relocs.len() as u32).to_le_bytes());
                    enc.extend_from_slice(&(body.len() as u32).to_le_bytes());
                    for (off, width, kind, addend, name) in &inline_relocs {
                        enc.extend_from_slice(&off.to_le_bytes());
                        enc.push(*width);
                        enc.push(*kind);
                        enc.push(0);
                        enc.push(0);
                        enc.extend_from_slice(&addend.to_le_bytes());
                        enc.extend_from_slice(&(name.len() as u32).to_le_bytes());
                        enc.extend_from_slice(name.as_bytes());
                    }
                    enc.extend_from_slice(&body);
                    let constant = b
                        .func
                        .dfg
                        .constants
                        .insert(cranelift_codegen::ir::ConstantData::from(enc.as_slice()));
                    b.ins().asm_bytes(constant);
                } else {
                    // AOT (or blob-relative relocs): data item + wrapper call.
                    if body.is_empty() {
                        return Err("raw asm: null/empty blob".into());
                    }
                    let prologue = arch::ASM_WRAPPER_PROLOGUE;
                    let mut bytes = Vec::with_capacity(body.len() + prologue.len() + 32);
                    bytes.extend_from_slice(prologue);
                    let bytes_before_body = bytes.len();
                    let body_end = arch::asm_body_len_without_ret(&body);
                    bytes.extend_from_slice(&body[..body_end]);
                    bytes.extend_from_slice(arch::ASM_WRAPPER_EPILOGUE);

                    let mut relocs = Vec::new();
                    for i in 0..nreloc {
                        let mut out = std::mem::zeroed::<AsmRelocOut>();
                        unsafe { CL_AsmRelocAt(reloc_ptr, i, &mut out) };
                        let nul = out
                            .name
                            .iter()
                            .position(|&c| c == 0)
                            .unwrap_or(out.name.len());
                        let name = String::from_utf8_lossy(&out.name[..nul]).into_owned();
                        relocs.push(AsmReloc {
                            off: out.off + bytes_before_body as u32,
                            width: out.width,
                            kind: out.kind,
                            flags: out.flags,
                            addend: out.addend,
                            name,
                        });
                    }
                    let data_idx = be.data.len();
                    let name = be.add_data(bytes, 16, None);
                    be.asm_relocs.push((data_idx, relocs));
                    // RV64 passes the raw frame pointer in a0; x86/AArch64
                    // retain their historical F64-bit argument wrapper.
                    let wrapper_f64 = !cfg!(target_arch = "riscv64");
                    let sig = be.build_sig(&mut b, 0, Some(&[wrapper_f64]), false);
                    let fref = direct_ref(&mut b, &name, sig);
                    let frame_bits = if wrapper_f64 {
                        be.bits_to_f64(&mut b, be.frame_base)
                    } else {
                        be.frame_base
                    };
                    b.ins().call(fref, &[frame_bits]);
                }
            }
            _ => return Err(format!("unhandled IC node {}", ty)),
        }
    }

    // Fallthrough return.
    if let Some(p) = pending.take() {
        b.switch_to_block(p);
        terminated = false;
    }
    if !terminated {
        let z = b.ins().iconst(types::I64, 0);
        be.emit_return(&mut b, z);
    }

    b.seal_all_blocks();
    b.finalize(isa.frontend_config());

    // AIWN: run Cranelift's inlining library with the HolyC heuristic.  This
    // must happen after the FunctionBuilder has finalized the CFG and before
    // ctx.compile(), so the candidate bodies we register are already inlined
    // themselves (the CLIF analogue of MIR registering candidates after
    // MIR_link/process_inlines).
    let aot = be.is_aot;
    let cur_name = if aot {
        cstr(unsafe { CL_AotFunName(cc) })
    } else {
        cstr(unsafe { CL_CurFuncName(cc) })
    };
    if let Err(e) = inline::run(ctx, aot, cur_name.clone()) {
        let (lmin, lmax) = (dbg_min as u32, dbg_max as u32);
        eprintln!(
            "AIWN inline failed in '{}' nodes={} lines={}..{}: {}",
            display_name,
            nodes.len(),
            lmin,
            lmax,
            e
        );
        return Err(e);
    }
    inline::register_candidate(
        inline::encode_sym(cstr_bytes(if aot {
            CL_AotFunName(cc)
        } else {
            CL_CurFuncName(cc)
        })),
        aot,
        &ctx.func,
        info.is_vargs != 0,
    );
    inline::report_stats();

    if cl_dump() {
        eprintln!("{}", ctx.func.display());
    }
    // Source-line span of the IR, for diagnostics ("which function is this?").
    // Computed in the earlier one-pass node scan; no second walk over `nodes`.
    let line_span: (u32, u32) = if dbg_min == 0 {
        (u32::MAX, 0)
    } else {
        (dbg_min as u32, dbg_max as u32)
    };
    // Export one selected interactive function for Wasm lowering experiments.
    // The native executable still installs native code for all functions.
    match wasm_export_request() {
        Some(WasmExportRequest::Function { name, path, runtime })
            if !aot && display_name == *name =>
        {
            let result = wasm_export::export(&ctx.func, &*isa, *runtime)
                .and_then(|bytes| std::fs::write(path, bytes).map_err(|error| error.to_string()));
            match result {
                Ok(()) => eprintln!("Cranelift WASM exported {name}"),
                Err(error) => eprintln!("Cranelift WASM export rejected {name}: {error}"),
            }
        }
        Some(WasmExportRequest::AuditAot) if aot => {
            // Audit the real stock AOT input without altering its output.
            match wasm_export::export(&ctx.func, &*isa, true) {
                Ok(_) => eprintln!("CL_WASM_AOT\tEMITTED\t{display_name}"),
                Err(error) => eprintln!("CL_WASM_AOT\tREJECT\t{display_name}\t{error}"),
            }
        }
        _ => {}
    }
    if is_wasm_aot {
        return wasm_export::compile_aot_bundle_func(
            &ctx.func,
            &*isa,
            &be,
            &display_name,
            unsafe { CL_AotFunName(cc) },
            res_sz,
        );
    }
    #[cfg(target_family = "wasm")]
    {
        let _ = heap;
        match wasm_export::compile_wasm_jit_func(&ctx.func, &*isa, &be, &display_name, res_sz) {
            Ok(exec) => {
                if !dbg_info.is_null() {
                    unsafe {
                        *dbg_info.add(0) = exec as *mut c_char;
                    }
                }
                Ok(exec)
            }
            Err(e) => {
                let (lmin, lmax) = line_span;
                eprintln!(
                    "CL wasm jit failed in '{}' nodes={} lines={}..{}: {}",
                    display_name,
                    nodes.len(),
                    lmin,
                    lmax,
                    e
                );
                Err(e)
            }
        }
    }
    #[cfg(not(target_family = "wasm"))]
    {
    let ctrl_plane = &mut state.ctrl;
    let compiled = ctx.compile(&*isa, &mut *ctrl_plane);
    let code = match compiled {
        Ok(c) => c,
        Err(e) => {
            let msg = format!("cranelift: {:?}", e);
            let (lmin, lmax) = line_span;
            eprintln!(
                "CL compile failed in '{}' nodes={} lines={}..{}",
                display_name,
                nodes.len(),
                lmin,
                lmax
            );
            if cl_dump_fail() {
                eprintln!("{}", ctx.func.display());
            }
            return Err(msg);
        }
    };
    let code_len = code.code_buffer().len();

    //
    // Source-line -> code-address map for DBG.Z.  `AiwniosCompile` hands us a
    // buffer sized 8*(max_line-min_line+2) and indexes it with
    // [ic_line-min_line]; the stock x86 emitter filled slot [ic_line-min_ln]
    // with the address of the first instruction emitted for that line.  We do
    // the same from Cranelift's srclocs (the SourceLoc we set from
    // rpn->ic_line).  Slots stay NULL when a line has no instructions, and
    // DbgInfoRead() later turns those into NULL entries.
    //
    // The single fill loop below uses CL_DbgInfoSlots() (the HolyC-side
    // allocation size) as the only bound, so a line outside the allocated
    // range can never write past the buffer.  `dbg_min`/`dbg_max` are still
    // needed for the `line_span` diagnostic emitted on compile failure.

    // Lay out data items after the code.
    let mut data_start = (code_len + 15) & !15usize;
    if data_start == 0 {
        data_start = 16;
    }
    let mut offsets: Vec<usize> = Vec::with_capacity(be.data.len());
    let mut cursor = data_start;
    for it in &be.data {
        let a = it.align.max(1);
        cursor = (cursor + a - 1) & !(a - 1);
        offsets.push(cursor);
        cursor += it.bytes.len();
    }
    let total = (cursor + 15) & !15usize;

    let exec = CL_CodeAlloc(heap, total.max(1) as i64);
    if exec.is_null() {
        return Err("code allocation failed".into());
    }
    let wp = CL_CodeWritePtr(exec) as *mut u8;
    let base = exec as usize;

    // Finalize all external relocations inside Cranelift now that the code
    // blob's final address is known.  Cranelift writes every PC-relative and
    // absolute displacement itself via `MachBufferFinalized::data_mut()`; the
    // backend never patches code bytes.  Short symbols are delegated to the
    // HolyC loader (registered below with CL_AddShortRef).
    ctx.finalize_relocs(base as u64, |name| {
        let target_name = match name {
            // SAFETY: every `ExternalName::testcase` in this module is built
            // from an ASCII-only format string (`dataN`, `__shortcall_N`,
            // `__call_*`, `__asmreloc_*`).  Borrow as &str with no allocation;
            // genuine CP437 names go through cp437_to_utf8()/from_utf8_lossy()
            // at the points where they leave Rust.
            ExternalName::TestCase(t) => std::str::from_utf8_unchecked(t.raw()),
            ExternalName::LibCall(lc) => {
                let which = match lc {
                    cranelift_codegen::ir::LibCall::Memcpy => 0,
                    cranelift_codegen::ir::LibCall::Memset => 1,
                    cranelift_codegen::ir::LibCall::Memmove => 2,
                    cranelift_codegen::ir::LibCall::Memcmp => 3,
                    _ => return None,
                };
                let (_, addr) = libcalls()[which];
                return Some(cranelift_codegen::ResolvedReloc::Absolute(addr as u64));
            }
            _ => return None,
        };
        if be.short_syms.contains_key(target_name) {
            return Some(cranelift_codegen::ResolvedReloc::Delegate);
        }
        if let Some(&idx) = be.data_by_name.get(target_name) {
            return Some(cranelift_codegen::ResolvedReloc::Absolute(
                (base + offsets[idx]) as u64,
            ));
        }
        if let Some(&addr) = be.call_targets.get(target_name) {
            return Some(cranelift_codegen::ResolvedReloc::Absolute(addr as u64));
        }

        // AIWN: a call copied out of an inlined non-leaf body is not in this
        // compile's own maps.  Its CLIF name embeds the stable HolyC symbol,
        // so resolve that symbol *now* (never a frozen code address from the
        // callee's compile: code heaps recycle addresses on redefinition).
        // An AOT short-ref name carries the same symbol; its disp32 is left
        // for the HolyC loader, with a fresh CCodeMisc owned by this compile
        // registered in the short-ref loop below.
        if target_name.starts_with("__ishort_") {
            return Some(cranelift_codegen::ResolvedReloc::Delegate);
        }
        if let Some(key) = inline::call_key(target_name)
            && let Some(csym) = inline::decode_sym_cstr(key)
        {
            let addr = unsafe { CL_SymValByName(csym.as_ptr()) } as usize;
            if addr != 0 {
                return Some(cranelift_codegen::ResolvedReloc::Absolute(addr as u64));
            }
        }
        None
    })
    .map_err(|e| e.to_string())?;

    // Re-borrow the (now relocated) code and copy it straight into the code
    // heap.  No intermediate Vec: MachBufferFinalized already owns the bytes.
    let code = ctx
        .compiled_code()
        .ok_or("no compiled code after finalization")?;
    let code_buf = code.code_buffer();
    ptr::copy_nonoverlapping(code_buf.as_ptr(), wp, code_len);
    // zero the rest
    ptr::write_bytes(wp.add(code_len), 0, total - code_len);
    for (i, it) in be.data.iter().enumerate() {
        ptr::copy_nonoverlapping(it.bytes.as_ptr(), wp.add(offsets[i]), it.bytes.len());
    }

    // Apply inline-asm relocations now that the blob's final address is known.
    // The HolyC side has already evaluated every symbolic operand through its
    // expression thunks; `addend` is the resulting value.  For labels the thunk
    // saw a blob-relative offset, so the blob base must be added here.
    for (data_idx, relocs) in &be.asm_relocs {
        let blob_off = offsets[*data_idx];
        let blob_base = base as i64 + blob_off as i64;
        let blob_len = be.data[*data_idx].bytes.len();
        for r in relocs {
            // In AOT an absolute JIT address is meaningless (module relocated
            // at load), so do not publish it.
            if r.kind == ASM_RELOC_EXPORT {
                if be.is_aot {
                    continue;
                }
                let label_addr = (blob_base + r.addend) as u64;
                let cname = std::ffi::CString::new(r.name.as_bytes())
                    .map_err(|_| "asm export name has an interior NUL".to_string())?;
                unsafe {
                    CL_AsmAddExport(
                        cname.as_ptr(),
                        label_addr,
                        (r.flags & ASM_RELOC_F_EXPORT) as i32,
                    );
                }
                if cl_debug() {
                    eprintln!("asm export {} = {:#x}", r.name, label_addr);
                }
                continue;
            }
            let rel_off = r.off as usize;
            let at = blob_off
                .checked_add(rel_off)
                .ok_or_else(|| format!("asm reloc offset overflow: {}", r.off))?;
            let w = r.width as usize;
            if w == 0 || w > 8 || !w.is_power_of_two() || rel_off + w > blob_len {
                return Err(format!(
                    "asm reloc out of bounds: off={} width={} blob_len={}",
                    r.off, r.width, blob_len
                ));
            }
            // AOT symbol imports: leave the site zeroed and register an IET
            // entry keyed by symbol name for the HolyC writer to drain.
            if be.is_aot
                && (r.kind == ASM_RELOC_ABS || r.kind == ASM_RELOC_REL)
                && !r.name.is_empty()
            {
                let dst = unsafe { std::slice::from_raw_parts_mut(wp.add(at), w) };
                dst.fill(0);
                let cname = std::ffi::CString::new(r.name.as_bytes())
                    .map_err(|_| "asm reloc name has an interior NUL".to_string())?;
                // Pick by RELOC KIND, not width: an ABS immediate (MOV RDI,imm)
                // needs IET_IMM_* (write the address), while a REL disp (CALL)
                // needs IET_REL_I32 (write a PC-relative displacement).
                let iet = match r.kind {
                    ASM_RELOC_REL => IET_REL_I32,
                    ASM_RELOC_ABS => {
                        if w == 4 {
                            IET_ASM_IMM32
                        } else {
                            IET_ASM_IMM64
                        }
                    }
                    _ => IET_ASM_IMM64,
                };
                unsafe {
                    CL_AotAsmRelocAdd(
                        wp.add(at) as *mut c_void,
                        cname.as_ptr(),
                        r.addend,
                        iet,
                        w as i64,
                    );
                }
                if cl_debug() {
                    eprintln!(
                        "asm aot reloc site=+{} name='{}' iet={} w={}",
                        at, r.name, iet, w
                    );
                }
                continue;
            }
            let mut s = r.addend;
            if r.kind == ASM_RELOC_LOCAL {
                s += blob_base;
                if r.flags & ASM_RELOC_F_REL != 0 {
                    s -= base as i64 + at as i64 + w as i64;
                }
            } else if r.kind == ASM_RELOC_REL {
                s -= base as i64 + at as i64 + w as i64;
            } else if r.kind == ASM_RELOC_FRAME {
                // The blob prologue sets RBP to the HolyC frame base (top of
                // frame).  A local at HolyC offset `off` lives at RBP-off, so
                // the encoded disp[RBP] must be the negation of the thunk's
                // resolved value (asm_frame_delta is folded into the prologue).
                s = -r.addend;
            }
            let dst = unsafe { std::slice::from_raw_parts_mut(wp.add(at), w) };
            dst.copy_from_slice(&s.to_le_bytes()[..w]);
            if cl_debug() {
                eprintln!(
                    "asm reloc blob+{} width={} kind={} flags={:#x} addend={:#x} name='{}' S={:#x} -> {:02x?}",
                    r.off, r.width, r.kind, r.flags, r.addend, r.name, s, dst
                );
            }
        }
    }

    // All PC-relative and absolute relocations were applied inside Cranelift
    // by `ctx.finalize_relocs()`.  The only remaining work is registering
    // short symbols with the HolyC loader (no byte write): FillInShortCalls
    // patches these sites once the AOT module's layout is final.
    for rel in code.buffer.relocs() {
        let target_name = match &rel.target {
            cranelift_codegen::RelocTarget::ExternalName(ExternalName::TestCase(t)) => {
                std::str::from_utf8_unchecked(t.raw())
            }
            _ => continue,
        };
        let at = unsafe { wp.add(rel.offset as usize) };
        if let Some(&m) = be.short_syms.get(target_name) {
            unsafe { CL_AddShortRef(m, at as *mut c_void) };
            if cl_debug() {
                eprintln!("short call reloc off={} name={}", rel.offset, target_name);
            }
        } else if let Some(key) = inline::call_key(target_name) {
            // Inherited from an inlined AOT body: create/look up the misc in
            // THIS compile's CCmpCtrl (the callee's is long gone) and register
            // the disp32 site against the stable symbol name.
            if let Some(csym) = inline::decode_sym_cstr(key) {
                let m = unsafe { CL_RelocMiscForName(cc, csym.as_ptr()) };
                if !m.is_null() {
                    unsafe { CL_AddShortRef(m, at as *mut c_void) };
                    if cl_debug() {
                        eprintln!(
                            "inlined short call reloc off={} name={}",
                            rel.offset, target_name
                        );
                    }
                }
            }
        }
    }

    // Finalize reloc slots (JIT: register CHashImport; AOT: loader fills in).
    for (i, it) in be.data.iter().enumerate() {
        if let Some(m) = it.misc {
            let slot_addr = unsafe { wp.add(offsets[i]) } as *mut c_void;
            if !be.is_aot {
                // Match the old backend: unresolved imports point at
                // DoNothing rather than NULL.
                unsafe {
                    let p = wp.add(offsets[i]) as *mut u64;
                    p.write_unaligned(CL_DoNothingAddr() as u64);
                }
            }
            unsafe {
                CL_FinalizeRelocEx(m, slot_addr, be.is_aot as i32);
            }
        }
    }
    // Cranelift emits its own relative jump tables in the code buffer. The
    // HolyC AOT writer still expects its separate misc table to be finalized.
    for (m, name, _cnt) in be.jmp_tables.iter() {
        let idx = *be.data_by_name.get(name).unwrap();
        let addr = unsafe { wp.add(offsets[idx]) } as *mut c_void;
        unsafe {
            CL_FinalizeJmpTab(*m, addr);
        }
    }

    if cl_debug() {
        let (lmin, lmax) = line_span;
        eprintln!(
            "FUNC '{}' at {:p} size {} aot={} nodes={} lines={}..{} verify={}",
            display_name,
            exec,
            total,
            be.is_aot,
            nodes.len(),
            lmin,
            lmax,
            verify_code() as i32
        );
    }
    if !res_sz.is_null() {
        *res_sz = total as i64;
    }
    if !dbg_info.is_null() {
        // Preserve the old DbgInfo contract: [0] = function start, then one
        // entry per source line (indexed by line - min_line).  This is the
        // single fill loop; the only bound is the HolyC-side allocation size
        // returned by CL_DbgInfoSlots, so an out-of-range line is skipped
        // instead of writing past the buffer.  `get_srclocs_sorted` makes
        // `or_insert` record the first instruction address for each line.
        let mut first: HashMap<i64, u32> = HashMap::new();
        for sl in code.buffer.get_srclocs_sorted() {
            let line = sl.loc.as_abs().bits() as i64;
            if line != 0 {
                first.entry(line).or_insert(sl.start);
            }
        }
        let slots = CL_DbgInfoSlots(dbg_info as *mut c_void);
        for (line, off) in first {
            let idx = line - dbg_min;
            if idx >= 0 && idx < slots {
                unsafe {
                    *dbg_info.add(idx as usize) =
                        (exec as *mut u8).add(off as usize) as *mut c_char;
                }
            }
        }
        unsafe {
            *dbg_info.add(0) = exec as *mut c_char;
        }
    }
    // The emitted bytes are now in the HolyC code heap; give Cranelift's
    // MachBufferInner box back to its per-thread pool for the next compile.
    state.ctx.recycle_code_buffer();
    Ok(exec)
    }
}

impl Backend {
    fn emit_cmp(
        &mut self,
        b: &mut FunctionBuilder,
        ty: i32,
        lb: Value,
        lr: i32,
        rb: Value,
        rr: i32,
    ) -> Value {
        let isf = Backend::is_f64(lr) || Backend::is_f64(rr);
        let cond = if isf {
            let a = self.as_f64(b, lb, lr);
            let c = self.as_f64(b, rb, rr);
            let cc = match ty {
                IC_EQ_EQ => FloatCC::Equal,
                IC_NE => FloatCC::NotEqual,
                IC_LT => FloatCC::LessThan,
                IC_GT => FloatCC::GreaterThan,
                IC_LE => FloatCC::LessThanOrEqual,
                _ => FloatCC::GreaterThanOrEqual,
            };
            b.ins().fcmp(cc, a, c)
        } else {
            let unsigned = raw_is_unsigned(lr) || raw_is_unsigned(rr);
            let cc = match ty {
                IC_EQ_EQ => IntCC::Equal,
                IC_NE => IntCC::NotEqual,
                IC_LT => {
                    if unsigned {
                        IntCC::UnsignedLessThan
                    } else {
                        IntCC::SignedLessThan
                    }
                }
                IC_GT => {
                    if unsigned {
                        IntCC::UnsignedGreaterThan
                    } else {
                        IntCC::SignedGreaterThan
                    }
                }
                IC_LE => {
                    if unsigned {
                        IntCC::UnsignedLessThanOrEqual
                    } else {
                        IntCC::SignedLessThanOrEqual
                    }
                }
                _ => {
                    if unsigned {
                        IntCC::UnsignedGreaterThanOrEqual
                    } else {
                        IntCC::SignedGreaterThanOrEqual
                    }
                }
            };
            b.ins().icmp(cc, lb, rb)
        };
        b.ins().uextend(types::I64, cond)
    }

    fn binop_bits(
        &mut self,
        b: &mut FunctionBuilder,
        ty: i32,
        lb: Value,
        lr: i32,
        rb: Value,
        rr: i32,
    ) -> Result<Value, String> {
        let isf = Backend::is_f64(lr) || Backend::is_f64(rr);
        let r = match ty {
            IC_ADD_EQ => {
                if isf {
                    let a = self.as_f64(b, lb, lr);
                    let c = self.as_f64(b, rb, rr);
                    let v = b.ins().fadd(a, c);
                    self.box_float(b, v, lr)
                } else {
                    b.ins().iadd(lb, rb)
                }
            }
            IC_SUB_EQ => {
                if isf {
                    let a = self.as_f64(b, lb, lr);
                    let c = self.as_f64(b, rb, rr);
                    let v = b.ins().fsub(a, c);
                    self.box_float(b, v, lr)
                } else {
                    b.ins().isub(lb, rb)
                }
            }
            IC_MUL_EQ => {
                if isf {
                    let a = self.as_f64(b, lb, lr);
                    let c = self.as_f64(b, rb, rr);
                    let v = b.ins().fmul(a, c);
                    self.box_float(b, v, lr)
                } else {
                    b.ins().imul(lb, rb)
                }
            }
            IC_DIV_EQ => {
                if isf {
                    let a = self.as_f64(b, lb, lr);
                    let c = self.as_f64(b, rb, rr);
                    let v = b.ins().fdiv(a, c);
                    self.box_float(b, v, lr)
                } else if raw_is_unsigned(lr) || raw_is_unsigned(rr) {
                    b.ins().udiv(lb, rb)
                } else {
                    b.ins().sdiv(lb, rb)
                }
            }
            IC_LSH_EQ => b.ins().ishl(lb, rb),
            IC_RSH_EQ => {
                if raw_is_unsigned(lr) {
                    b.ins().ushr(lb, rb)
                } else {
                    b.ins().sshr(lb, rb)
                }
            }
            IC_AND_EQ => b.ins().band(lb, rb),
            IC_OR_EQ => b.ins().bor(lb, rb),
            IC_XOR_EQ => b.ins().bxor(lb, rb),
            IC_MOD_EQ => {
                // Same inline F64 fix as IC_MOD above.
                if isf {
                    let a = self.as_f64(b, lb, lr);
                    let c = self.as_f64(b, rb, rr);
                    self.fmod_inline(b, a, c, lr)
                } else if raw_is_unsigned(lr) || raw_is_unsigned(rr) {
                    b.ins().urem(lb, rb)
                } else {
                    b.ins().srem(lb, rb)
                }
            }
            _ => return Err("bad compound op".into()),
        };
        Ok(r)
    }

    // For compound assignments, combine the old lhs value with the rhs; for
    // plain `=` the rhs is already the expression result.
    fn compound_rhs(
        &mut self,
        b: &mut FunctionBuilder,
        ty: i32,
        old: Value,
        lhs_raw: i32,
        rbits: Value,
        rhs_raw: i32,
    ) -> Result<Value, String> {
        if ty == IC_EQ {
            Ok(rbits)
        } else {
            self.binop_bits(b, ty, old, lhs_raw, rbits, rhs_raw)
        }
    }

    fn reloc_symbol(&mut self, m: *mut CCodeMisc) -> Result<Rc<str>, String> {
        let key = m as usize;
        if let Some(n) = self.reloc_syms.get(&key) {
            return Ok(n.clone());
        }
        let name = self.add_data(vec![0u8; 8], 8, Some(m));
        self.reloc_syms.insert(key, name.clone());
        Ok(name)
    }
}

// ---------------------------------------------------------------------------
// Cranelift verifier control
// ---------------------------------------------------------------------------
// The verifier costs real time and is off by default (`--verify-code` turns it
// on).  `AIWN_VERIFY_CODE=1` in the environment forces it on regardless of the
// flag, which is what the development harnesses use so a miscompile is caught
// even when the command line was typed by hand.
use std::sync::atomic::{AtomicI32, AtomicU8, Ordering};

static VERIFY_CODE: AtomicU8 = AtomicU8::new(0);

// Cranelift opt levels: 0=none, 1=speed, 2=speed_and_size.  The bootstrap
// compiler defaults to the most optimisations (speed_and_size); runtime JIT
// defaults to speed so keypress-driven compiles stay snappy.
static AOT_OPT_LEVEL: AtomicI32 = AtomicI32::new(2);
static JIT_OPT_LEVEL: AtomicI32 = AtomicI32::new(1);

fn opt_level_string(level: i32) -> &'static str {
    match level {
        0 => "none",
        1 => "speed",
        _ => "speed_and_size",
    }
}

#[inline]
fn verify_code() -> bool {
    VERIFY_CODE.load(Ordering::Relaxed) != 0 || env_verify()
}

/// Enable or disable Cranelift IR verification.
///
/// # Safety
/// Safe to call from C at any time; updates a process-wide atomic flag.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_SetVerifyCode(on: i32) {
    VERIFY_CODE.store(if on != 0 { 1 } else { 0 }, Ordering::Relaxed);
}

/// Return non-zero if Cranelift IR verification is enabled.
///
/// # Safety
/// Safe to call from C at any time; reads a process-wide atomic flag.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_GetVerifyCode() -> i32 {
    verify_code() as i32
}

/// Set the Cranelift opt level.  `which`: 0 = bootstrap/AOT, 1 = runtime JIT.
/// `level`: 0 = none, 1 = speed, 2 = speed_and_size.  Invalid values are
/// ignored so a misconfigured HolyC call cannot break the next compile.
///
/// # Safety
/// Safe to call from C at any time; updates a process-wide atomic flag.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_SetOptLevel(which: i32, level: i32) {
    if !(0..=2).contains(&level) {
        return;
    }
    match which {
        0 => AOT_OPT_LEVEL.store(level, Ordering::Relaxed),
        1 => JIT_OPT_LEVEL.store(level, Ordering::Relaxed),
        _ => {}
    }
}

/// Return the configured Cranelift opt level for `which` (0 = AOT, 1 = JIT),
/// or -1 for an invalid selector.
///
/// # Safety
/// Safe to call from C at any time; reads a process-wide atomic flag.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_GetOptLevel(which: i32) -> i32 {
    match which {
        0 => AOT_OPT_LEVEL.load(Ordering::Relaxed),
        1 => JIT_OPT_LEVEL.load(Ordering::Relaxed),
        _ => -1,
    }
}

/// Parse the CLI strings (`"none"`, `"speed"`, `"speed_and_size"`) into a level code.
///
/// # Safety
/// `name` must be null or a valid NUL-terminated C string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_OptLevelFromName(name: *const c_char) -> i32 {
    let s = unsafe { cstr(name) }.to_ascii_lowercase();
    match s.as_str() {
        "none" => 0,
        "speed" => 1,
        "speed_and_size" => 2,
        _ => -1,
    }
}

// ---------------------------------------------------------------------------
// C entry point
// ---------------------------------------------------------------------------
/// Compile a HolyC IR function owned by `cctrl` and return its executable entry.
///
/// # Safety
/// `cctrl` must point to a valid `CCmpCtrl` for the duration of the call.
/// `res_sz`, `dbg_info`, and `heap` must each be null or valid pointers to
/// caller-owned storage matching the `OptPassFinal` C ABI.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_Compile(
    cctrl: *mut CCmpCtrl,
    res_sz: *mut i64,
    dbg_info: *mut *mut c_char,
    heap: *mut CHeapCtrl,
) -> *mut c_char {
    // Discard AOT asm reloc records left by a previous compile on this thread.
    unsafe { CL_AotAsmRelocClear() };
    // The crate is built with `panic = "abort"`, so a panic cannot be caught:
    // `catch_unwind` would only suggest a recovery that cannot happen.  Normal
    // compile failures are returned as a null result (and printed); a panic is
    // an irrecoverable process abort, as the C backend's fatal errors are.
    match unsafe { compile_impl(cctrl, res_sz, dbg_info, heap) } {
        Ok(p) => p as *mut c_char,
        Err(e) => {
            eprintln!("cranelift backend: {}", e);
            ptr::null_mut()
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;

    fn make_node(idx: i32, op: i32, raw: i32) -> ClFlatNode {
        ClFlatNode {
            idx,
            order_pos: idx,
            op,
            next: -1,
            prev: -1,
            fwd: -1,
            arg1: -1,
            arg2: -1,
            callee: -1,
            length: 0,
            raw,
            flags: 0,
            line: idx + 1,
            pad: 0,
            integer: 0,
            misc2: ptr::null_mut(),
            misc3: ptr::null_mut(),
            misc4: ptr::null_mut(),
        }
    }

    struct MockState {
        chunks: Vec<[ClFlatNode; 32]>,
        chunk_ptrs: Vec<*const ClFlatNode>,
        order: Vec<i32>,
        info: FuncInfo,
        name: std::ffi::CString,
        allocs: Vec<(*mut u8, std::alloc::Layout)>,
    }

    impl MockState {
        fn new(name: &str, frame_size: i64, param_count: i64) -> Self {
            let mut s = Self {
                chunks: Vec::new(),
                chunk_ptrs: Vec::new(),
                order: Vec::new(),
                info: FuncInfo {
                    frame_size,
                    param_count,
                    is_vargs: 0,
                    has_cur_fun: 1,
                    strings_on_heap: 0,
                    is_aot: 0,
                },
                name: std::ffi::CString::new(name).unwrap(),
                allocs: Vec::new(),
            };
            // CIRArray slot 0 is the reserved sentinel; real nodes start at 1.
            s.push(make_node(0, IC_NOP, RT_I64I));
            s
        }

        fn push(&mut self, mut node: ClFlatNode) -> i32 {
            let idx = self.order.len() as i32;
            node.idx = idx;
            node.order_pos = idx;
            let ci = (idx as usize) >> CIR_CHUNK_BITS;
            let si = (idx as usize) & (CIR_CHUNK_MASK as usize);
            while self.chunks.len() <= ci {
                self.chunks.push([make_node(0, IC_NOP, RT_I64I); 32]);
            }
            self.chunks[ci][si] = node;
            self.order.push(idx);
            idx
        }

        fn freeze_ptrs(&mut self) {
            self.chunk_ptrs = self.chunks.iter().map(|c| c.as_ptr()).collect();
        }

        fn clear_allocs(&mut self) {
            for (p, layout) in self.allocs.drain(..) {
                unsafe { std::alloc::dealloc(p, layout) };
            }
        }
    }

    impl Drop for MockState {
        fn drop(&mut self) {
            self.clear_allocs();
        }
    }

    thread_local! {
        static MOCK: RefCell<Option<MockState>> = const { RefCell::new(None) };
    }

    /// cbindgen:ignore
    mod mock_c_bridge {
        use super::*;

        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_IrArrayBuild(_cc: *mut CCmpCtrl) -> CLIrArray {
            MOCK.with(|m| {
                let b = m.borrow();
                let s = b.as_ref().expect("mock state set");
                CLIrArray {
                    chunks: s.chunk_ptrs.as_ptr(),
                    order: s.order.as_ptr(),
                    n: s.order.len() as i32,
                    n_order: s.order.len() as i32,
                }
            })
        }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GetFuncInfo(_cc: *mut CCmpCtrl, out: *mut FuncInfo) {
            MOCK.with(|m| {
                let b = m.borrow();
                let s = b.as_ref().unwrap();
                unsafe { *out = s.info };
            });
        }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunMemberCount(_cc: *mut CCmpCtrl) -> i64 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunMemberSlot(_cc: *mut CCmpCtrl, _i: i64, _out: *mut i64) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunMemberRaw(_cc: *mut CCmpCtrl, _i: i64) -> i32 { RT_I64I }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_CurFuncName(_cc: *mut CCmpCtrl) -> *const c_char {
            MOCK.with(|m| m.borrow().as_ref().unwrap().name.as_ptr())
        }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_AotFunName(_cc: *mut CCmpCtrl) -> *const c_char { ptr::null() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_ProArgIndex(_cc: *mut CCmpCtrl, _i: i64) -> u32 { CL_NODE_NONE }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_ProArgCount(_cc: *mut CCmpCtrl) -> i64 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_MiscLo(_m: *mut CCodeMisc) -> i64 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_MiscHi(_m: *mut CCodeMisc) -> i64 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_MiscInteger(_m: *mut CCodeMisc) -> i64 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_MiscStrLen(_m: *mut CCodeMisc) -> i64 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_MiscStr(_m: *mut CCodeMisc) -> *mut c_char { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_MiscDft(_m: *mut CCodeMisc) -> *mut CCodeMisc { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_MiscJmpCount(_m: *mut CCodeMisc) -> i64 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_MiscJmpAt(_m: *mut CCodeMisc, _i: i64) -> *mut CCodeMisc { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_MiscStealStr(_m: *mut CCodeMisc) {}
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GlobalKind(_g: *mut CHashGlblVar) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GlobalPtr(_g: *mut CHashGlblVar) -> *mut c_void { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GlobalOrigPtr(_g: *mut CHashGlblVar) -> *mut c_void { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GlobalRawType(_g: *mut CHashGlblVar) -> i32 { RT_I64I }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GlobalFunFlags(_g: *mut CHashGlblVar) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GlobalFunArity(_g: *mut CHashGlblVar) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GlobalFunArgRaw(_g: *mut CHashGlblVar, _i: i64) -> i32 { RT_I64I }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GlobalFunRetRaw(_g: *mut CHashGlblVar) -> i32 { RT_I64I }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GlobalName(_g: *mut CHashGlblVar) -> *const c_char { c"".as_ptr() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_RelocMiscForName(_cc: *mut CCmpCtrl, _name: *const c_char) -> *mut CCodeMisc { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_GlobalRelocMisc(_cc: *mut CCmpCtrl, _g: *mut CHashGlblVar) -> *mut CCodeMisc { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_RelocName(_m: *mut CCodeMisc) -> *const c_char { c"".as_ptr() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunArityByName(_name: *const c_char) -> i32 { -1 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunVargsByName(_name: *const c_char) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunArgRawByName(_name: *const c_char, _i: i64) -> i32 { RT_UNDEF }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunCImportKindByName(_name: *const c_char) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunCImportKindByAddr(_addr: *mut c_void) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunArgRawByAddr(_addr: *mut c_void, _i: i64) -> i32 { RT_UNDEF }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunVargsByAddr(_addr: *mut c_void) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunArgDefaultByName(_name: *const c_char, _i: i64, _out: *mut i64) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_SymValByName(_name: *const c_char) -> *mut c_void { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_AsmRelocCount(_relocs: *mut c_void) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_AsmRelocAt(_relocs: *mut c_void, _i: i32, _out: *mut AsmRelocOut) {}
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_AsmAddExport(_name: *const c_char, _val: u64, _is_export: i32) {}
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_AotAsmRelocClear() {}
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_AotAsmRelocAdd(_site: *mut c_void, _name: *const c_char, _offset: i64, _typ: i64, _width: i64) {}
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FunNodeArity(_fun: *mut CHashFun) -> i32 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_CodeAlloc(_heap: *mut CHeapCtrl, sz: i64) -> *mut c_void {
            let len = (sz.max(16) as usize + 15) & !15;
            let layout = std::alloc::Layout::from_size_align(len, 16).unwrap();
            let p = unsafe { std::alloc::alloc_zeroed(layout) };
            MOCK.with(|m| {
                if let Some(s) = m.borrow_mut().as_mut() {
                    s.allocs.push((p, layout));
                }
            });
            p.cast()
        }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_CodeWritePtr(exec: *mut c_void) -> *mut c_void { exec }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FinalizeRelocEx(_m: *mut CCodeMisc, _exec_slot: *mut c_void, _is_aot: i32) {}
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FinalizeShortReloc(_m: *mut CCodeMisc, _exec_slot: *mut c_void) {}
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_RelocAddend(_m: *mut CCodeMisc) -> i64 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_AddShortRef(_m: *mut CCodeMisc, _exec_addr: *mut c_void) {}
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FinalizeJmpTab(_m: *mut CCodeMisc, _exec_addr: *mut c_void) {}
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_DbgInfoSlots(_dbg_info: *mut c_void) -> i64 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_DoNothingAddr() -> *mut c_void { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn __HC_NoteBadNode(_p: *mut c_void, _ty: i64) {}
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_MakeFFIThunk(_heap: *mut CHeapCtrl, _fptr: *mut c_void, _arity: i64) -> *mut c_void { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_FFI_Dispatch(_fptr: *mut c_void, _nargs: i64, _args: *mut i64) -> i64 { 0 }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_Addr_FFIDispatch() -> *mut c_void { ptr::null_mut() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_Sin(x: f64) -> f64 { x.sin() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_Cos(x: f64) -> f64 { x.cos() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_Tan(x: f64) -> f64 { x.tan() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_Atan(x: f64) -> f64 { x.atan() }
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn CL_Pow(x: f64, y: f64) -> f64 { x.powf(y) }
        #[cfg(feature = "wasm-hcrt")]
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn AiwnWasmDataAlloc(_sz: usize) -> *mut c_void { ptr::null_mut() }
        #[cfg(feature = "wasm-hcrt")]
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn AiwnWasmDataBase() -> *mut c_void { ptr::null_mut() }
        #[cfg(feature = "wasm-hcrt")]
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn AiwnWasmDataUsed() -> usize { 0 }
        #[cfg(feature = "wasm-hcrt")]
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn AiwnWasmDataStart() -> usize { 0 }
        #[cfg(feature = "wasm-hcrt")]
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn AiwnWasmDataMark() {}
    }

    fn run_mock_compile(mut state: MockState) -> i64 {
        state.freeze_ptrs();
        MOCK.with(|m| *m.borrow_mut() = Some(state));
        unsafe {
            CL_SetOptLevel(1, 0); // opt_level=none for fast Miri execution
            let mut sz: i64 = 0;
            let code = CL_Compile(ptr::null_mut(), &mut sz, ptr::null_mut(), ptr::null_mut());
            assert!(!code.is_null(), "CL_Compile returned null");
            MOCK.with(|m| *m.borrow_mut() = None);
            // Release thread-local ReuseState so Miri reports zero leaks.
            let p = REUSE_PTR.with(|c| c.replace(ptr::null_mut()));
            if !p.is_null() {
                drop(Box::from_raw(p));
            }
            sz
        }
    }

    #[test]
    fn opt_level_and_verify_c_abi() {
        unsafe {
            CL_SetVerifyCode(1);
            assert_eq!(CL_GetVerifyCode(), 1);
            CL_SetVerifyCode(0);
            assert_eq!(CL_GetVerifyCode(), 0);

            CL_SetOptLevel(0, 2);
            assert_eq!(CL_GetOptLevel(0), 2);
            CL_SetOptLevel(1, 1);
            assert_eq!(CL_GetOptLevel(1), 1);
            CL_SetOptLevel(1, 99); // invalid ignored
            assert_eq!(CL_GetOptLevel(1), 1);
            assert_eq!(CL_GetOptLevel(9), -1);

            assert_eq!(CL_OptLevelFromName(c"none".as_ptr()), 0);
            assert_eq!(CL_OptLevelFromName(c"SPEED".as_ptr()), 1);
            assert_eq!(CL_OptLevelFromName(c"speed_and_size".as_ptr()), 2);
            assert_eq!(CL_OptLevelFromName(c"invalid".as_ptr()), -1);
            assert_eq!(CL_OptLevelFromName(ptr::null()), -1);
        }
    }

    #[test]
    fn compile_int_alu_bitwise_cmp_and_locals() {
        let mut st = MockState::new("mock_int_alu", 32, 0);
        // local0 = 42
        let mut n = make_node(0, IC_BASE_PTR, RT_I64I);
        n.integer = (-8i64) as u64;
        st.push(n);
        let mut c42 = make_node(0, IC_I64, RT_I64I);
        c42.integer = 42;
        st.push(c42);
        st.push(make_node(0, IC_EQ, RT_I64I));
        st.push(make_node(0, IC_NOP, RT_I64I));

        // local0 += 7; local0 -= 2; local0 *= 3; ++local0; local0--;
        for &(op, imm) in &[(IC_ADD_EQ, 7u64), (IC_SUB_EQ, 2), (IC_MUL_EQ, 3)] {
            let mut bp = make_node(0, IC_BASE_PTR, RT_I64I);
            bp.integer = (-8i64) as u64;
            st.push(bp);
            let mut ci = make_node(0, IC_I64, RT_I64I);
            ci.integer = imm;
            st.push(ci);
            st.push(make_node(0, op, RT_I64I));
            st.push(make_node(0, IC_NOP, RT_I64I));
        }
        for &op in &[IC_PRE_INC, IC_POST_DEC] {
            let mut bp = make_node(0, IC_BASE_PTR, RT_I64I);
            bp.integer = (-8i64) as u64;
            st.push(bp);
            st.push(make_node(0, op, RT_I64I));
            st.push(make_node(0, IC_NOP, RT_I64I));
        }

        // Compute ((local0 + 5) - 1) * 3 / 2 % 7 & 15 | 4 ^ 1 << 1 >> 1
        let mut bp = make_node(0, IC_BASE_PTR, RT_I64I);
        bp.integer = (-8i64) as u64;
        st.push(bp);
        for &(op, imm) in &[
            (IC_ADD, 5u64),
            (IC_SUB, 1),
            (IC_MUL, 3),
            (IC_DIV, 2),
            (IC_MOD, 7),
            (IC_AND, 15),
            (IC_OR, 4),
            (IC_XOR, 1),
            (IC_LSH, 1),
            (IC_RSH, 1),
        ] {
            let mut ci = make_node(0, IC_I64, RT_I64I);
            ci.integer = imm;
            st.push(ci);
            st.push(make_node(0, op, RT_I64I));
        }
        // Unary ops & comparisons
        st.push(make_node(0, IC_NEG, RT_I64I));
        st.push(make_node(0, IC_BNOT, RT_I64I));
        st.push(make_node(0, IC_LNOT, RT_I64I));
        st.push(make_node(0, IC_TO_BOOL, RT_I64I));
        let mut c0 = make_node(0, IC_I64, RT_I64I);
        c0.integer = 0;
        st.push(c0);
        st.push(make_node(0, IC_LT, RT_I64I));
        st.push(make_node(0, IC_RET, RT_I64I));

        assert!(run_mock_compile(st) > 0);
    }

    #[test]
    fn compile_f64_arithmetic_casts_and_branches() {
        let mut st = MockState::new("mock_f64_cfg", 32, 0);
        // F64 local = 3.5 + 2.5 * 2.0 - 1.0 / 2.0
        let mut bp = make_node(0, IC_BASE_PTR, RT_F64);
        bp.integer = (-8i64) as u64;
        st.push(bp);
        let mut f1 = make_node(0, IC_F64, RT_F64);
        f1.integer = 3.5f64.to_bits();
        st.push(f1);
        let mut f2 = make_node(0, IC_F64, RT_F64);
        f2.integer = 2.5f64.to_bits();
        st.push(f2);
        st.push(make_node(0, IC_ADD, RT_F64));
        let mut f3 = make_node(0, IC_F64, RT_F64);
        f3.integer = 2.0f64.to_bits();
        st.push(f3);
        st.push(make_node(0, IC_MUL, RT_F64));
        st.push(make_node(0, IC_SQRT, RT_F64));
        st.push(make_node(0, IC_NEG, RT_F64));
        st.push(make_node(0, IC_ABS, RT_F64));
        st.push(make_node(0, IC_EQ, RT_F64));
        st.push(make_node(0, IC_NOP, RT_F64));

        // Branch on (local > 1.0)
        let mut bp2 = make_node(0, IC_BASE_PTR, RT_F64);
        bp2.integer = (-8i64) as u64;
        st.push(bp2);
        let mut f_one = make_node(0, IC_F64, RT_F64);
        f_one.integer = 1.0f64.to_bits();
        st.push(f_one);
        st.push(make_node(0, IC_GT, RT_I64I));
        let mut lbl_misc = CCodeMisc { _p: ptr::null_mut() };
        let mut br = make_node(0, IC_GOTO_IF, RT_I64I);
        br.integer = (&mut lbl_misc as *mut CCodeMisc) as usize as u64;
        st.push(br);

        let mut c10 = make_node(0, IC_I64, RT_I64I);
        c10.integer = 10;
        st.push(c10);
        st.push(make_node(0, IC_RET, RT_I64I));

        let mut lbl = make_node(0, IC_LABEL, RT_I64I);
        lbl.integer = (&mut lbl_misc as *mut CCodeMisc) as usize as u64;
        st.push(lbl);
        let mut bp3 = make_node(0, IC_BASE_PTR, RT_F64);
        bp3.integer = (-8i64) as u64;
        st.push(bp3);
        st.push(make_node(0, IC_TO_I64, RT_I64I));
        st.push(make_node(0, IC_RET, RT_I64I));

        assert!(run_mock_compile(st) > 0);
    }

    #[test]
    fn compile_narrow_deref_regs_math_bitops_and_nop_fastpath() {
        // 1. Single IC_NOP fast-path.
        let mut nop_st = MockState::new("mock_nop", 0, 0);
        nop_st.push(make_node(0, IC_NOP, RT_I64I));
        assert!(run_mock_compile(nop_st) >= 0);

        // 2. Narrow loads/stores, addr_of/deref, ireg/freg, math, bitops, compound assigns.
        let mut st = MockState::new("mock_rich", 64, 0);

        // Exercise narrow load/store widths via frame locals at different offsets.
        for &(i, raw) in [
            (1i64, RT_I8I),
            (2, RT_U8I),
            (3, RT_I16I),
            (4, RT_U16I),
            (5, RT_I32I),
            (6, RT_U32I),
        ]
        .iter()
        {
            let off = (-8 * i) as u64;
            let mut bp = make_node(0, IC_BASE_PTR, raw);
            bp.integer = off;
            st.push(bp);
            let mut v = make_node(0, IC_I64, raw);
            v.integer = 7;
            st.push(v);
            st.push(make_node(0, IC_EQ, raw));
            let mut bp2 = make_node(0, IC_BASE_PTR, raw);
            bp2.integer = off;
            st.push(bp2);
            st.push(make_node(0, IC_ADDR_OF, RT_I64I));
            st.push(make_node(0, IC_DEREF, raw));
            st.push(make_node(0, IC_COMMA, raw));
        }

        // Remaining compound assignments + pre_dec / post_inc.
        for &op in &[
            IC_DIV_EQ, IC_MOD_EQ, IC_AND_EQ, IC_OR_EQ, IC_XOR_EQ, IC_LSH_EQ, IC_RSH_EQ,
        ] {
            let mut bp = make_node(0, IC_BASE_PTR, RT_I64I);
            bp.integer = (-8i64) as u64;
            st.push(bp);
            let mut v = make_node(0, IC_I64, RT_I64I);
            v.integer = 2;
            st.push(v);
            st.push(make_node(0, op, RT_I64I));
        }
        for &op in &[IC_POST_INC, IC_PRE_DEC] {
            let mut bp = make_node(0, IC_BASE_PTR, RT_I64I);
            bp.integer = (-8i64) as u64;
            st.push(bp);
            st.push(make_node(0, op, RT_I64I));
        }

        // Virtual ireg & freg locals + typecast + unary math ops.
        let mut ir = make_node(0, IC_IREG, RT_I64I);
        ir.integer = 1;
        st.push(ir);
        let mut c9 = make_node(0, IC_I64, RT_I64I);
        c9.integer = 9;
        st.push(c9);
        st.push(make_node(0, IC_EQ, RT_I64I));
        st.push(make_node(0, IC_POS, RT_I64I));
        st.push(make_node(0, IC_SQR_I64, RT_I64I));
        st.push(make_node(0, IC_SQR_U64, RT_U64I));
        st.push(make_node(0, IC_SIGN_I64, RT_I64I));
        st.push(make_node(0, IC_TO_F64, RT_F64));
        st.push(make_node(0, IC_SQR, RT_F64));
        st.push(make_node(0, IC_SIN, RT_F64));
        st.push(make_node(0, IC_COS, RT_F64));
        st.push(make_node(0, IC_TAN, RT_F64));
        st.push(make_node(0, IC_ATAN, RT_F64));
        let mut f2 = make_node(0, IC_F64, RT_F64);
        f2.integer = 2.0f64.to_bits();
        st.push(f2);
        st.push(make_node(0, IC_POW, RT_F64));
        st.push(make_node(0, IC_TYPECAST, RT_I64I));

        // Comparisons: EQ_EQ, NE, LE, GE.
        for &op in &[IC_EQ_EQ, IC_NE, IC_LE, IC_GE] {
            let mut c1 = make_node(0, IC_I64, RT_I64I);
            c1.integer = 1;
            st.push(c1);
            st.push(make_node(0, op, RT_I64I));
        }

        // Bit ops: BT, BTS, BTR, BTC, LBTS, LBTR, LBTC.
        for &op in &[IC_BT, IC_BTS, IC_BTR, IC_BTC, IC_LBTS, IC_LBTR, IC_LBTC] {
            let mut bp = make_node(0, IC_BASE_PTR, RT_I64I);
            bp.integer = (-8i64) as u64;
            st.push(bp);
            st.push(make_node(0, IC_ADDR_OF, RT_I64I));
            let mut bit = make_node(0, IC_I64, RT_I64I);
            bit.integer = 3;
            st.push(bit);
            st.push(make_node(0, op, RT_I64I));
            st.push(make_node(0, IC_COMMA, RT_I64I));
        }

        // Unconditional goto over dead code.
        let mut lbl_misc = CCodeMisc { _p: ptr::null_mut() };
        let mut jmp = make_node(0, IC_GOTO, RT_I64I);
        jmp.integer = (&mut lbl_misc as *mut CCodeMisc) as usize as u64;
        st.push(jmp);
        let mut dead = make_node(0, IC_I64, RT_I64I);
        dead.integer = 999;
        st.push(dead);
        let mut lbl = make_node(0, IC_LABEL, RT_I64I);
        lbl.integer = (&mut lbl_misc as *mut CCodeMisc) as usize as u64;
        st.push(lbl);

        let mut retv = make_node(0, IC_I64, RT_I64I);
        retv.integer = 0;
        st.push(retv);
        st.push(make_node(0, IC_RET, RT_I64I));

        assert!(run_mock_compile(st) > 0);
    }

    #[test]
    fn cp437_decode_basic() {
        assert_eq!(cp437_to_utf8(b""), "");
        assert_eq!(cp437_to_utf8(b"abc_123"), "abc_123");
        assert_eq!(cp437_to_utf8(&[0xE3]), "π");
        assert_eq!(cp437_to_utf8(&[0xE9]), "Θ");
        assert_eq!(cp437_to_utf8(&[0xE8]), "Φ");
        // A mixed symbol name: the high byte becomes a stable Unicode char
        // instead of U+FFFD, so it stays usable as a Rust-side identifier.
        assert_eq!(cp437_to_utf8(&[b'l', b'e', b'n', b'_', 0xE3]), "len_π");
    }

    #[test]
    fn cp437_decode_table_edges() {
        // First and last high-half entries, plus a box-drawing char.
        assert_eq!(cp437_to_utf8(&[0x80, 0x9F, 0xB0, 0xFF]), "Çƒ░\u{00A0}");
        // The full high half must decode without panicking and never emit U+FFFD.
        let all: Vec<u8> = (0x80u8..=0xFF).collect();
        let s = cp437_to_utf8(&all);
        assert_eq!(s.chars().count(), 128);
        assert!(!s.contains('\u{FFFD}'));
    }
}
