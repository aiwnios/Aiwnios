//! AIWN: HolyC-specific inlining heuristic on top of Cranelift's inlining
//! library.
//!
//! Cranelift deliberately supplies no heuristics: `Context::inline()` walks
//! direct calls and asks an `Inline` implementation what to do (see
//! `vendor/cranelift-codegen/src/inline.rs`).  This module is that
//! implementation, mirroring the MIR backend's `aiwn_inline_func_eligible` /
//! `aiwn_mark_inline_calls` rules:
//!
//! - Callee identity is a stable HolyC symbol name, never a code address.
//!   Direct calls are emitted with an ASCII name that embeds the hex-encoded
//!   CP437 symbol (`__icall_<seq>_<hex>` / `__ishort_<seq>_<hex>`); the
//!   address-derived part of the old name is only a relocation key.  No
//!   address-based fallback exists: recycled code addresses alias unrelated
//!   imports.
//! - A candidate body is at most 50 simplified instructions (CLIF after this
//!   function's own inlining pass), is non-vararg, has one i64 result, and has
//!   no raw-asm / blob / segment / pinned-register / indirect-call / tail-call
//!   instructions.  Direct calls to stable HolyC symbols ARE allowed: their
//!   CLIF name carries the symbol, so an inlined copy can be re-resolved in
//!   the caller's finalize pass without the callee's relocation tables.
//!   Its single frame slot is the HolyC top alloca.
//! - A candidate that calls itself or the current caller is rejected, as is a
//!   call whose caller would grow past 200 instructions (50% growth bound).
//! - JIT and AOT bodies live in separate namespaces: a JIT thunk address must
//!   never be spliced into an AOT blob, or vice versa.
//!
//! Bodies are registered after they have themselves been through the inliner,
//! which is the CLIF analogue of MIR registering candidates after
//! `MIR_link`/`process_inlines`.

use std::borrow::Cow;
use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::ffi::CString;
use std::rc::Rc;
use std::sync::OnceLock;

use cranelift_codegen::inline::{Inline, InlineCommand};
use cranelift_codegen::ir::{
    ExternalName, FuncRef, Inst, InstructionData, Opcode, function::Function,
};
use cranelift_codegen::ir::{Value, types};

/// MIR_MAX_INSNS_FOR_CALL_INLINE (vendor/mir/mir.c:4142).
const MAX_CALLEE_INSNS: usize = 50;
/// MIR_MAX_INSNS_FOR_INLINE (vendor/mir/mir.c:4139).
const MAX_CALLER_INSNS: usize = 200;
/// MIR_MAX_FUNC_INLINE_GROWTH, in percent (vendor/mir/mir.c:4146).
const MAX_FUNC_GROWTH_PCT: usize = 50;

fn inline_debug() -> bool {
    static CACHE: OnceLock<bool> = OnceLock::new();
    *CACHE.get_or_init(|| std::env::var_os("AIWN_INLINE_DBG").is_some())
}

/// ASCII encoding of a raw CP437 symbol name, used in `ExternalName::testcase`
/// (which requires ASCII alphanumeric/underscore bytes) and as registry key.
pub fn encode_sym(bytes: &[u8]) -> String {
    let mut s = String::with_capacity(8 + bytes.len() * 2);
    for &b in bytes {
        s.push(char::from_digit((b >> 4) as u32, 16).unwrap());
        s.push(char::from_digit((b & 15) as u32, 16).unwrap());
    }
    s
}

/// Recover the stable symbol key from a synthetic direct-call name.  The
/// per-site serial before the separator is *not* an identity: only the
/// hex-encoded HolyC symbol after it is.
pub fn call_key(name: &str) -> Option<&str> {
    let rest = name
        .strip_prefix("__icall_")
        .or_else(|| name.strip_prefix("__ishort_"))?;
    let (_site_serial, key) = rest.split_once('_')?;
    if key.is_empty() {
        None
    } else {
        Some(key)
    }
}

/// Recover the stable symbol key from a direct call's CLIF name.
fn callee_key(name: &ExternalName) -> Option<&str> {
    let ExternalName::TestCase(t) = name else {
        return None;
    };
    call_key(core::str::from_utf8(t.raw()).ok()?)
}

