#!/usr/bin/env bash
set -euo pipefail

MODE="${1:?usage: bazel_native_test.sh <smoke|mp_threads|math_f64|dbg_info|tco|call_args|cmp_load|qsort|cpu_affinity|bounds_check|shared_optimizer|air_ssa|air_aot_inline|air_licm|air_bootstrap|air_matrix|type_storage_matrix|sf_arg_warn|tinkwanios|tinkwanios_gui|talons_dummy|gui_game_xvfb> <aiwnios> <HCRT2.BIN> <HCRT2.DBG.Z> [extra]}"
BIN="$PWD/${2:?missing aiwnios binary}"
HCRT_BIN="$PWD/${3:?missing HCRT2.BIN}"
HCRT_DBG="$PWD/${4:?missing HCRT2.DBG.Z}"
EXTRA="${5:-}"

STAGE="${TEST_TMPDIR:-$(mktemp -d)}/run_${MODE}"
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp "$HCRT_BIN" "$STAGE/HCRT2.BIN"
cp "$HCRT_DBG" "$STAGE/HCRT2.DBG.Z"
ln -s "$PWD/Src" "$STAGE/Src"
ln -s "$PWD/God" "$STAGE/God"
ln -s "$PWD/Doc" "$STAGE/Doc"
if [[ -d "$PWD/Demo" ]]; then ln -s "$PWD/Demo" "$STAGE/Demo"; fi
if [[ -d "$PWD/DolNet" ]]; then ln -s "$PWD/DolNet" "$STAGE/DolNet"; fi
if [[ -d "$PWD/Community" ]]; then ln -s "$PWD/Community" "$STAGE/Community"; fi

case "$MODE" in
  smoke)
    cat > "$STAGE/smoke.HC" <<'EOF'
I64 Add(I64 a, I64 b) { return a + b; }
"SMOKE_OK:%d\n", Add(20, 22);
ExitAiwnios;
EOF
    out=$("$BIN" -c -t "$STAGE" smoke.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^SMOKE_OK:42[[:space:]]*$' <<< "$out"
    ;;
  mp_threads)
    cp "$PWD/$EXTRA" "$STAGE/t_mp_threads.HC"
    cat > "$STAGE/run_mp.HC" <<'EOF'
#include "t_mp_threads.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -c -t "$STAGE" run_mp.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^MP_THREADS_PASS([[:space:]]|$)' <<< "$out"
    ;;
  math_f64)
    cp "$PWD/$EXTRA" "$STAGE/t_math_f64.HC"
    cat > "$STAGE/run_math_f64.HC" <<'EOF'
#include "t_math_f64.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -dc -t "$STAGE" run_math_f64.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^MATH_F64_PASS([[:space:]]|$)' <<< "$out"
    ;;
  tier_sched)
    cp "$PWD/$EXTRA" "$STAGE/t_tier_sched.HC"
    cat > "$STAGE/run_ts.HC" <<'EOF'
#include "t_tier_sched.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -c -t "$STAGE" run_ts.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^TIER_SCHED_PASS([[:space:]]|$)' <<< "$out"
    ;;
  abi_regva)
    python3 -B "$PWD/${EXTRA:?missing test_abi_and_regva.py}" "$BIN" "$STAGE"
    ;;
  dbg_info)
    python3 -B "$PWD/${EXTRA:?missing check_dbg_info.py}" \
      --dbg "$HCRT_DBG" --bin "$HCRT_BIN" --exe "$BIN" --root "$PWD"
    ;;
  tco)
    cp "$PWD/$EXTRA" "$STAGE/t_tco.HC"
    cat > "$STAGE/run_tco.HC" <<'EOF'
#include "t_tco.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -c -t "$STAGE" run_tco.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^TCO_PASS([[:space:]]|$)' <<< "$out"
    ;;
  call_args)
    cp "$PWD/$EXTRA" "$STAGE/t_call_args.HC"
    cat > "$STAGE/run_call_args.HC" <<'EOF'
