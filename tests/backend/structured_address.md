# Structured address experiment

Set `AIWN_CIR_STRUCT_ADDR=1` with thin CIR. Both HolyC compilers annotate the
existing stride multiply and member offset add. The annotations neither create
a new CIR layout nor assert alignment, bounds, alias freedom or non-trapping
memory. Keeping the original graph preserves side effects and promotions.
The AIR and Cranelift adapters recognize literal address operands. The x64 AIR
selector optionally combines a full-width single-use index/add and constant
member displacement into a scalar SIB address. Other AIR targets can ignore
the displacement hint. Cranelift uses its normal instruction selector.

Run `check_structured_address.py BINARY --backend air` (or `cranelift`) to
check stage-0, a new bootstrap, self-hosted JIT and a separately compiled and
loaded AOT module in both modes. Cases include a negative signed index, an
out-of-range value narrowed to U8, a once-evaluated side effect, aliasing
stores and a non-power-of-two stride.

For an isolated runtime comparison, pin
`bench_structured_address.py BINARY BOOT_DIR --backend air --pairs 9` to an
idle core. The image is fixed, both modes keep typed locals enabled, each
timing excludes compilation/startup, and every invocation checks the sum.
On one x64 Linux host (8,388,608 field reads per sample, nine alternating
pairs), AIR took **7.954 to 7.160 ms**, median paired difference **−9.89%**
(9/9 faster). Cranelift took **5.550 to 5.479 ms**, **−1.09%** (5/9), not a
clear difference. The native AIR signed getter shrank from 48 to 36 bytes:
`shl; mov; add; movsxd [base+4]` became `movsxd [base+index*8+4]`.
Cranelift emitted this indexed addressing mode before and after (49 bytes).
These are focused measurements, not whole-program results.