/// Decode a hex-encoded stable key back into the raw CP437 symbol as a C
/// string.  This is what lets a call site copied out of an inlined body be
/// resolved in the *caller's* finalize pass: the name itself carries the
/// symbol, so neither a raw code address nor a CCodeMisc from the callee's
/// compile has to survive the copy.
pub fn decode_sym_cstr(key: &str) -> Option<CString> {
    let bytes = key.as_bytes();
    if bytes.len() % 2 != 0 {
        return None;
    }
    let mut out = Vec::with_capacity(bytes.len() / 2);
    for pair in bytes.as_chunks::<2>().0 {
        let hi = char::from(pair[0]).to_digit(16)?;
        let lo = char::from(pair[1]).to_digit(16)?;
        out.push((hi * 16 + lo) as u8);
    }
    CString::new(out).ok()
}

/// Human-readable form of a stable key for `AIWN_INLINE_DBG` (raw CP437 bytes
/// are not necessarily UTF-8; non-printables are shown as '.').
fn display_key(key: &str) -> String {
    let bytes = key.as_bytes();
    let mut out = String::with_capacity(bytes.len() / 2);
    for pair in bytes.as_chunks::<2>().0 {
        let hi = char::from(pair[0]).to_digit(16).unwrap_or(0);
        let lo = char::from(pair[1]).to_digit(16).unwrap_or(0);
        let b = (hi * 16 + lo) as u8;
        out.push(if (0x20..0x7f).contains(&b) {
            b as char
        } else {
            '.'
        });
    }
    out
}

#[derive(Default)]
pub struct InlineStats {
    registered: Cell<usize>,
    ambiguous: Cell<usize>,
    marked: Cell<usize>,
    inlined: Cell<usize>,
    rejected: Cell<usize>,
    indirect: Cell<usize>,
    // Non-leaf candidates / inlines, i.e. bodies that themselves contain
    // direct calls.  The first six slots are the historical CL_InlineStats
    // layout; these two are appended for AIWN_INLINE_DBG only.
    nonleaf_registered: Cell<usize>,
    nonleaf_inlined: Cell<usize>,
}

impl InlineStats {
    pub fn snapshot(&self) -> [i64; 8] {
        [
            self.registered.get() as i64,
            self.ambiguous.get() as i64,
            self.marked.get() as i64,
            self.inlined.get() as i64,
            self.rejected.get() as i64,
            self.indirect.get() as i64,
            self.nonleaf_registered.get() as i64,
            self.nonleaf_inlined.get() as i64,
        ]
    }
}

struct Candidate {
    body: Rc<Function>,
    /// Stable name keys of this body's own direct calls, for the MIR-style
    /// self/caller recursion check.
    calls: Vec<String>,
    ambiguous: bool,
}

#[derive(Default)]
struct Registry {
    candidates: HashMap<(String, bool), Candidate>,
    stats: InlineStats,
}

thread_local! {
    // One registry per compiling thread, like MIR's per-MIR_context tables.
    // Each task has its own compiler and code heap; no cross-thread bodies
    // are ever reused.
    static REGISTRY: RefCell<Registry> = RefCell::new(Registry::default());
}

/// Opposites of MIR's site-keyed / custom instructions.  These carry data
/// owned by one compilation (raw bytes, blob tokens, pinned-GPR state, AOT
/// short-ref sites) and cannot be duplicated into another function.
fn has_site_payload(op: Opcode) -> bool {
    matches!(
        op,
        Opcode::AsmBytes
            | Opcode::GetPinnedReg
            | Opcode::SetPinnedReg
            | Opcode::GetPinnedRegN
            | Opcode::SetPinnedRegN
            | Opcode::SymbolValue
            | Opcode::DynamicStackAddr
            // AIWN: plain `call` is allowed in a candidate now.  Cranelift
            // copies the callee's `ExternalName::TestCase` verbatim, and our
            // name embeds the stable HolyC symbol (`__icall_<seq>_<hex>` /
            // `__ishort_<seq>_<hex>`), so the caller can re-resolve it during
            // its own finalize_relocs pass (lib.rs) without any state owned by
            // the callee's compile.  The other call variants cannot be
            // reconstructed from a stable name: they are indirect, tail, or
            // exception-carrying calls and are still site-owned.
            | Opcode::CallIndirect
            | Opcode::ReturnCall
            | Opcode::ReturnCallIndirect
            | Opcode::TryCall
            | Opcode::TryCallIndirect
    )
}