#include "t_call_args.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -dc -t "$STAGE" run_call_args.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^CALL_ARGS_PASS([[:space:]]|$)' <<< "$out"
    ;;
  cmp_load)
    cp "$PWD/$EXTRA" "$STAGE/t_cmp_load.HC"
    cat > "$STAGE/run_cmp_load.HC" <<'EOF'
#include "t_cmp_load.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -dc -t "$STAGE" run_cmp_load.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^CMP_LOAD_PASS([[:space:]]|$)' <<< "$out"
    ;;
  qsort)
    cp "$PWD/$EXTRA" "$STAGE/t_qsort.HC"
    cat > "$STAGE/run_qsort.HC" <<'EOF'
#include "t_qsort.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -dc -t "$STAGE" run_qsort.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^QSORT_PASS([[:space:]]|$)' <<< "$out"
    ;;
  ternary_stmtexpr)
    cp "$PWD/$EXTRA" "$STAGE/t_ternary_stmtexpr.HC"
    printf '#include "t_ternary_stmtexpr.HC";\nExitAiwnios;\n' > "$STAGE/run_ternary.HC"
    out=$("$BIN" -a -dc -t "$STAGE" run_ternary.HC 2>&1)
    printf '%s\n' "$out"
    ! grep -q 'AIWN BOUNDS' <<< "$out"
    grep -Eq '^TERNARY_STMTEXPR_ALL_PASS([[:space:]]|$)' <<< "$out"
    ;;
  fat32_write)
    cp "$PWD/$EXTRA" "$STAGE/t_fat32_write.HC"
    printf '#include "t_fat32_write.HC";\nExitAiwnios;\n' > "$STAGE/run_fat32.HC"
    out=$("$BIN" -a -dc -t "$STAGE" run_fat32.HC 2>&1)
    printf '%s\n' "$out"
    ! grep -q 'AIWN BOUNDS' <<< "$out"
    grep -Eq '^FAT32_WRITE_ALL_PASS([[:space:]]|$)' <<< "$out"
    ;;
  host_drives)
    UDIR="$STAGE/_mount_u"
    MDIR="$STAGE/_mount_m"
    mkdir -p "$UDIR" "$MDIR"
    printf 'from_u_host' > "$UDIR/hello_u.txt"
    printf 'from_m_host' > "$MDIR/hello_m.txt"
    cp "$PWD/$EXTRA" "$STAGE/t_host_drives.HC"
    printf '#include "t_host_drives.HC";\nExitAiwnios;\n' > "$STAGE/run_host_drives.HC"
    out=$("$BIN" -a -dc -t "$STAGE" -U "$UDIR" -m "M=$MDIR" run_host_drives.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^HOST_DRIVES_ALL_PASS([[:space:]]|$)' <<< "$out"
    grep -qx 'written_u' "$UDIR/out_u.txt"
    grep -qx 'written_m' "$MDIR/out_m.txt"
    ;;
  sockets_v2)
    cp "$PWD/$EXTRA" "$STAGE/t_sockets_v2.HC"
    cat > "$STAGE/run_sockets_v2.HC" <<'EOF'
#include "t_sockets_v2.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -dc -t "$STAGE" run_sockets_v2.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^SOCKETS_V2_ALL_PASS([[:space:]]|$)' <<< "$out"
    ;;
  dolnet_crypto)
    cp "$PWD/$EXTRA" "$STAGE/t_dolnet_crypto.HC"
    cat > "$STAGE/run_dolnet_crypto.HC" <<'EOF'
#include "t_dolnet_crypto.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -dc -t "$STAGE" run_dolnet_crypto.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^DOLNET_CRYPTO_ALL_PASS([[:space:]]|$)' <<< "$out"
    ;;
  dolnet_e2e)
    python3 -B "$PWD/${EXTRA:?missing test_dolnet_e2e.py}" "$BIN" "$STAGE"
    ;;
  dolnet_fuzz_parsers)
    cp "$PWD/$EXTRA" "$STAGE/fuzz_dolnet_parsers.HC"
    cat > "$STAGE/run_fuzz_parsers.HC" <<'EOF'
