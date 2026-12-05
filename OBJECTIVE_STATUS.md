# Active objective status (2026-11-30)

Sequential dependency: item 2 starts only after item 1 is green. Items 3–5 run
in isolated worktrees in parallel and are integrated only after verification.

## 1. Full riscv64 port (MIR + Cranelift) — IN PROGRESS
- MIR: isolated `/tmp/opencode/riscvport` at `1d8385f`. Cross two bootstraps
  green (`Errs:0 Warns:1708`), cross `tests/run.sh` `pass=30 fail=1` (known
  `t02_f64` backchain), native gates green. Four of six riscv64 checks pass;
  `check_aot_riscv64.sh` and `check_asm_riscv64.sh` still fail in the AOT
  `Cmp()`/`Load()` path. Same agent is finishing those.
- Cranelift: explicitly queued until MIR is green. Must add a riscv64
  `emit_bitstring` path with the stock `asm/miscRISCV.s` word-aligned
  semantics, the RISC-V SysV call convention, and re-enable Cranelift in
  riscv64 build scripts. (Cranelift rejection applies ONLY to OpenBSD/NetBSD
  amd64.)
- Relevant tests: `tests/check_{cc,config,regvar,varargs,aot,asm}_riscv64.sh`
  must all pass under qemu-riscv64.

## 2. Performance audit + backend compartmentalization — QUEUED (depends on 1)
- Use `perf` and other profilers (install with `pacman` if needed).
- Focus on compiler performance/codegen for aarch64 and riscv64.
- Refactor architectural paths in both backends into clean switchable
  modules/macros, replacing scattered `#if`/`getenv` calls.
- No dangling instrumentation or uncached `getenv` calls may remain.

## 3. WASM-only viability — IN PROGRESS (isolated `/tmp/opencode/wasm-study`)
Study stock WASM support plus the three Wingolog/wasm-jit resources; assess a
non-bytecode WASM-only approach, with browser testing under Xvfb :99 only.

## 4. HolyC const folder → C `OptPassConstFold` — IN PROGRESS
(isolated `/tmp/opencode/constfold-study`). Prototype, measure, revert on
regression.

## 5. tinkwanios HolyC backport — IN PROGRESS
(isolated `/tmp/opencode/tinkwan-backport`). Assess demos/games and unknown bug
fixes; backport only justified changes with tests.

### WASM note

The WASM study agent must also read `/home/user/devel/stock-aiwnios/README.MD`
WASM build section (`-DUSE_BYTECODE=on`, `wasmStage`, emscripten flow). The
user strongly suggests a non-bytecode WASM-only approach is highly likely
possible. After the study, implementation will be done by a FRESH agent
following the study's plan, not by the study agent.