fn eligible(body: &Function, is_vargs: bool) -> bool {
    let sig = &body.signature;
    // AIWN: the ABI publishes F64 results in both RAX (the I64 result) and
    // XMM0 (the F64 result), and passes F64 parameters in XMM registers.  Both
    // are ordinary typed signature entries, so the inliner can safely splice
    // such bodies as long as the call-site signature matches exactly (checked
    // in visit_call).  Variadic bodies still carry an implicit AL/AH override
    // and must not be inlined.
    if is_vargs
        || sig.returns.is_empty()
        || sig.returns.len() > 2
        || sig.returns[0].value_type != types::I64
        || sig
            .returns
            .iter()
            .skip(1)
            .any(|p| p.value_type != types::F64)
    {
        return false;
    }
    if sig
        .params
        .iter()
        .any(|p| p.value_type != types::I64 && p.value_type != types::F64)
    {
        return false;
    }
    let n = body.dfg.num_insts();
    if n == 0 || n > MAX_CALLEE_INSNS {
        return false;
    }
    // The backend's single frame slot is HolyC's top alloca.  Extra slots
    // (argument arrays, pin shadows) are non-top allocas in MIR terms.
    if body.sized_stack_slots.len() > 1 || !body.dynamic_stack_slots.is_empty() {
        return false;
    }
    body_insts(body).all(|i| {
        let inst = &body.dfg.insts[i];
        if has_site_payload(inst.opcode()) {
            return false;
        }
        // A nested call must be reconstructible from its CLIF name alone.
        // Anonymous address-keyed calls (`__call_<addr>_<n>`,
        // `__shortcall_<n>`) are deliberately rejected: neither resolves
        // without the callee's per-compile relocation tables.
        if inst.opcode() == Opcode::Call {
            let InstructionData::Call { func_ref, .. } = inst else {
                return false;
            };
            let Some(key) = callee_key(&body.dfg.ext_funcs[*func_ref].name) else {
                return false;
            };
            return decode_sym_cstr(key).is_some();
        }
        true
    })
}

/// All instructions in layout order (the DFG's Insts map has no public
/// iterator in this Cranelift version).
fn body_insts(body: &Function) -> impl Iterator<Item = Inst> + '_ {
    body.layout
        .blocks()
        .flat_map(|b| body.layout.block_insts(b))
}

/// Register a freshly compiled, already-inlined body under its stable symbol
/// name.  A recompile of the same name/signature replaces the old body (the
/// newest definition wins); an incompatible duplicate is marked ambiguous and
/// thereafter never inlined, exactly like MIR's ambiguous-name tombstone.
pub fn register_candidate(key: String, aot: bool, body: &Function, is_vargs: bool) {
    if key.is_empty() {
        return;
    }
    REGISTRY.with(|cell| {
        let mut reg = cell.borrow_mut();
        let entry = (key.clone(), aot);
        if let Some(old) = reg.candidates.get_mut(&entry)
            && (old.ambiguous || old.body.signature != body.signature)
        {
            old.ambiguous = true;
            reg.stats.ambiguous.set(reg.stats.ambiguous.get() + 1);
            if inline_debug() {
                eprintln!("[AIWN-INLINE] ambiguous candidate {key} aot={}", aot as i32);
            }
            return;
        }
        if !eligible(body, is_vargs) {
            reg.stats.rejected.set(reg.stats.rejected.get() + 1);
            return;
        }
        // Source locations belong to the callee's own compile; an inlined
        // copy must not add foreign line entries to the caller's DBG.Z span.
        // Only eligible bodies (at most 50 instructions) are cloned.
        let mut body = body.clone();
        let insts: Vec<Inst> = body_insts(&body).collect();
        for &inst in &insts {
            body.srclocs[inst] = Default::default();
        }
        let calls: Vec<String> = insts
            .iter()
            .filter_map(|&inst| match &body.dfg.insts[inst] {
                InstructionData::Call { func_ref, .. } => {
                    callee_key(&body.dfg.ext_funcs[*func_ref].name).map(str::to_owned)
                }
                _ => None,
            })
            .collect();
        let was_known = reg.candidates.contains_key(&entry);
        if !was_known && !calls.is_empty() {
            reg.stats
                .nonleaf_registered
                .set(reg.stats.nonleaf_registered.get() + 1);
            if inline_debug() {
                let targets = calls
                    .iter()
                    .map(|c| display_key(c))
                    .collect::<Vec<_>>()
                    .join(",");
                eprintln!(
                    "[AIWN-INLINE] registered non-leaf {}({}) aot={} calls={} n={}",
                    display_key(&key),
                    key,
                    aot as i32,
                    targets,
                    calls.len()
                );
            }
        }
        reg.candidates.insert(
            entry,
            Candidate {
                body: Rc::new(body),
                calls,
                ambiguous: false,
            },
        );
        if was_known {
            return;
        }
        reg.stats.registered.set(reg.stats.registered.get() + 1);
        if inline_debug() {
            eprintln!("[AIWN-INLINE] registered {key} aot={}", aot as i32);
        }
    });
}