#include "fuzz_dolnet_parsers.HC";
ExitAiwnios;
EOF
    out=$("$BIN" -a -dc -t "$STAGE" run_fuzz_parsers.HC 2>&1)
    printf '%s\n' "$out"
    ! grep -q 'AIWN BOUNDS' <<< "$out"
    grep -Eq '^FUZZ_DOLNET_PARSERS_PASS([[:space:]]|$)' <<< "$out"
    ;;
  dolnet_fuzz_net)
    python3 -B "$PWD/${EXTRA:?missing fuzz_dolnet_net.py}" "$BIN" "$STAGE" --iters 120
    ;;
  vfs_model)
    cp "$PWD/$EXTRA" "$STAGE/model.HC"
    printf '#include "model.HC";\nExitAiwnios;\n' > "$STAGE/run_model.HC"
    out=$("$BIN" -dc -t "$STAGE" run_model.HC 2>&1) || {
      printf '%s\n' "$out"
      exit 1
    }
    printf '%s\n' "$out"
    grep -Eq '^VFS_MODEL_PASS traces=216 transitions=648 file_checks=1296[[:space:]]*$' <<< "$out"
    grep -Eq '^VFS_NAMESPACE_PASS traces=60 transitions=240[[:space:]]*$' <<< "$out"
    ;;
  tinkwanios)
    exec bash tests/compat/run-tinkwanios.sh "$BIN" "$STAGE" "${EXTRA:?missing fixture}"
    ;;
  tinkwanios_gui)
    out_dir="${TEST_TMPDIR:-$(mktemp -d)}/tinkwanios_gui_${EXTRA:-ci}"
    rm -rf "$out_dir"
    exec env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
      python3 -B "$PWD/tests/gui/test_tinkwanios_suite.py" \
      --assets "$PWD" --boot "$STAGE" --suite "${EXTRA:-ci}" \
      --out "$out_dir" -- "$BIN"
    ;;
  talons_dummy)
    out_dir="${TEST_TMPDIR:-$(mktemp -d)}/talons_dummy"
    rm -rf "$out_dir"
    exec env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
      SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
      python3 -B "$PWD/tests/gui/talons_headless.py" \
      --video dummy --assets "$PWD" --boot "$STAGE" \
      --out "$out_dir" -- "$BIN"
    ;;
  gui_game_xvfb)
    talons_out="${TEST_TMPDIR:-$(mktemp -d)}/gui_talons_xvfb"
    wl_out="${TEST_TMPDIR:-$(mktemp -d)}/gui_workloads_xvfb"
    rm -rf "$talons_out" "$wl_out"
    env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
      python3 -B "$PWD/tests/gui/talons_headless.py" \
      --video x11 --case roll --assets "$PWD" --boot "$STAGE" \
      --out "$talons_out" -- "$BIN"
    exec env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
      python3 -B "$PWD/tests/workload/run.py" \
      --assets "$PWD" --boot "$STAGE" --out "$wl_out" \
      --case varoom --case raster --case editor --case utilities -- "$BIN"
    ;;
  cpu_affinity)
    cat > "$STAGE/cpu_affinity.HC" <<'EOF'
I64 n = mp_cnt;
if (n < 1 || n > 64 || cpu_structs[n-1].num != n-1)
  ExitAiwnios(1);
