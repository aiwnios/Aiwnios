//! AIWN: target-architecture constants for the Cranelift backend.
//!
//! This is the Rust mirror of c/aiwn_arch.h.  It is selected by `#[cfg]` on the
//! *backend's* compilation target, never by a runtime branch.  AArch64-linux
//! uses AAPCS64 (x0-x7 integer, v0-v7 FP/HFA, x8 indirect-result address,
//! 16-byte SP alignment) with x28 reserved for the HolyC __fsgs[2] TLS pair;
//! Darwin's x18 platform register is never touched by Aiwnios.

use cranelift_codegen::isa::CallConv;

#[cfg(target_arch = "aarch64")]
pub(crate) const MAX_FP_REG_ARGS: usize = 8;
#[cfg(target_arch = "x86_64")]
pub(crate) const MAX_FP_REG_ARGS: usize = if cfg!(windows) { 4 } else { 8 };

#[cfg(target_arch = "aarch64")]
pub(crate) const TLS_REG: u8 = 28;
#[cfg(target_arch = "x86_64")]
pub(crate) const TLS_REG: u8 = 15;

/// Cranelift's single pinned register on AArch64 is x21 (see
/// vendor/cranelift-codegen/src/isa/aarch64/inst/regs.rs:17).  Indexed reg vars
/// are lowered through the fork's `get_pinned_reg_n`/`set_pinned_reg_n`.
#[cfg(target_arch = "aarch64")]
pub(crate) const PINNED_GPR: u8 = 21;
#[cfg(target_arch = "x86_64")]
pub(crate) const PINNED_GPR: u8 = 15;

#[cfg(target_arch = "aarch64")]
pub fn check_target_abi(cc: CallConv) {
    // Cranelift maps AAPCS64 (Linux) to CallConv::SystemV; AppleAarch64 is the
    // Darwin variant and is not a target of this port.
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

/// HolyC `reg Rn` is encoded as -2000-n (legacy R15: -1001).  On AArch64 x28
/// is the TLS pointer and x29/x30/sp are the frame/link/stack registers, so
/// none of them can be a register variable.
pub fn regvar_reg(id: i64) -> Option<u8> {
    const REGVAR_BASE: i64 = -2000;
    if id < REGVAR_BASE {
        let n = REGVAR_BASE - id;
        if n >= 0 && n <= 30 {
            let n = n as u8;
            // x9 is the internal scratch used by the aarch64 Fs/Gs lowering;
            // x28 is TLS and x29/x30/sp are frame/link/stack.
            if cfg!(target_arch = "aarch64") && (n == TLS_REG || n == 9 || n >= 29) {
                return None;
            }
            return Some(n);
        }
    }
    if id == -1001 {
        return Some(PINNED_GPR);
    }
    None
}
