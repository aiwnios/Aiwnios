//! Cranelift compilation context and main entry point.
//!
//! When compiling many small functions, it is important to avoid repeatedly allocating and
//! deallocating the data structures needed for compilation. The `Context` struct is used to hold
//! on to memory allocations between function compilations.
//!
//! The context does not hold a `TargetIsa` instance which has to be provided as an argument
//! instead. This is because an ISA instance is immutable and can be used by multiple compilation
//! contexts concurrently. Typically, you would have one context per compilation thread and only a
//! single ISA instance.

use crate::alias_analysis::AliasAnalysis;
use crate::dominator_tree::DominatorTree;
use crate::egraph::EgraphPass;
use crate::flowgraph::ControlFlowGraph;
use crate::inline::{Inline, do_inlining};
use crate::ir::Function;
use crate::isa::TargetIsa;
use crate::loop_analysis::LoopAnalysis;
use crate::ir::ExternalName;
use crate::machinst::{CompiledCode, CompiledCodeStencil, ResolvedReloc};
use alloc::string::String;
use crate::nan_canonicalization::do_nan_canonicalization;
use crate::remove_constant_phis::do_remove_constant_phis;
use crate::result::{CodegenResult, CompileResult};
use crate::settings::{FlagsOrIsa, OptLevel};
use crate::trace;
use crate::unreachable_code::eliminate_unreachable_code;
use crate::verifier::{VerifierErrors, VerifierResult, verify_context};
use crate::{CompileError, timing};
use alloc::vec::Vec;
use cranelift_control::ControlPlane;
use target_lexicon::Architecture;

#[cfg(feature = "souper-harvest")]
use crate::souper_harvest::do_souper_harvest;

/// Persistent data structures and compilation pipeline.
pub struct Context {
    /// The function we're compiling.
    pub func: Function,

    /// The control flow graph of `func`.
    pub cfg: ControlFlowGraph,

    /// Dominator tree for `func`.
    pub domtree: DominatorTree,

    /// Loop analysis of `func`.
    pub loop_analysis: LoopAnalysis,

    /// Result of MachBackend compilation, if computed.
    pub(crate) compiled_code: Option<CompiledCode>,

    /// Flag: do we want a disassembly with the CompiledCode?
    pub want_disasm: bool,

    /// Reused register allocator context.
    pub(crate) regalloc_ctx: regalloc2::Ctx,
}

impl Context {
    /// Allocate a new compilation context.
    ///
    /// The returned instance should be reused for compiling multiple functions in order to avoid
    /// needless allocator thrashing.
    pub fn new() -> Self {
        Self::for_function(Function::new())
    }

    /// Allocate a new compilation context with an existing Function.
    ///
    /// The returned instance should be reused for compiling multiple functions in order to avoid
    /// needless allocator thrashing.
    pub fn for_function(func: Function) -> Self {
        Self {
            func,
            cfg: ControlFlowGraph::new(),
            domtree: DominatorTree::new(),
            loop_analysis: LoopAnalysis::new(),
            compiled_code: None,
            want_disasm: false,
            regalloc_ctx: regalloc2::Ctx::default(),
        }
    }

    /// Clear all data structures in this context.
    pub fn clear(&mut self) {
        self.func.clear();
        self.cfg.clear();
        self.domtree.clear();
        self.loop_analysis.clear();
        self.compiled_code = None;
        self.want_disasm = false;
    }

    /// Returns the compilation result for this function, available after any `compile` function
    /// has been called.
    pub fn compiled_code(&self) -> Option<&CompiledCode> {
        self.compiled_code.as_ref()
    }

    /// Returns the compilation result for this function, available after any `compile` function
    /// has been called.
    pub fn take_compiled_code(&mut self) -> Option<CompiledCode> {
        self.compiled_code.take()
    }

    /// Set the flag to request a disassembly when compiling with a
    /// `MachBackend` backend.
    pub fn set_disasm(&mut self, val: bool) {
        self.want_disasm = val;
    }