"CPU_AFFINITY_OK:%d\n", n;
ExitAiwnios(0);
EOF
    allowed=$(awk '/^Cpus_allowed_list:/ {print $2}' /proc/self/status)
    first=${allowed%%[,-]*}
    last=${allowed##*[,-]}
    check_affinity() {
      local cpus=$1 expected=$2 out
      out=$(taskset -c "$cpus" "$BIN" -dc -t "$STAGE" cpu_affinity.HC 2>&1) ||
        { printf '%s\n' "$out"; return 1; }
      printf '%s\n' "$out"
      grep -Fxq "CPU_AFFINITY_OK:$expected" <<< "$out"
    }
    check_affinity "$first" 1
    if [[ "$first" != "$last" ]]; then
      check_affinity "$first,$last" 2
    fi
    ;;
  bounds_check)
    cp "$PWD/$EXTRA" "$STAGE/t_bounds_check.HC"
    out=$("$BIN" -a -c -t "$STAGE" t_bounds_check.HC 2>&1)
    printf '%s\n' "$out"
    grep -Eq '^CLEAN_OK:5,12345678[[:space:]]*$' <<< "$out"
    grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=1.*shadow=0x05' <<< "$out"
    grep -Eq 'AIWN BOUNDS: heap-buffer-overflow.*width=4, bad_off=\+2' <<< "$out"
    grep -Eq 'AIWN BOUNDS: heap-use-after-free.*shadow=0xfd' <<< "$out"
    grep -Eq '^BOUNDS_TEST_DONE[[:space:]]*$' <<< "$out"
    ;;
  shared_optimizer)
    cp "$PWD/$EXTRA" "$STAGE/test_shared_optimizer.HC"
    out=$("$BIN" -dc -t "$STAGE" test_shared_optimizer.HC 2>&1)
    printf '%s\n' "$out"
    grep -qx '^SHARED_OPT failures=0$' <<< "$out"
    ;;
  air_ssa)
    cp "$PWD/$EXTRA" "$STAGE/test_air_ssa.HC"
    out=$(AIWN_BLOCK_STRICT=1 AIWN_BLOCK_SSA=1 AIWN_BLOCK_TRACE=1 \
      "$BIN" -dc -t "$STAGE" test_air_ssa.HC 2>&1)
    printf '%s\n' "$out"
    grep -qx '^SSA failures=0$' <<< "$out"
    grep -q '^block-ssa ' <<< "$out"
    # Scoped mem2reg starts at Tier 1, not Tier 0. AIWN_TIERED_JIT=0 bypasses
    # the tier engine so --jit-opt-level pins the direct-lowering tier exactly:
    # none = T0 (eff_opt 0), speed = T1 (eff_opt 1), speed_and_size = T2.
    # AIWN_TIERED_JIT=0 alone is not Tier 0: the JIT still runs at its opt
    # level, which defaults to speed (T1). Inline asm and reg/noreg variables
    # keep their slots at every tier (asm can name frame slots, pins own fixed
    # physical registers). Count the trace lines per isolated program so each
    # policy case is unambiguous.
    cat > "$STAGE/ssa_control.HC" <<'EOF'
U64 SsaControl(U64 x) { U64 y; if(x) y=37; else y=37; return y+5; }
"SsaControl:%d\n", SsaControl(1);
ExitAiwnios;
EOF
    ssa_run() { # <opt-level> <ssa-flag> <file>
      AIWN_TIERED_JIT=0 AIWN_BLOCK_STRICT=1 AIWN_BLOCK_SSA="$2" \
        AIWN_BLOCK_TRACE=1 "$BIN" --jit-opt-level="$1" -dc -t "$STAGE" "$3" 2>&1
    }
    ssa_count() { grep -c '^block-ssa ' <<< "$1" || true; }
    # T0 keeps frame slots; T1 and T2 promote them when the pass is enabled.
    for ssa_lvl in none speed speed_and_size; do
      out=$(ssa_run "$ssa_lvl" 1 ssa_control.HC)
      printf '%s\n' "$out"
      grep -Eq '^SsaControl:42[[:space:]]*$' <<< "$out"
      want=1
      if [[ "$ssa_lvl" == none ]]; then want=0; fi
      test "$(ssa_count "$out")" -eq "$want"
    done
    # AIWN_BLOCK_SSA=0 stays the debug kill switch below Tier 2 ...
    out=$(ssa_run speed 0 ssa_control.HC)
    printf '%s\n' "$out"
    grep -Eq '^SsaControl:42[[:space:]]*$' <<< "$out"
    test "$(ssa_count "$out")" -eq 0
    # ... while Tier 2 keeps its unconditional behavior.
    out=$(ssa_run speed_and_size 0 ssa_control.HC)
    printf '%s\n' "$out"
    grep -Eq '^SsaControl:42[[:space:]]*$' <<< "$out"
    test "$(ssa_count "$out")" -eq 1
    if [[ "$(uname -m)" == "x86_64" || "$(uname -m)" == "amd64" ]]; then
      cat > "$STAGE/ssa_reg.HC" <<'EOF'
