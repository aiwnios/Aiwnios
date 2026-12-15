#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
exec frama-c -cpp-extra-args=-Ivendor/air/include -wp -wp-rte -wp-prover qed,z3 -wp-timeout 15 \
  -wp-fct air_operand,air_arity,air_has_side_effect,air_fold_un,air_fold_bin,air_fold_icmp,air_is_pow2,air_is_identity_rhs,air_is_zero_rhs,x64_put,x64_rex_w,x64_modrm,x64_cc_from_air,x64_fixup,x64_patch_rel32 \
  vendor/air/tests/proof.c
