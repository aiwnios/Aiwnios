//! AIWN: target-architecture constants for the Cranelift backend.
//!
//! This is the Rust mirror of c/aiwn_arch.h.  It is selected by `#[cfg]` on the
//! backend's compilation target, never by a runtime branch.  AArch64-linux uses
//! AAPCS64 and riscv64-linux uses the RISC-V SysV psABI (a0-a7 integer,
//! fa0-fa7 FP, a0/a1 and fa0/fa1 results, 16-byte stack alignment).

use cranelift_codegen::isa::CallConv;
use cranelift_codegen::settings::{self, Configurable};

/// Minimal `return 0;` machine-code stub for the `IC_NOP` fast path.
#[cfg(target_arch = "aarch64")]
pub(crate) const NOP_STUB_BYTES: &[u8] = &[0x00, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6];
#[cfg(target_arch = "riscv64")]
pub(crate) const NOP_STUB_BYTES: &[u8] = &[0x13, 0x05, 0x00, 0x00, 0x67, 0x80, 0x00, 0x00];
#[cfg(target_arch = "x86_64")]
pub(crate) const NOP_STUB_BYTES: &[u8] = &[0x31, 0xc0, 0xc3];
#[cfg(target_family = "wasm")]
pub(crate) const NOP_STUB_BYTES: &[u8] = &[];

/// AOT/relocated inline-asm wrapper prologue (preserves frame pointer chain).
#[cfg(target_arch = "aarch64")]
pub(crate) const ASM_WRAPPER_PROLOGUE: &[u8] = &[0xfd, 0x7b, 0xbf, 0xa9]; // stp x29,x30,[sp,#-16]!
#[cfg(target_arch = "riscv64")]
pub(crate) const ASM_WRAPPER_PROLOGUE: &[u8] = &[
    0x13, 0x01, 0x01, 0xff, // addi sp,sp,-16
    0x23, 0x30, 0x81, 0x00, // sd s0,0(sp)
    0x23, 0x34, 0x11, 0x00, // sd ra,8(sp)
    0x13, 0x04, 0x05, 0x00, // mv s0,a0 (HolyC frame base)
];
#[cfg(target_arch = "x86_64")]
pub(crate) const ASM_WRAPPER_PROLOGUE: &[u8] = &[0x55, 0x66, 0x48, 0x0f, 0x7e, 0xc5];
#[cfg(target_family = "wasm")]
pub(crate) const ASM_WRAPPER_PROLOGUE: &[u8] = &[];

/// AOT/relocated inline-asm wrapper epilogue.
#[cfg(target_arch = "aarch64")]
pub(crate) const ASM_WRAPPER_EPILOGUE: &[u8] = &[0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 0x03, 0x5f, 0xd6];
#[cfg(target_arch = "riscv64")]
pub(crate) const ASM_WRAPPER_EPILOGUE: &[u8] = &[
    0x03, 0x34, 0x01, 0x00, // ld s0,0(sp)
    0x83, 0x30, 0x81, 0x00, // ld ra,8(sp)
    0x13, 0x01, 0x01, 0x01, // addi sp,sp,16
    0x67, 0x80, 0x00, 0x00, // ret
];
#[cfg(target_arch = "x86_64")]
pub(crate) const ASM_WRAPPER_EPILOGUE: &[u8] = &[0x5d, 0xc3]; // pop rbp; ret
#[cfg(target_family = "wasm")]
pub(crate) const ASM_WRAPPER_EPILOGUE: &[u8] = &[];

/// Length of an inline-asm body after stripping a trailing `ret` where needed.
pub(crate) fn asm_body_len_without_ret(body: &[u8]) -> usize {
    #[cfg(target_arch = "riscv64")]
    if body.len() >= 4 && body[body.len() - 4..] == [0x67, 0x80, 0x00, 0x00] {
        return body.len() - 4;
    }
    #[cfg(target_arch = "x86_64")]
    if body.last() == Some(&0xc3) {
        return body.len() - 1;
    }
    body.len()
}

/// Configure Cranelift's target-specific `pinned_gpr_*` settings for `pin_mask`.
pub(crate) fn configure_pinned_gprs(fb: &mut settings::Builder, pin_mask: u32) -> Result<(), String> {
    if cfg!(target_arch = "x86_64") {
        fb.set("pinned_gpr_lo", &((pin_mask & 0xff) as u8).to_string())
            .map_err(|e| e.to_string())?;
        fb.set("pinned_gpr_hi", &(((pin_mask >> 8) & 0xff) as u8).to_string())
            .map_err(|e| e.to_string())?;
    } else if cfg!(any(target_arch = "riscv64", target_arch = "aarch64")) {
        fb.set("pinned_gpr_lo", &((pin_mask & 0xff) as u8).to_string())
            .map_err(|e| e.to_string())?;
        fb.set("pinned_gpr_hi", &(((pin_mask >> 8) & 0xff) as u8).to_string())
            .map_err(|e| e.to_string())?;
        fb.set("pinned_gpr_16_23", &(((pin_mask >> 16) & 0xff) as u8).to_string())
            .map_err(|e| e.to_string())?;
        fb.set("pinned_gpr_24_31", &(((pin_mask >> 24) & 0xff) as u8).to_string())
            .map_err(|e| e.to_string())?;
    }
    Ok(())
}

/// Whether GPR `idx` in `pin_mask` should be saved/restored around a function.
pub(crate) fn is_saveable_pin_reg(idx: u8) -> bool {
    if cfg!(target_arch = "riscv64") {
        idx != 2 && idx != 3 && idx != 4 && idx != 8 && idx != 30 && idx != 31
    } else if cfg!(target_arch = "aarch64") {
        idx < 28 && !(cfg!(target_os = "macos") && idx == 18)
    } else {
        idx < 16 && idx != 4 && idx != 5
    }
}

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

#[cfg(target_arch = "aarch64")]
pub fn check_target_abi(cc: CallConv) {
    if cfg!(target_os = "macos") {
        assert_eq!(cc, CallConv::AppleAarch64);
    } else {
        assert_eq!(cc, CallConv::SystemV);
    }
}

#[cfg(target_arch = "riscv64")]
pub fn check_target_abi(cc: CallConv) {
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
        if (0..=30).contains(&n) {
            let n = n as u8;
            if cfg!(target_arch = "x86_64") && n > 15 {
                return None;
            }
            if cfg!(target_arch = "aarch64")
                && (n == TLS_REG || n == 9 || n >= 29 || (cfg!(target_os = "macos") && n == 18))
            {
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

#[cfg(test)]
mod tests {
    use super::{PINNED_GPR, check_target_abi, regvar_reg};
    use cranelift_codegen::isa::CallConv;

    #[test]
    fn regvar_reg_bounds_and_legacy_pin() {
        assert_eq!(regvar_reg(0), None);
        assert_eq!(regvar_reg(-1999), None);
        assert_eq!(regvar_reg(-2000), None);
        assert_eq!(regvar_reg(-2031), None);
        assert_eq!(regvar_reg(-2001), Some(1));
        if cfg!(target_arch = "x86_64") {
            assert_eq!(regvar_reg(-2015), Some(15));
            assert_eq!(regvar_reg(-2016), None);
            assert_eq!(regvar_reg(-1001), Some(PINNED_GPR));
            let expected = if cfg!(windows) {
                CallConv::WindowsFastcall
            } else {
                CallConv::SystemV
            };
            check_target_abi(expected);
        }
    }
}
