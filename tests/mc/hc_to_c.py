#!/usr/bin/env python3
"""On-the-fly HolyC -> C11 extractor & translator for real-code model checking.

Extracts ACTUAL function definitions straight from Src/*.HC and Src/*.HH at
test time (zero hand-transcribed copies), translates HolyC syntax to strict
C11, and emits `#line` directives pointing back to the original Src/ files.
"""
import argparse
import os
import re
import sys

# Default extraction manifest: (relative_path, [function_names...])
DEFAULT_TARGETS = [
    ("Src/MultiProc.HC", ["CoreAPSethTask"]),
    ("Src/WinMgr.HC", ["Refresh", "WinMgrRenderFrame"]),
    ("Src/Job.HC", ["TaskWait", "TaskText", "TaskMsg"]),
    ("Src/Sched.HC", ["TaskQueInsChild"]),
    ("Src/CompilerA.HH", ["CirOrderEnsure", "CirOrderRebuild"]),
]

# Focused sorting harness targets: the public entry points plus the width-8
# and arbitrary-width workers they dispatch to.
QSORT_TARGETS = [
    ("Src/QSort.HC", ["QSortI64", "QSort2a", "QSort2b", "QSort"]),
]

# Zero-argument HolyC functions invoked without parentheses in Src/*.HC.
ZERO_ARG_CALLS = (
    "BreakLock",
    "BreakUnlock",
    "TaskKillDying",
    "FlushMsgs",
    "__GetTicks",
    "Yield",
    "DocPut",
    "GrUpdateScrn",
    "tS",
)


def extract_function(lines, fn_name, src_path):
    """Extract a complete top-level HolyC function definition by brace matching."""
    sig_re = re.compile(
        r"^\s*(?:public\s+)?(?:(?:U0|I64|U64|I32|U32|U8|Bool|F64)\s+|[A-Z][A-Za-z0-9_]*\s*\*+\s*)"
        + re.escape(fn_name)
        + r"\s*\("
    )
    start_idx = None
    for i, line in enumerate(lines):
        if sig_re.match(line):
            start_idx = i
            break
    if start_idx is None:
        raise RuntimeError(f"Function '{fn_name}' not found in {src_path}")

    # Walk forward tracking brace depth (ignoring // and /* */ comments and strings).
    depth = 0
    saw_open = False
    in_block_comment = False
    end_idx = None

    for i in range(start_idx, len(lines)):
        s = lines[i]
        j = 0
        n = len(s)
        in_str = None
        while j < n:
            ch = s[j]
            nxt = s[j + 1] if j + 1 < n else ""
            if in_block_comment:
                if ch == "*" and nxt == "/":
                    in_block_comment = False
                    j += 2
                    continue
                j += 1
                continue
            if in_str:
                if ch == "\\":
                    j += 2
                    continue
                if ch == in_str:
                    in_str = None
                j += 1
                continue
            if ch == "/" and nxt == "/":
                break
            if ch == "/" and nxt == "*":
                in_block_comment = True
                j += 2
                continue
            if ch in ('"', "'"):
                in_str = ch
                j += 1
                continue
            if ch == "{":
                depth += 1
                saw_open = True
            elif ch == "}":
                depth -= 1
                if saw_open and depth == 0:
                    end_idx = i
                    break
            j += 1
        if end_idx is not None:
            break

    if end_idx is None:
        raise RuntimeError(f"Unclosed brace for '{fn_name}' in {src_path}")
    return start_idx + 1, "".join(lines[start_idx : end_idx + 1])