/// The `Inline` hook handed to `Context::inline()`.
pub struct AiwnInliner<'a> {
    reg: &'a Registry,
    aot: bool,
    caller: String,
    original_insns: usize,
    current: Option<Rc<Function>>,
}

impl<'a> AiwnInliner<'a> {
    fn new(reg: &'a Registry, aot: bool, caller: String, original_insns: usize) -> Self {
        Self {
            reg,
            aot,
            caller,
            original_insns,
            current: None,
        }
    }
}

impl Inline for AiwnInliner<'_> {
    fn inline(
        &mut self,
        caller: &Function,
        _inst: Inst,
        _opcode: Opcode,
        callee: FuncRef,
        _args: &[Value],
    ) -> InlineCommand<'_> {
        let Some(key) = callee_key(&caller.dfg.ext_funcs[callee].name) else {
            // A C import / helper / asm blob: no stable HolyC body exists, so
            // it must remain a call.  Cranelift's inliner never visits
            // call_indirect at all (inline.rs:do_inlining matches only
            // InstructionData::Call), which is where those thunks live.
            self.reg
                .stats
                .indirect
                .set(self.reg.stats.indirect.get() + 1);
            return InlineCommand::KeepCall;
        };
        let Some(cand) = self.reg.candidates.get(&(key.to_owned(), self.aot)) else {
            return InlineCommand::KeepCall;
        };
        if cand.ambiguous {
            return InlineCommand::KeepCall;
        }
        // The callee CLIF signature must match the call-site signature
        // exactly; the inliner library relies on that invariant.
        let site_sig = &caller.dfg.signatures[caller.dfg.ext_funcs[callee].signature];
        if &cand.body.signature != site_sig {
            self.reg
                .stats
                .rejected
                .set(self.reg.stats.rejected.get() + 1);
            return InlineCommand::KeepCall;
        }
        // Direct recursion, immediate mutual recursion, and growth bounds.
        if key == self.caller || cand.calls.iter().any(|c| c == &self.caller || c == key) {
            self.reg
                .stats
                .rejected
                .set(self.reg.stats.rejected.get() + 1);
            return InlineCommand::KeepCall;
        }
        let before = caller.dfg.num_insts();
        let after = before.saturating_add(cand.body.dfg.num_insts());
        let grown_past_pct =
            after > self.original_insns * MAX_FUNC_GROWTH_PCT / 100 && after > MAX_CALLER_INSNS;
        if after > MAX_CALLER_INSNS || grown_past_pct {
            self.reg
                .stats
                .rejected
                .set(self.reg.stats.rejected.get() + 1);
            return InlineCommand::KeepCall;
        }
        self.reg.stats.marked.set(self.reg.stats.marked.get() + 1);
        self.reg.stats.inlined.set(self.reg.stats.inlined.get() + 1);
        if !cand.calls.is_empty() {
            self.reg
                .stats
                .nonleaf_inlined
                .set(self.reg.stats.nonleaf_inlined.get() + 1);
        }
        if inline_debug() {
            eprintln!(
                "[AIWN-INLINE] {} <- {}({}){} (name) caller_insns={} callee_insns={}{}",
                self.caller,
                display_key(key),
                key,
                if self.aot { "[aot]" } else { "" },
                before,
                cand.body.dfg.num_insts(),
                if cand.calls.is_empty() {
                    String::new()
                } else {
                    format!(
                        " nested={} [{}]",
                        cand.calls.len(),
                        cand.calls
                            .iter()
                            .map(|c| display_key(c))
                            .collect::<Vec<_>>()
                            .join(",")
                    )
                }
            );
        }
        self.current = Some(cand.body.clone());
        InlineCommand::Inline {
            callee: Cow::Borrowed(&**self.current.as_ref().unwrap()),
            // Do not recursively inline the callee's own calls: the recursion
            // and growth budgets below are computed for this one body, and a
            // nested call must survive verbatim so its stable-name relocation
            // can be resolved in this caller's finalize pass.  A candidate's
            // nested calls were already considered for inlining when that
            // candidate itself was compiled (register_candidate runs after
            // its inlining pass).
            visit_callee: false,
        }
    }
}