U64 SsaWithReg(U64 x) { I64 reg R12 p=x; U64 y; if(x) y=37; else y=37; return y+5+(U64)(p-x); }
"SsaWithReg:%d\n", SsaWithReg(1);
ExitAiwnios;
EOF
      cat > "$STAGE/ssa_asm.HC" <<'EOF'
U64 SsaWithAsm(U64 x) { U64 y; if(x) y=37; else y=37; asm { MOV RAX,RAX }; return y+5; }
"SsaWithAsm:%d\n", SsaWithAsm(1);
ExitAiwnios;
EOF
      for ssa_case in reg asm; do
        for ssa_lvl in none speed speed_and_size; do
          out=$(ssa_run "$ssa_lvl" 1 "ssa_$ssa_case.HC")
          printf '%s\n' "$out"
          grep -Eq '^Ssa(WithReg|WithAsm):42[[:space:]]*$' <<< "$out"
          test "$(ssa_count "$out")" -eq 0
        done
      done
    fi
    ;;
  air_aot_inline)
    cp "$PWD/$EXTRA" "$STAGE/AotModule.HC"
    cat > "$STAGE/AotBuild.HC" <<'EOF'
Cmp("AotModule.HC",NULL,NULL);
ExitAiwnios(0);
EOF
    cat > "$STAGE/AotRun.HC" <<'EOF'
U0 InlineTestLoad() {
  I64 n;
  U8 *buf=FileRead("AotModule.BIN.Z",&n);
  if(!buf || n<8) ExitAiwnios(5);
  if(buf[4]=='X' && buf[5]=='8' && buf[6]=='6') {
    buf[4]='T'; buf[5]='O'; buf[6]='S'; buf[7]='B';
    FileWrite("AotModule.BIN.Z",buf,n);
  }
  Free(buf);
  if(!Load("AotModule.BIN.Z")) ExitAiwnios(6);
}
InlineTestLoad;
ExitAiwnios(0);
EOF
    build_aot() {
      AIWN_BLOCK_STRICT=1 AIWN_BLOCK_TRACE=1 AIWN_BLOCK_AOT_INLINE="$1" \
        "$BIN" -dc -t "$STAGE" AotBuild.HC 2>&1
    }
    out=$(build_aot 1)
    printf '%s\n' "$out"
    if grep -q '^block-inline ' <<< "$out"; then exit 1; fi
    out=$(AIWN_BLOCK_STRICT=1 "$BIN" -dc -t "$STAGE" AotRun.HC 2>&1)
    printf '%s\n' "$out"
    grep -qx '^INLINE_AOT failures=0$' <<< "$out"
    ;;
  air_licm)
    cp "$PWD/$EXTRA" "$STAGE/test_air_licm.HC"
    out=$(AIWN_BLOCK_STRICT=1 AIWN_BLOCK_LICM="${AIWN_BLOCK_LICM:-1}" AIWN_BLOCK_TRACE=1 \
      "$BIN" -c -t "$STAGE" test_air_licm.HC 2>&1)
    printf '%s\n' "$out"
    grep -qx '^LICM failures=0$' <<< "$out"
    if grep -q '^block-licm ' <<< "$out"; then exit 1; fi
    ;;
  air_bootstrap)
    # Inject into a scratch copy of the real -b startup. Exercise both the
    # C compiler's first pass and the self-hosted compiler's AOT pass.
    rm "$STAGE/Src" "$STAGE/HCRT2.BIN" "$STAGE/HCRT2.DBG.Z"
    cp -RL "$PWD/Src" "$STAGE/Src"
    sed '/^ExitAiwnios;$/d' "$PWD/tests/backend/test_air_ssa.HC" > "$STAGE/Src/BootSsa.HC"
    sed '/^ExitAiwnios;$/d' "$PWD/tests/backend/test_air_licm.HC" > "$STAGE/Src/BootLicm.HC"
    cp "$PWD/tests/backend/test_air_aot_inline.HC" "$STAGE/AotModule.HC"
    sed -i '/^Cd("Src");$/i #include "BootSsa.HC"\n#include "BootLicm.HC"' "$STAGE/Src/FULL_PACKAGE.HC"
    sed -i '/FileWrite("STAGE1.HC",body,StrLen(body));/a \	Cd(".."); Cmp("AotModule.HC",NULL,NULL); Cd("Src");' "$STAGE/Src/FULL_PACKAGE.HC"

    boot_air() {
      (cd "$STAGE" && AIWN_BLOCK_STRICT=1 AIWN_BLOCK_TRACE=1 AIWN_BLOCK_SSA=1 \
        AIWN_BLOCK_LICM=3 AIWN_BLOCK_AOT_INLINE="$1" "$BIN" -db)
    }
    out=$(boot_air 2 2>&1) || { printf '%s\n' "$out"; exit 1; }
    printf '%s\n' "$out"
    grep -qx 'SSA failures=0' <<< "$out"
    grep -qx 'LICM failures=0' <<< "$out"
    grep -Eq "^block-ssa fun='SsaSame' .*phis=[1-9][0-9]* .*folds=[1-9]" <<< "$out"
    grep -Eq "^block-licm fun='AirLicmTwoLoops' hoists=[2-4] " <<< "$out"
    grep -Fxq "block-inline caller='InlineSealedCaller' callee='InlineSealedLeaf'" <<< "$out"
    grep -Fxq "block-inline caller='InlineSealedLoop' callee='InlineSealedLeaf'" <<< "$out"
    test "$(grep -c "^block-inline caller='InlineTinyMulti' " <<< "$out")" -eq 4
    grep -Fxq "block-inline caller='InlineLateDivisor' callee='InlineTinyBias'" <<< "$out"
    if grep -Eq "^block-inline caller='(InlineIndirect|InlineForward|InlineImportControl)'" <<< "$out"; then exit 1; fi
    test -s "$STAGE/HCRT2.BIN"
    test -s "$STAGE/AotModule.BIN.Z"

    # Validate that the final binding check still rejects stale inlines.
    rm "$STAGE/AotModule.BIN.Z" "$STAGE/HCRT2.BIN" "$STAGE/HCRT2.DBG.Z"
    cat > "$STAGE/AotModule.HC" <<'EOF'
