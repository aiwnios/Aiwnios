//! AIWN: target-architecture constants for the Cranelift backend.
//!
//! This is the Rust mirror of c/aiwn_arch.h.  It is selected by `#[cfg]` on the
//! backend's compilation target, never by a runtime branch.  AArch64-linux uses
//! AAPCS64 and riscv64-linux uses the RISC-V SysV psABI (a0-a7 integer,
//! fa0-fa7 FP, a0/a1 and fa0/fa1 results, 16-byte stack alignment).

use cranelift_codegen::isa::CallConv;

#[cfg(any(target_arch = "aarch64", target_arch = "riscv64"))]
pub(crate) const MAX_FP_REG_ARGS: usize = 8;
#[cfg(target_arch = "x86_64")]
pub(crate) const MAX_FP_REG_ARGS: usize = if cfg!(windows) { 4 } else { 8 };
#[cfg(target_family = "wasm")]
pub(crate) const MAX_FP_REG_ARGS: usize = 0;

#[cfg(target_arch = "aarch64")]
pub(crate) const TLS_REG: u8 = 28;
#[cfg(target_arch = "riscv64")]
pub(crate) const TLS_REG: u8 = 4; // tp: native __thread pointer
#[cfg(target_arch = "x86_64")]
pub(crate) const TLS_REG: u8 = 15;
#[cfg(target_family = "wasm")]
pub(crate) const TLS_REG: u8 = 0;

/// Scratch GPR written by the raw Fs/Gs load before it becomes an SSA value.
#[cfg(target_arch = "aarch64")]
pub(crate) const TLS_SCRATCH_REG: u8 = 9;
#[cfg(target_arch = "riscv64")]
pub(crate) const TLS_SCRATCH_REG: u8 = 29;
#[cfg(target_arch = "x86_64")]
pub(crate) const TLS_SCRATCH_REG: u8 = 15;
#[cfg(target_family = "wasm")]
pub(crate) const TLS_SCRATCH_REG: u8 = 0;

/// The legacy single pinned register.  Indexed reg vars use the same lowering.
#[cfg(target_arch = "aarch64")]
pub(crate) const PINNED_GPR: u8 = 21;
#[cfg(target_arch = "riscv64")]
pub(crate) const PINNED_GPR: u8 = 21;
#[cfg(target_arch = "x86_64")]
pub(crate) const PINNED_GPR: u8 = 15;
#[cfg(target_family = "wasm")]
pub(crate) const PINNED_GPR: u8 = 0;

#[cfg(any(target_arch = "aarch64", target_arch = "riscv64"))]
pub fn check_target_abi(cc: CallConv) {
    // Cranelift maps both Linux psABIs to CallConv::SystemV.
    assert_eq!(cc, CallConv::SystemV);
}

#[cfg(target_arch = "x86_64")]
pub fn check_target_abi(cc: CallConv) {
    if cfg!(windows) {
        assert_eq!(cc, CallConv::WindowsFastcall);
    } else {
        assert_eq!(cc, CallConv::SystemV);
    }
}

#[cfg(target_family = "wasm")]
pub fn check_target_abi(_cc: CallConv) {}

/// HolyC `reg Rn` is encoded as -2000-n (legacy R15: -1001).  Reserved target
/// registers are rejected here as well as in c/aiwn_arch.h.
pub fn regvar_reg(id: i64) -> Option<u8> {
    const REGVAR_BASE: i64 = -2000;
    if id < REGVAR_BASE {
        let n = REGVAR_BASE - id;
        if n >= 0 && n <= 30 {
            let n = n as u8;
            if cfg!(target_arch = "aarch64") && (n == TLS_REG || n == 9 || n >= 29) {
                return None;
            }
            if cfg!(target_arch = "riscv64")
                && (n > 27 || n == 0 || n == 2 || n == 3 || n == 4 || n == 8)
            {
                return None;
            }
            return Some(n);
        }
    }
    if id == -1001 && !cfg!(target_arch = "riscv64") {
        return Some(PINNED_GPR);
    }
    None
}