/// Run Cranelift's inliner on the current (finalized) CLIF body.
pub fn run(ctx: &mut cranelift_codegen::Context, aot: bool, caller: String) -> Result<(), String> {
    let original_insns = ctx.func.dfg.num_insts();
    let result = REGISTRY.with(|cell| {
        let reg = cell.borrow();
        let inliner = AiwnInliner::new(&reg, aot, caller, original_insns);
        ctx.inline(inliner)
    });
    result.map(|_| ()).map_err(|e| format!("AIWN inline: {e}"))
}

pub fn report_stats() {
    if !inline_debug() {
        return;
    }
    REGISTRY.with(|cell| {
        let s = cell.borrow().stats.snapshot();
        eprintln!(
            "[AIWN-INLINE] cumulative registered={} ambiguous={} marked={} inlined={} rejected={} indirect={} nonleaf_registered={} nonleaf_inlined={}",
            s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7]
        );
    });
}

/// Stats query for HolyC harnesses: registered, ambiguous, marked, inlined,
/// rejected, indirect-calls-left-alone, non-leaf candidates, non-leaf inlines.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn CL_InlineStats(out: *mut i64) {
    if out.is_null() {
        return;
    }
    REGISTRY.with(|cell| {
        let s = cell.borrow().stats.snapshot();
        unsafe {
            for (i, &v) in s.iter().enumerate() {
                *out.add(i) = v;
            }
        }
    });
}

#[cfg(test)]
mod tests {
    use super::{
        CL_InlineStats, call_key, decode_sym_cstr, display_key, encode_sym, register_candidate,
        run,
    };
    use cranelift_codegen::Context;
    use cranelift_codegen::ir::{
        AbiParam, ExtFuncData, ExternalName, Function, InstBuilder, Signature, UserExternalName,
        UserFuncName, types,
    };
    use cranelift_codegen::isa::CallConv;
    use cranelift_codegen::settings::{self, Configurable};
    use cranelift_frontend::{FunctionBuilder, FunctionBuilderContext};

    fn make_isa() -> std::sync::Arc<dyn cranelift_codegen::isa::TargetIsa> {
        let mut fb = settings::builder();
        fb.set("opt_level", "none").unwrap();
        cranelift_codegen::isa::lookup_by_name("x86_64")
            .unwrap()
            .finish(settings::Flags::new(fb))
            .unwrap()
    }

    fn build_add_one(name: &str) -> Function {
        let isa = make_isa();
        let mut sig = Signature::new(CallConv::SystemV);
        sig.params.push(AbiParam::new(types::I64));
        sig.returns.push(AbiParam::new(types::I64));
        let mut f = Function::with_name_signature(UserFuncName::testcase(name), sig);
        let mut fbctx = FunctionBuilderContext::new();
        let mut b = FunctionBuilder::new(&mut f, &mut fbctx);
        let blk = b.create_block();
        b.append_block_params_for_function_params(blk);
        b.switch_to_block(blk);
        b.seal_block(blk);
        let x = b.block_params(blk)[0];
        let r = b.ins().iadd_imm_s(x, 1);
        b.ins().return_(&[r]);
        b.finalize(isa.frontend_config());
        f
    }