#include "Src/KernelA.HH"
U64 InlineSealedLeaf(U64 x) { return x*7+5; }
U64 InlineSealedCaller(U64 x) { return InlineSealedLeaf(x)+2; }
U64 InlineSealedLeaf(U64 x) { return x*11+19; }
EOF
    out=$(boot_air 2 2>&1 || true)
    printf '%s\n' "$out"
    grep -Fq 'AIR inlining: a same-module target changed binding' <<< "$out"
    test ! -e "$STAGE/AotModule.BIN.Z"
    ;;
  air_matrix)
    cp "$PWD/$EXTRA" "$STAGE/t_air_matrix.HC"
    for lvl in none speed speed_and_size; do
      out=$(AIWN_BLOCK_STRICT=1 "$BIN" --jit-opt-level "$lvl" -c -t "$STAGE" t_air_matrix.HC 2>&1)
      printf '[opt=%s]\n%s\n' "$lvl" "$out"
      grep -Eq '^AIR_MATRIX checks=[1-9][0-9]* failures=0[[:space:]]*$' <<< "$out"
    done
    ;;
  type_storage_matrix)
    cp "$PWD/$EXTRA" "$STAGE/type_storage_matrix.HC"
    for lvl in none speed speed_and_size; do
      out=$(AIWN_BLOCK_STRICT=1 "$BIN" --jit-opt-level "$lvl" -c -t "$STAGE" type_storage_matrix.HC 2>&1)
      printf '[opt=%s]\n%s\n' "$lvl" "$out"
      grep -Eq '^TYPE_STORAGE_MATRIX checks=[1-9][0-9]* failures=0[[:space:]]*$' <<< "$out"
    done
    ;;
  sf_arg_warn)
    exec bash "$PWD/$EXTRA" "$BIN" "$STAGE"
    ;;
  *)
    echo "Unknown test mode: $MODE" >&2
    exit 1
    ;;
esac
