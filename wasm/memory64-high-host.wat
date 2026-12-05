;; 65537 * 64 KiB = 4 GiB + 64 KiB.  The generated MIR module accesses
;; 0x1_0000_0010, proving that addresses are not truncated to wasm32.
(module (memory (export "memory") i64 65537))