    #[test]
    fn sym_hex_roundtrip_and_invalid_inputs() {
        let raw = b"GrPlot3_\xE3\xE8\xE9";
        let key = encode_sym(raw);
        let decoded = decode_sym_cstr(&key).expect("valid hex key");
        assert_eq!(decoded.as_bytes(), raw);
        assert_eq!(display_key(&key), "GrPlot3_...");

        // Reject odd length, non-hex, and embedded NUL.
        assert!(decode_sym_cstr("abc").is_none());
        assert!(decode_sym_cstr("zz").is_none());
        assert!(decode_sym_cstr("410042").is_none());
        assert_eq!(decode_sym_cstr("").unwrap().as_bytes(), b"");
    }

    #[test]
    fn call_key_extraction() {
        assert_eq!(call_key("__icall_0_666f6f"), Some("666f6f"));
        assert_eq!(call_key("__ishort_42_626172"), Some("626172"));
        assert_eq!(call_key("__icall_7_"), None);
        assert_eq!(call_key("__shortcall_0"), None);
        assert_eq!(call_key("plain_fn"), None);
    }

    #[test]
    fn inline_stats_ffi_null_and_valid() {
        unsafe {
            CL_InlineStats(std::ptr::null_mut());
            let mut stats = [-1i64; 8];
            CL_InlineStats(stats.as_mut_ptr());
            assert!(stats.iter().all(|&v| v >= 0));
        }
    }

    #[test]
    fn inline_register_inline_nonleaf_vargs_and_ambiguous() {
        let isa = make_isa();
        let leaf_key = encode_sym(b"test_leaf_inc");
        let leaf = build_add_one("test_leaf_inc");

        // Empty key and vargs are ignored/rejected cleanly.
        register_candidate(String::new(), false, &leaf, false);
        register_candidate(encode_sym(b"test_vargs_fn"), false, &leaf, true);

        // Register leaf candidate.
        register_candidate(leaf_key.clone(), false, &leaf, false);

        // Build a non-leaf caller that calls `test_leaf_inc` via `__icall_0_<key>`.
        let mut sig = Signature::new(CallConv::SystemV);
        sig.params.push(AbiParam::new(types::I64));
        sig.returns.push(AbiParam::new(types::I64));
        let mut caller = Function::with_name_signature(UserFuncName::testcase("test_caller"), sig.clone());
        let mut fbctx = FunctionBuilderContext::new();
        {
            let mut b = FunctionBuilder::new(&mut caller, &mut fbctx);
            let blk = b.create_block();
            b.append_block_params_for_function_params(blk);
            b.switch_to_block(blk);
            b.seal_block(blk);
            let x = b.block_params(blk)[0];
            let sig_ref = b.import_signature(sig.clone());
            let call_name = format!("__icall_0_{leaf_key}");
            let fref = b.func.import_function(ExtFuncData {
                name: ExternalName::testcase(call_name.as_bytes()),
                signature: sig_ref,
                colocated: false,
                patchable: false,
            });
            let inst = b.ins().call(fref, &[x]);
            let res = b.inst_results(inst)[0];
            b.ins().return_(&[res]);
            b.finalize(isa.frontend_config());
        }

        // Register as non-leaf before inlining to exercise non-leaf registration path.
        let nonleaf_key = encode_sym(b"test_nonleaf_wrap");
        register_candidate(nonleaf_key.clone(), false, &caller, false);

        // Run inliner on caller: should inline `test_leaf_inc`.
        let mut ctx = Context::for_function(caller);
        run(&mut ctx, false, "test_caller".into()).expect("inlining succeeds");
        let mut stats = [0i64; 8];
        unsafe { CL_InlineStats(stats.as_mut_ptr()) };
        assert!(stats[0] >= 2); // registered
        assert!(stats[3] >= 1); // inlined

        // Registering a different signature under the same key marks it ambiguous.
        let mut sig2 = Signature::new(CallConv::SystemV);
        sig2.returns.push(AbiParam::new(types::I64));
        let mut bad = Function::with_name_signature(UserFuncName::testcase("test_leaf_inc"), sig2);
        {
            let mut b = FunctionBuilder::new(&mut bad, &mut fbctx);
            let blk = b.create_block();
            b.switch_to_block(blk);
            b.seal_block(blk);
            let z = b.ins().iconst(types::I64, 0);
            b.ins().return_(&[z]);
            b.finalize(isa.frontend_config());
        }
        register_candidate(leaf_key, false, &bad, false);
        let _unused = UserExternalName::new(0, 0);
    }
}