    /// Compile the function, and emit machine code into a `Vec<u8>`.
    #[deprecated = "use Context::compile"]
    pub fn compile_and_emit(
        &mut self,
        isa: &dyn TargetIsa,
        mem: &mut Vec<u8>,
        ctrl_plane: &mut ControlPlane,
    ) -> CompileResult<'_, &CompiledCode> {
        let compiled_code = self.compile(isa, ctrl_plane)?;
        mem.extend_from_slice(compiled_code.code_buffer());
        Ok(compiled_code)
    }

    /// Internally compiles the function into a stencil.
    ///
    /// Public only for testing and fuzzing purposes.
    pub fn compile_stencil(
        &mut self,
        isa: &dyn TargetIsa,
        ctrl_plane: &mut ControlPlane,
    ) -> CodegenResult<CompiledCodeStencil> {
        let result;
        trace!("****** START compiling {}", self.func.display_spec());
        {
            let _tt = timing::compile();

            self.verify_if(isa)?;
            self.optimize(isa, ctrl_plane)?;
            result = isa.compile_function(
                &self.func,
                &self.domtree,
                &mut self.regalloc_ctx,
                self.want_disasm,
                ctrl_plane,
            );
        }
        trace!("****** DONE compiling {}\n", self.func.display_spec());
        result
    }

    /// Optimize the function, performing all compilation steps up to
    /// but not including machine-code lowering and register
    /// allocation.
    ///
    /// Public only for testing purposes.
    pub fn optimize(
        &mut self,
        isa: &dyn TargetIsa,
        ctrl_plane: &mut ControlPlane,
    ) -> CodegenResult<()> {
        log::debug!(
            "Number of CLIF instructions to optimize: {}",
            self.func.dfg.num_insts()
        );
        log::debug!(
            "Number of CLIF blocks to optimize: {}",
            self.func.dfg.num_blocks()
        );

        let opt_level = isa.flags().opt_level();
        crate::trace!(
            "Optimizing (opt level {:?}):\n{}",
            opt_level,
            self.func.display()
        );

        if isa.flags().enable_nan_canonicalization() {
            self.canonicalize_nans(isa)?;
        }

        self.verify_if(isa)?;

        self.compute_cfg();
        self.compute_domtree();
        self.eliminate_unreachable_code(isa)?;
        self.remove_constant_phis(isa)?;

        self.func.dfg.resolve_all_aliases();

        if opt_level != OptLevel::None {
            self.egraph_pass(isa, ctrl_plane)?;
        }

        Ok(())
    }

    /// Perform function call inlining.
    ///
    /// Returns `true` if any function call was inlined, `false` otherwise.
    pub fn inline(&mut self, inliner: impl Inline) -> CodegenResult<bool> {
        do_inlining(&mut self.func, inliner)
    }

    /// Compile the function,
    ///
    /// Run the function through all the passes necessary to generate
    /// code for the target ISA represented by `isa`. The generated
    /// machine code is not relocated. Instead, any relocations can be
    /// obtained from `compiled_code.buffer.relocs()`.
    ///
    /// Performs any optimizations that are enabled, unless
    /// `optimize()` was already invoked.
    ///
    /// Returns the generated machine code as well as information about
    /// the function's code and read-only data.
    pub fn compile(
        &mut self,
        isa: &dyn TargetIsa,
        ctrl_plane: &mut ControlPlane,
    ) -> CompileResult<'_, &CompiledCode> {
        let stencil = self
            .compile_stencil(isa, ctrl_plane)
            .map_err(|error| CompileError {
                inner: error,
                func: &self.func,
            })?;
        Ok(self
            .compiled_code
            .insert(stencil.apply_params(&self.func.params)))
    }

    /// Aiwnios fork: apply all external relocations of the most recently
    /// compiled function into its emitted machine code.  `base` is the final
    /// runtime address at which the code will be placed; `resolve` maps each
    /// relocation's `ExternalName` to its `ResolvedReloc`.  Relocations marked
    /// `Delegate` are skipped so the embedder can register them with its
    /// loader.  All byte writes happen inside Cranelift via
    /// `MachBufferFinalized::data_mut()`, so embedders never patch code bytes.
    pub fn finalize_relocs(
        &mut self,
        base: u64,
        mut resolve: impl FnMut(&ExternalName) -> Option<ResolvedReloc>,
    ) -> Result<(), String> {
        use crate::binemit::Reloc;
        use crate::machinst::RelocTarget;

        let code = self
            .compiled_code
            .as_mut()
            .ok_or_else(|| String::from("finalize_relocs: no compiled code"))?;
        // Clone the relocation records so we can mutably borrow the code buffer.
        let relocs = code.buffer.relocs().to_vec();
        let data = code.buffer.data_mut();
        for rel in &relocs {
            let name = match &rel.target {
                RelocTarget::ExternalName(n) => n,
                // RISC-V PCREL_LO12 records name the AUIPC label.  The paired
                // external HI20/CALL relocation below patches both words.
                _ => continue,
            };
            let target = match resolve(name) {
                Some(ResolvedReloc::Absolute(a)) => a as i64,
                Some(ResolvedReloc::Delegate) => continue,
                None => {
                    return Err(alloc::format!("finalize_relocs: unresolved {:?}", name));
                }
            };
            let s = target;
            let a = rel.addend;
            let p = base as i64 + rel.offset as i64;
            let at = rel.offset as usize;
            match rel.kind {
                Reloc::Abs8 => {
                    if at + 8 > data.len() {
                        return Err(String::from("finalize_relocs: Abs8 out of bounds"));
                    }
                    data[at..at + 8].copy_from_slice(&(s + a).to_le_bytes());
                }
                Reloc::X86PCRel4 => {
                    if at + 4 > data.len() {
                        return Err(String::from("finalize_relocs: X86PCRel4 out of bounds"));
                    }
                    data[at..at + 4].copy_from_slice(&((s + a - p) as i32).to_le_bytes());
                }
                Reloc::X86CallPCRel4 => {
                    if at < 1 || at + 4 > data.len() || data[at - 1] != 0xe8 {
                        return Err(String::from("finalize_relocs: bad X86CallPCRel4 site"));
                    }
                    data[at..at + 4].copy_from_slice(&((s + a - p) as i32).to_le_bytes());
                }
                Reloc::RiscvCallPlt | Reloc::RiscvPCRelHi20 | Reloc::RiscvGotHi20 => {
                    if at + 8 > data.len() {
                        return Err(String::from("finalize_relocs: RISC-V pair out of bounds"));
                    }
                    let delta = s + a - p;
                    let hi = (delta + 0x800) >> 12;
                    let lo = delta - (hi << 12);
                    let hi_word = u32::from_le_bytes(data[at..at + 4].try_into().unwrap());
                    let lo_word = u32::from_le_bytes(data[at + 4..at + 8].try_into().unwrap());
                    let hi_word = (hi_word & 0xfff) | ((hi as u32) << 12);
                    let lo_word = (lo_word & 0x000f_ffff) | (((lo as u32) & 0xfff) << 20);
                    data[at..at + 4].copy_from_slice(&hi_word.to_le_bytes());
                    data[at + 4..at + 8].copy_from_slice(&lo_word.to_le_bytes());
                }
                Reloc::Arm64Call => {
                    if at + 4 > data.len() {
                        return Err(String::from("finalize_relocs: Arm64Call out of bounds"));
                    }
                    let delta = s + a - p;
                    let word = u32::from_le_bytes(data[at..at + 4].try_into().unwrap());
                    let patched = (word & 0xfc00_0000) | (((delta >> 2) as u32) & 0x03ff_ffff);
                    data[at..at + 4].copy_from_slice(&patched.to_le_bytes());
                }
                Reloc::Aarch64AdrPrelPgHi21 => {
                    if at + 4 > data.len() {
                        return Err(String::from("finalize_relocs: Aarch64AdrPrelPgHi21 out of bounds"));
                    }
                    let delta = s + a - p;
                    let word = u32::from_le_bytes(data[at..at + 4].try_into().unwrap());
                    let patched = if (-0x10_0000..0x10_0000).contains(&delta) {
                        // Rewrite ADRP to purely PC-relative ADR so AOT code blobs
                        // remain position-independent at any 4-byte alignment
                        // (HCRT2.BIN copies blobs to arbitrary non-page-aligned offsets).
                        let immlo = (delta as u32) & 0x3;
                        let immhi = ((delta as u32) >> 2) & 0x7_ffff;
                        0x1000_0000 | (immlo << 29) | (immhi << 5) | (word & 0x1f)
                    } else {
                        let page_s = ((s + a) as u64) & !0xfff;
                        let page_p = (p as u64) & !0xfff;
                        let delta_pages = (page_s.wrapping_sub(page_p) as i64) >> 12;
                        let immlo = (delta_pages as u32) & 0x3;
                        let immhi = ((delta_pages as u32) >> 2) & 0x7_ffff;
                        (word & 0x9f00_001f) | (immlo << 29) | (immhi << 5)
                    };
                    data[at..at + 4].copy_from_slice(&patched.to_le_bytes());
                }
                Reloc::Aarch64AddAbsLo12Nc => {
                    if at + 4 > data.len() {
                        return Err(String::from("finalize_relocs: Aarch64AddAbsLo12Nc out of bounds"));
                    }
                    let prev_is_adr = at >= 4
                        && (u32::from_le_bytes(data[at - 4..at].try_into().unwrap()) & 0x9f00_0000)
                            == 0x1000_0000;
                    let patched = if prev_is_adr {
                        0xd503_201f // nop (ADR already materialized the exact PC-relative address)
                    } else {
                        let lo12 = ((s + a) as u32) & 0xfff;
                        let word = u32::from_le_bytes(data[at..at + 4].try_into().unwrap());
                        (word & 0xffc0_03ff) | (lo12 << 10)
                    };
                    data[at..at + 4].copy_from_slice(&patched.to_le_bytes());
                }
                other => return Err(alloc::format!("finalize_relocs: unsupported kind {:?}", other)),
            }
        }
        Ok(())
    }

    /// Aiwnios fork: recycle the machine-code buffer of the last compilation
    /// back into the per-thread pool.  Call this once the embedder has copied
    /// the emitted bytes into its own code heap; the next `compile()` will
    /// reuse the same `Box<MachBufferInner>` instead of allocating a new one.
    #[cfg(feature = "std")]
    pub fn recycle_code_buffer(&mut self) {
        if let Some(code) = self.compiled_code.take() {
            crate::machinst::buffer::recycle_mach_buffer_inner(code.buffer.into_inner());
        }
    }

    /// If available, return information about the code layout in the
    /// final machine code: the offsets (in bytes) of each basic-block
    /// start, and all basic-block edges.
    #[deprecated = "use CompiledCode::get_code_bb_layout"]
    pub fn get_code_bb_layout(&self) -> Option<(Vec<usize>, Vec<(usize, usize)>)> {
        self.compiled_code().map(CompiledCode::get_code_bb_layout)
    }

    /// Creates unwind information for the function.
    ///
    /// Returns `None` if the function has no unwind information.
    #[cfg(feature = "unwind")]
    #[deprecated = "use CompiledCode::create_unwind_info"]
    pub fn create_unwind_info(
        &self,
        isa: &dyn TargetIsa,
    ) -> CodegenResult<Option<crate::isa::unwind::UnwindInfo>> {
        self.compiled_code().unwrap().create_unwind_info(isa)
    }

    /// Run the verifier on the function.
    ///
    /// Also check that the dominator tree and control flow graph are consistent with the function.
    ///
    /// TODO: rename to "CLIF validate" or similar.
    pub fn verify<'a, FOI: Into<FlagsOrIsa<'a>>>(&self, fisa: FOI) -> VerifierResult<()> {
        let mut errors = VerifierErrors::default();
        let _ = verify_context(&self.func, &self.cfg, &self.domtree, fisa, &mut errors);

        if errors.is_empty() {
            Ok(())
        } else {
            Err(errors)
        }
    }

    /// Run the verifier only if the `enable_verifier` setting is true.
    pub fn verify_if<'a, FOI: Into<FlagsOrIsa<'a>>>(&self, fisa: FOI) -> CodegenResult<()> {
        let fisa = fisa.into();
        if fisa.flags.enable_verifier() {
            self.verify(fisa)?;
        }
        Ok(())
    }

    /// Perform constant-phi removal on the function.
    pub fn remove_constant_phis<'a, FOI: Into<FlagsOrIsa<'a>>>(
        &mut self,
        fisa: FOI,
    ) -> CodegenResult<()> {
        do_remove_constant_phis(&mut self.func, &mut self.domtree);
        self.verify_if(fisa)?;
        Ok(())
    }

    /// Perform NaN canonicalizing rewrites on the function.
    pub fn canonicalize_nans(&mut self, isa: &dyn TargetIsa) -> CodegenResult<()> {
        // Currently only RiscV64 is the only arch that may not have vector support.
        let has_vector_support = match isa.triple().architecture {
            Architecture::Riscv64(_) => match isa.isa_flags().iter().find(|f| f.name == "has_v") {
                Some(value) => value.as_bool().unwrap_or(false),
                None => false,
            },
            _ => true,
        };
        do_nan_canonicalization(&mut self.func, has_vector_support);
        self.verify_if(isa)
    }

    /// Compute the control flow graph.
    pub fn compute_cfg(&mut self) {
        self.cfg.compute(&self.func)
    }

    /// Compute dominator tree.
    pub fn compute_domtree(&mut self) {
        self.domtree.compute(&self.func, &self.cfg);
    }

    /// Compute the loop analysis.
    pub fn compute_loop_analysis(&mut self) {
        self.loop_analysis
            .compute(&self.func, &self.cfg, &self.domtree)
    }

    /// Compute the control flow graph and dominator tree.
    pub fn flowgraph(&mut self) {
        self.compute_cfg();
        self.compute_domtree()
    }

    /// Perform unreachable code elimination.
    pub fn eliminate_unreachable_code<'a, FOI>(&mut self, fisa: FOI) -> CodegenResult<()>
    where
        FOI: Into<FlagsOrIsa<'a>>,
    {
        let domtree = &self.domtree;
        eliminate_unreachable_code(&mut self.func, &mut self.cfg, |block| {
            domtree.is_reachable(block)
        });
        self.verify_if(fisa)
    }

    /// Replace all redundant loads with the known values in
    /// memory. These are loads whose values were already loaded by
    /// other loads earlier, as well as loads whose values were stored
    /// by a store instruction to the same instruction (so-called
    /// "store-to-load forwarding").
    pub fn replace_redundant_loads(&mut self) -> CodegenResult<()> {
        let mut analysis = AliasAnalysis::new(&self.func, &self.domtree);
        analysis.compute_and_update_aliases(&mut self.func, &self.cfg);
        Ok(())
    }

    /// Harvest candidate left-hand sides for superoptimization with Souper.
    #[cfg(feature = "souper-harvest")]
    pub fn souper_harvest(
        &mut self,
        out: &mut std::sync::mpsc::Sender<String>,
    ) -> CodegenResult<()> {
        do_souper_harvest(&self.func, out);
        Ok(())
    }

    /// Run optimizations via the egraph infrastructure.
    pub fn egraph_pass<'a, FOI>(
        &mut self,
        fisa: FOI,
        ctrl_plane: &mut ControlPlane,
    ) -> CodegenResult<()>
    where
        FOI: Into<FlagsOrIsa<'a>>,
    {
        let _tt = timing::egraph();

        trace!(
            "About to optimize with egraph phase:\n{}",
            self.func.display()
        );
        let fisa = fisa.into();
        self.compute_loop_analysis();
        let mut alias_analysis = AliasAnalysis::new(&self.func, &self.domtree);
        let mut pass = EgraphPass::new(
            &mut self.func,
            &self.domtree,
            &self.loop_analysis,
            &mut alias_analysis,
            ctrl_plane,
            &mut self.cfg,
        );
        pass.run();
        log::debug!("egraph stats: {:?}", pass.stats);
        trace!("After egraph optimization:\n{}", self.func.display());

        // Branch optimizations can invalidate these; recompute them.
        self.compute_cfg();
        self.compute_domtree();

        self.verify_if(fisa)?;

        Ok(())
    }
}
