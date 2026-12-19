#!/usr/bin/env python3
"""Mutation controls for the real-code sort harnesses.

Each control copies the REAL source into a scratch tree, applies one wrong
change there (never to the production tree), rebuilds, and requires the
corresponding harness to FAIL. A control that still passes means the harness
is not actually bound to that piece of production code.

Usage:
  python3 tests/mc/mutation_control.py [--root REPO] [--cc clang] [--only NAME]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile

# (name, source file, old text, new text, replace_all)
MUTATIONS = [
    (
        "aiwn-node-power-fastpath",
        "c/aiwn_sort.h",
        "return x ? ((unsigned)__builtin_clzll(x) - 31u) : 32u;",
        "return x ? ((unsigned)__builtin_clzll(x) - 30u) : 32u;",
        False,
    ),
    (
        "aiwn-merge-tie",
        "c/aiwn_sort.h",
        "int take_r = !!(LESS(r[j], l[i]));",
        "int take_r = !LESS(l[i], r[j]);",
        False,
    ),
    (
        "qsort-i64-backward-tie",
        "Src/QSort.HC",
        "if ((*fp_compare)(buf[j],base[i])<0)\n\t      base[k--]=base[i--];",
        "if ((*fp_compare)(buf[j],base[i])<=0)\n\t      base[k--]=base[i--];",
        False,
    ),
    (
        "qsort2b-forward-tie",
        "Src/QSort.HC",
        "if ((*fp_compare)(p2,p1)<0) {",
        "if ((*fp_compare)(p2,p1)<=0) {",
        True,
    ),
]

COMMON = ["-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror"]
AIWN_FLAGS = COMMON + ["-fno-omit-frame-pointer", "-fsanitize=address,undefined"]
QSORT_FLAGS = COMMON + [
    # HolyC has no pointer/function-pointer types; the verbatim C translation
    # of QSort's width-8 dispatch puns both. Keep every other check enabled.
    "-Wno-incompatible-pointer-types",
    "-Wno-incompatible-function-pointer-types",
    "-fsanitize=address,undefined",
    "-fno-sanitize=function",
    # HolyC has no strict-aliasing rules; keep the verbatim pun.
    "-fno-strict-aliasing",
]


def run(cmd, cwd, timeout=600):
    return subprocess.run(
        cmd, cwd=cwd, timeout=timeout, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True)


def control(root, cc, name, rel, old, new, replace_all):
    harness = ("tests/mc/mc_qsort_real.c" if rel.endswith(".HC")
               else "tests/mc/mc_aiwn_sort_real.c")
    with tempfile.TemporaryDirectory(prefix="aiwn-sort-mut.") as tmp:
        dst = os.path.join(tmp, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(os.path.join(root, rel), dst)
        with open(dst, "r", encoding="utf-8", errors="surrogateescape") as f:
            text = f.read()
        count = text.count(old)
        if count == 0 or (count != 1 and not replace_all):
            return f"FAIL ({name}): mutation anchor matched {count} times"
        with open(dst, "w", encoding="utf-8", errors="surrogateescape") as f:
            f.write(text.replace(old, new) if replace_all
                    else text.replace(old, new, 1))

        if rel.endswith(".HC"):
            gen = run([sys.executable, os.path.join(root, "tests/mc/hc_to_c.py"),
                       "--root", tmp, "--qsort",
                       "--out", os.path.join(tmp, "qsort_translated.h")], root)
            if gen.returncode != 0:
                return f"FAIL ({name}): hc_to_c.py failed:\n{gen.stdout}"
            flags = QSORT_FLAGS
        else:
            flags = AIWN_FLAGS

        exe = os.path.join(tmp, "harness")
        build = run([cc, *flags, "-I", tmp, "-I", root,
                     os.path.join(root, harness), "-o", exe], root)
        if build.returncode != 0:
            return (f"FAIL ({name}): mutated tree did not compile "
                    f"(rc={build.returncode}):\n{build.stdout[-2000:]}")
        result = run([exe], root)
        if result.returncode == 0:
            return (f"FAIL ({name}): harness PASSED on mutated code:\n"
                    f"{result.stdout[-2000:]}")
        first = next((line for line in result.stdout.splitlines()
                      if "Assertion" in line or "runtime error" in line),
                     result.stdout.splitlines()[-1] if result.stdout else "")
        return f"PASS ({name}): harness rejected mutant (rc={result.returncode}) {first}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.dirname(
        os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
    ap.add_argument("--cc", default=os.environ.get("CC", "clang"))
    ap.add_argument("--only", default=None)
    args = ap.parse_args()
    root = os.path.abspath(args.root)
    failed = 0
    for name, rel, old, new, replace_all in MUTATIONS:
        if args.only and args.only != name:
            continue
        line = control(root, args.cc, name, rel, old, new, replace_all)
        print(line, flush=True)
        if line.startswith("FAIL"):
            failed += 1
    if failed:
        print(f"[mutation-control] {failed} control(s) FAILED", file=sys.stderr)
        return 1
    print("[mutation-control] all mutants were rejected by the real-code "
          "harnesses.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