def translate_holyc_to_c(code, fn_name):
    """Translate HolyC idioms in an extracted function to C11."""
    # 1. Strip `public` qualifier on function signature.
    code = re.sub(r"\bpublic\s+", "", code, count=1)

    # 2. Function signature: strip HolyC default parameter values (`=1`, `=FALSE`, `=NULL`),
    #    and convert empty `()` parameter list to `(void)`.
    brace_pos = code.find("{")
    sig = code[:brace_pos]
    body = code[brace_pos:]
    sig = re.sub(r"\s*=\s*[^,)]+", "", sig)
    sig = re.sub(r"\(\s*\)", "(void)", sig, count=1)
    # Return type U0 -> void.
    sig = re.sub(r"\bU0\b", "void", sig)

    # 3. HolyC pointer declarations: `Type *a,b;` means BOTH `a` and `b` are `Type *`!
    def fix_ptr_decl(m):
        indent, typ, rest = m.group(1), m.group(2), m.group(3)
        parts = [p.strip() for p in rest.split(",")]
        fixed = []
        for p in parts:
            if not p.startswith("*"):
                p = "*" + p
            fixed.append(p)
        return f"{indent}{typ} {', '.join(fixed)};"

    body = re.sub(
        r"^([ \t]*)(CTask|CJob|CJobCtrl|CDoc|CIRNode|CIRArray|CCmpCtrl|U8|I64|I32)\s+(\*[^;=\n]+,[^;=\n]+);",
        fix_ptr_decl,
        body,
        flags=re.MULTILINE,
    )

    # 4. HolyC omitted default arguments in calls: `,,` -> `, 0, `
    while ",," in body:
        body = body.replace(",,", ", 0, ")

    # 5. HolyC 1-arg call to 2-arg default-param function TaskWait(srv) -> TaskWait(srv, FALSE)
    body = re.sub(r"\bTaskWait\(([^,()]+)\)", r"TaskWait(\1, FALSE)", body)

    # 6. HolyC `PAUSE` statement without semicolon -> `PAUSE;`
    body = re.sub(r"\bPAUSE(?!\s*;)", "PAUSE;", body)

    # 7. Zero-argument HolyC function calls written without `()`
    for sym in ZERO_ARG_CALLS:
        # Replace standalone identifier not preceded by `.`/`->`/`&` and not followed by `(`.
        body = re.sub(
            rf"(?<![.>\w&])\b{sym}\b(?!\s*\()",
            f"{sym}()",
            body,
        )

    # 8. HolyC postfix typecast `expr(Type)` -> `(Type)(expr)` (never match `sizeof(Type)`).
    body = re.sub(
        r"\b(?!sizeof\b)([A-Za-z_][A-Za-z0-9_.\->]*)\((I64|U64|I32|U32|U8|F64|Bool)\)",
        r"(\2)(\1)",
        body,
    )

    # 9. HolyC intrusive circular-queue sentinel casts (CJobCtrl starts with CJob *next_waiting).
    body = re.sub(
        r"&\s*([A-Za-z_][A-Za-z0-9_]*->srv_ctrl\.next_waiting)",
        r"(CJob *)&\1",
        body,
    )
    body = re.sub(
        r"\b([A-Za-z_][A-Za-z0-9_]*)->next_waiting\s*!=\s*\1\b",
        r"\1->next_waiting != (CJob *)\1",
        body,
    )

    # 10. Normalize CRLF -> LF.
    out = (sig + body).replace("\r\n", "\n")
    return out


def parse_targets(values):
    """Parse repeatable --targets PATH:FN[,FN...] arguments."""
    targets = []
    for value in values:
        path, sep, names = value.partition(":")
        fns = [name.strip() for name in names.split(",") if name.strip()]
        if not sep or not path or not fns:
            raise SystemExit(f"invalid --targets {value!r}: expected PATH:FN[,FN...]")
        targets.append((path, fns))
    return targets


def main():
    ap = argparse.ArgumentParser(description="Translate real Src/*.HC functions to C11.")
    ap.add_argument("--root", required=True, help="Repository root containing Src/")
    ap.add_argument("--out", required=True, help="Output generated C header path")
    ap.add_argument(
        "--targets",
        action="append",
        metavar="PATH:FN[,FN...]",
        help="Extraction target, repeatable. Defaults to the mc_holyc_real manifest.",
    )
    ap.add_argument(
        "--qsort",
        action="store_true",
        help="Extract the Src/QSort.HC targets used by the focused sort harness.",
    )
    args = ap.parse_args()
    if args.targets and args.qsort:
        raise SystemExit("use either --targets or --qsort, not both")
    if args.targets:
        targets = parse_targets(args.targets)
    elif args.qsort:
        targets = QSORT_TARGETS
    else:
        targets = DEFAULT_TARGETS

    out_chunks = [
        "// AUTO-GENERATED ON THE FLY by tests/mc/hc_to_c.py from REAL Src/*.HC & Src/*.HH.",
        "// DO NOT HAND-EDIT. Every function below is extracted verbatim from the repository",
        "// and mechanically translated from HolyC to C11 at verification time.",
        "#pragma once",
        "",
    ]

    extracted_count = 0
    for rel_path, fn_names in targets:
        full_path = os.path.join(args.root, rel_path)
        with open(full_path, "r", encoding="utf-8", errors="replace") as f:
            lines = f.readlines()
        for fn_name in fn_names:
            start_line, raw = extract_function(lines, fn_name, rel_path)
            translated = translate_holyc_to_c(raw, fn_name)
            out_chunks.append(f"/* Extracted from {rel_path}:{start_line} ({fn_name}) */")
            out_chunks.append(f'#line {start_line} "{rel_path}"')
            out_chunks.append(translated)
            out_chunks.append("")
            extracted_count += 1

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write("\n".join(out_chunks))

    print(f"[hc_to_c] Translated {extracted_count} real HolyC functions -> {args.out}")


if __name__ == "__main__":
    main()
