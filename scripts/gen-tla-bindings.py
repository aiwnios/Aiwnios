#!/usr/bin/env python3
"""Generate tests/specs/GeneratedBindings.tla: TLA+ definitions for source constants.

Every value is extracted mechanically from the Aiwnios/AIR sources listed in
SOURCES below; nothing is hand-copied.  Specs that `EXTENDS GeneratedBindings`
therefore cannot drift from a source constant without
tests/specs/check_constants.py noticing.

Usage:
  python3 scripts/gen-tla-bindings.py            # (re)write tests/specs/GeneratedBindings.tla
  python3 scripts/gen-tla-bindings.py --check    # exit 1 if the checked-in file is stale
"""

from __future__ import annotations

import argparse
import ast
import os
import pathlib
import re
import shlex
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "tests" / "specs" / "GeneratedBindings.tla"

KERNEL_HH = ROOT / "Src" / "KernelA.HH"
SCHED_HC = ROOT / "Src" / "Sched.HC"
WINMGR_HC = ROOT / "Src" / "WinMgr.HC"
CIR_H = ROOT / "c" / "cir.h"
MEM_H = ROOT / "c" / "aiwn_mem.h"
MEM_C = ROOT / "c" / "mem.c"
AIR_IR_H = ROOT / "vendor" / "air" / "include" / "air" / "ir.h"
AIR_TIER_H = ROOT / "vendor" / "air" / "include" / "air" / "tier.h"
AIR_PGO_H = ROOT / "vendor" / "air" / "include" / "air" / "pgo.h"
AIR_OPCODES_DEF = ROOT / "vendor" / "air" / "include" / "air" / "opcodes.def"
AIR_EXITCODES_DEF = ROOT / "vendor" / "air" / "include" / "air" / "exitcodes.def"
WASM_C = ROOT / "vendor" / "air" / "src" / "wasm.c"

# Prefixes of source enums/defines that are exported to TLA.  Everything else
# in those headers (internal layout constants, arch ifdefs, ...) stays private.
KERNEL_PREFIXES = (
    "CTRL_ALT_", "DOCf_", "JIFFY_FREQ", "JOBCf_", "JOBT_", "JOBf_", "TASKf_", "SEMA_",
)
SCHED_PREFIXES = ("TASKf_",)
NAME_PREFIXES = {
    KERNEL_HH: KERNEL_PREFIXES,
    SCHED_HC: SCHED_PREFIXES,
    CIR_H: ("CIR_",),
    MEM_H: ("MEM_",),
    MEM_C: ("BC_",),
}

DEFINE_RE = re.compile(
    r"^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s+(.+?)\s*$"
)
IDENT_SUFFIX_RE = re.compile(r"(?<=[0-9A-Fa-f])[uUlL]+\b")
# A C identifier, not the tail of a hex literal like 0xFF.
IDENT_RE = re.compile(r"(?<![0-9A-Za-z_])[A-Za-z_][A-Za-z0-9_]*")


class Unresolved(Exception):
    """A C expression mentions something we cannot evaluate statically."""


# --------------------------------------------------------------------------
# C expression evaluation
# --------------------------------------------------------------------------

def _eval_node(node: ast.AST) -> int:
    if isinstance(node, ast.Expression):
        return _eval_node(node.body)
    if isinstance(node, ast.Constant) and isinstance(node.value, int):
        return node.value
    if isinstance(node, ast.BinOp):
        lhs, rhs = _eval_node(node.left), _eval_node(node.right)
        ops = {
            ast.Add: lambda a, b: a + b,
            ast.Sub: lambda a, b: a - b,
            ast.Mult: lambda a, b: a * b,
            ast.FloorDiv: lambda a, b: a // b,
            ast.Mod: lambda a, b: a % b,
            ast.LShift: lambda a, b: a << b,
            ast.RShift: lambda a, b: a >> b,
            ast.BitOr: lambda a, b: a | b,
            ast.BitAnd: lambda a, b: a & b,
            ast.BitXor: lambda a, b: a ^ b,
        }
        for typ, fn in ops.items():
            if isinstance(node.op, typ):
                return fn(lhs, rhs)
        raise Unresolved(f"operator {type(node.op).__name__}")
    if isinstance(node, ast.UnaryOp):
        val = _eval_node(node.operand)
        if isinstance(node.op, ast.USub):
            return -val
        if isinstance(node.op, ast.UAdd):
            return val
        if isinstance(node.op, ast.Invert):
            return ~val
        raise Unresolved(f"unary {type(node.op).__name__}")
    raise Unresolved(type(node).__name__)


def eval_c_expr(expr: str, env: dict[str, int]) -> int:
    """Evaluate a C integer constant expression with known macro values."""
    expr = re.sub(r"/\*.*?\*/", "", expr)
    expr = expr.split("//", 1)[0]
    expr = IDENT_SUFFIX_RE.sub("", expr)
    # Expand only identifiers that actually occur, longest first; expansion can
    # introduce new names, so iterate to a fixed point.
    for _ in range(64):
        names = {n for n in IDENT_RE.findall(expr) if n in env}
        if not names:
            break
        for name in sorted(names, key=len, reverse=True):
            expr = re.sub(
                rf"(?<![0-9A-Za-z_]){re.escape(name)}(?![0-9A-Za-z_])",
                str(env[name]),
                expr,
            )
    unknown = [n for n in IDENT_RE.findall(expr) if n not in env]
    if unknown:
        raise Unresolved(f"unknown identifier {unknown[0]} in {expr!r}")
    expr = expr.strip()
    if not expr:
        raise Unresolved("empty expression")
    # C integer division truncates towards zero; Python // floors.  None of
    # the exported constants divide, but keep the translation faithful.
    expr = re.sub(r"(?<!/)/(?!/)", "//", expr)
    try:
        tree = ast.parse(expr, mode="eval")
    except SyntaxError as exc:  # pragma: no cover - defensive
        raise Unresolved(str(exc)) from exc
    return _eval_node(tree)


def parse_defines(path: pathlib.Path) -> list[tuple[str, str]]:
    """Return (name, raw value) for every object-like #define in path order."""
    out: list[tuple[str, str]] = []
    with path.open("rb") as f:
        for raw in f:
            line = raw.decode("latin1")
            m = DEFINE_RE.match(line)
            if m:
                out.append((m.group(1), m.group(2)))
    return out


def resolve_defines(path: pathlib.Path, seed: dict[str, int] | None = None) -> dict[str, int]:
    """Resolve every evaluable #define in path, iterating to a fixed point."""
    env: dict[str, int] = dict(seed or {})
    pending = parse_defines(path)
    while pending:
        progressed = False
        rest: list[tuple[str, str]] = []
        for name, expr in pending:
            try:
                env[name] = eval_c_expr(expr, env)
                progressed = True
            except Unresolved:
                rest.append((name, expr))
        pending = rest
        if not progressed:
            break
    return env


# --------------------------------------------------------------------------
# C compiler macros (the same toolchain that compiles wasm.c)
# --------------------------------------------------------------------------

_MACRO_CACHE: dict[str, int] | None = None


def c_macros() -> dict[str, int]:
    global _MACRO_CACHE
    if _MACRO_CACHE is not None:
        return _MACRO_CACHE
    cc = shlex.split(os.environ.get("CC", "cc"))
    proc = subprocess.run(
        [*cc, "-dM", "-E", "-include", "stdint.h", "-x", "c", "-"],
        input="",
        text=True,
        capture_output=True,
    )
    if proc.returncode != 0:
        raise SystemExit(
            f"gen-tla-bindings: cannot query {cc[0]} predefined macros: {proc.stderr.strip()}"
        )
    raw: list[tuple[str, str]] = []
    for line in proc.stdout.splitlines():
        m = re.match(r"#define\s+([A-Za-z_][A-Za-z0-9_]*)\s+(.+)$", line)
        if m:
            # Unwrap the standard __UINT64_C(123) / UINT32_C(4) literal helpers.
            value = re.sub(
                r"\b(?:__)?U?INT(?:8|16|32|64)_C\(([^()]*)\)", r"\1", m.group(2)
            )
            raw.append((m.group(1), value))
    out: dict[str, int] = {}
    pending = raw
    while pending:
        rest: list[tuple[str, str]] = []
        for name, expr in pending:
            try:
                out[name] = eval_c_expr(expr, out)
            except Unresolved:
                rest.append((name, expr))
        if len(rest) == len(pending):
            break
        pending = rest
    _MACRO_CACHE = out
    return out


def c_macro(name: str) -> int:
    macros = c_macros()
    if name not in macros:
        raise SystemExit(f"gen-tla-bindings: C macro {name} not defined by the compiler")
    return macros[name]


# --------------------------------------------------------------------------
# AIR header enums
# --------------------------------------------------------------------------

def parse_def_enum(path: pathlib.Path, macro: str) -> list[str]:
    """Parse `MACRO(Name, text)` lines from a .def file, in declaration order."""
    out: list[str] = []
    pat = re.compile(rf"^\s*{re.escape(macro)}\(\s*([A-Za-z_][A-Za-z0-9_]*)")
    for line in path.read_text(encoding="utf-8").splitlines():
        m = pat.match(line)
        if m:
            out.append(m.group(1))
    return out


def parse_c_enum(text: str, tag: str) -> dict[str, int]:
    """Parse `typedef enum { ... } tag;` (implicit and explicit values)."""
    m = re.search(rf"typedef\s+enum\s*\{{(.*?)\}}\s*{re.escape(tag)}\s*;", text, re.DOTALL)
    if not m:
        raise SystemExit(f"gen-tla-bindings: enum {tag} not found")
    out: dict[str, int] = {}
    nxt = 0
    for item in m.group(1).split(","):
        item = re.sub(r"/\*.*?\*/", "", item, flags=re.DOTALL).strip()
        item = re.sub(r"//.*", "", item).strip()
        if not item:
            continue
        if "=" in item:
            name, expr = item.split("=", 1)
            name = name.strip()
            nxt = eval_c_expr(expr.strip(), out)
        else:
            name = item
        out[name] = nxt
        nxt += 1
    return out


# --------------------------------------------------------------------------
# Collection
# --------------------------------------------------------------------------

def _require(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"gen-tla-bindings: {message}")


def collect_kernel() -> dict[str, int]:
    out: dict[str, int] = {}
    for path, prefixes in ((KERNEL_HH, KERNEL_PREFIXES), (SCHED_HC, SCHED_PREFIXES)):
        local = resolve_defines(path)
        for name, val in local.items():
            if not name.startswith(prefixes):
                continue
            if name in out and out[name] != val:
                raise SystemExit(
                    f"gen-tla-bindings: {name} is {out[name]} and {val} in different headers"
                )
            out[name] = val
    return out


def collect_c() -> dict[str, int]:
    out: dict[str, int] = {}
    for path in (CIR_H, MEM_H, MEM_C):
        prefixes = NAME_PREFIXES[path]
        env = resolve_defines(path)
        for name, val in env.items():
            if name.startswith(prefixes):
                out[name] = val
    _require(out.get("CIR_CHUNK_SZ") == 1 << out.get("CIR_CHUNK_BITS", -1),
             "CIR_CHUNK_SZ is not 1 << CIR_CHUNK_BITS")
    _require(out.get("MEM_PAG_SIZE") == 1 << out.get("MEM_PAG_BITS", -1),
             "MEM_PAG_SIZE is not 1 << MEM_PAG_BITS")
    _require(out.get("BC_ARENA_SIZE", 0) % out.get("BC_SHADOW_SIZE", 1) == 0,
             "BC_SHADOW_SIZE does not divide BC_ARENA_SIZE")
    out["BC_SHADOW_GRANULE"] = out["BC_ARENA_SIZE"] // out["BC_SHADOW_SIZE"]

    # Structural facts the TLA abstractions share with the allocator: the
    # slab's buddy order span, the heap arena slots and the size-class table.
    mem_c_text = MEM_C.read_text(encoding="utf-8")
    mem_h_text = MEM_H.read_text(encoding="utf-8")
    slab_orders = re.search(r"CQue\s+free\[(\d+)\]", mem_c_text)
    _require(slab_orders is not None, "CSlab buddy free-list span not found in c/mem.c")
    out["AIWN_MEM_SLAB_FREE_ORDERS"] = int(slab_orders.group(1))
    arena_slots = re.search(r"CHeapCtrlArena\s+arenas\[(\d+)\]", mem_h_text)
    _require(arena_slots is not None, "CHeapCtrl arena slots not found in c/aiwn_mem.h")
    out["AIWN_MEM_ARENA_SLOTS"] = int(arena_slots.group(1))
    class_table = re.search(r"mem_size_class\[(\d+)\]", mem_c_text)
    _require(class_table is not None, "mem_size_class table not found in c/mem.c")
    out["AIWN_MEM_SIZE_CLASS_COUNT"] = int(class_table.group(1))
    class_shift = re.search(r"mem_size_class\[[^\]]*>>\s*(\d+)\]", mem_c_text)
    _require(class_shift is not None, "mem_size_class granule shift not found in c/mem.c")
    out["AIWN_MEM_SIZE_CLASS_GRANULE"] = 1 << int(class_shift.group(1))
    return out


def collect_air_headers() -> dict[str, int]:
    out: dict[str, int] = {}

    # AIR type tags (ir.h) and the tier/PGO enums (tier.h, pgo.h).
    ir_text = AIR_IR_H.read_text(encoding="utf-8")
    for name, val in parse_c_enum(ir_text, "AirType").items():
        out[name] = val
    tier_text = AIR_TIER_H.read_text(encoding="utf-8")
    for tag in ("AirTierState",):
        for name, val in parse_c_enum(tier_text, tag).items():
            out[name] = val
    tier_pgo_body = None
    for block in re.finditer(r"enum\s*\{([^}]*)\}", tier_text, re.DOTALL):
        if "AIR_TIER_PGO_PROFILE" in block.group(1):
            tier_pgo_body = block.group(1)
            break
    _require(tier_pgo_body is not None, "AIR_TIER_PGO_* enum not found")
    nxt = 0
    for item in tier_pgo_body.split(","):
        item = re.sub(r"/\*.*?\*/", "", item, flags=re.DOTALL).strip()
        if not item:
            continue
        if "=" in item:
            name, expr = (part.strip() for part in item.split("=", 1))
            nxt = eval_c_expr(expr, out)
        else:
            name = item
        out[name] = nxt
        nxt += 1
    pgo_env = resolve_defines(AIR_PGO_H)
    for name, val in pgo_env.items():
        if name.startswith("AIR_PGO_"):
            out[name] = val

    # Exit codes are an ordered enum in exitcodes.def.
    for idx, name in enumerate(parse_def_enum(AIR_EXITCODES_DEF, "AIR_EXITCODE")):
        out[f"AIR_EXIT_{name.removeprefix('AIR_')}"] = idx
    # Bind the opcodes the TLA models actually talk about.
    wanted_ops = {"AIR_ADD", "AIR_FRAME_ADDR", "AIR_BOUNDS_CHECK", "AIR_LOAD",
                  "AIR_STORE", "AIR_ICMP", "AIR_ATOMIC_RMW"}
    for idx, name in enumerate(parse_def_enum(AIR_OPCODES_DEF, "AIR_OPCODE")):
        if name in wanted_ops:
            out[f"AIR_OPIDX_{name.removeprefix('AIR_')}"] = idx
    _require(wanted_ops <= {f"AIR_{n}" for n in
                            (k.removeprefix("AIR_OPIDX_") for k in out if k.startswith("AIR_OPIDX_"))},
             "a requested AIR opcode is missing from opcodes.def")
    return out


def collect_wasm() -> dict[str, int]:
    text = WASM_C.read_text(encoding="utf-8")
    _require("uint64_t" in text or "UINT64_MAX" in text,
             "wasm.c no longer shows a 64-bit address word")
    word_bits = c_macro("UINT64_MAX").bit_length()
    _require(word_bits == 64, f"unexpected UINT64_MAX bit length {word_bits}")

    _require("INT32_MAX" in text, "wasm.c no longer guards folded offsets with INT32_MAX")
    int32_max = c_macro("INT32_MAX")
    int32_bits = int32_max.bit_length()
    _require((1 << int32_bits) - 1 == int32_max, "INT32_MAX is not 2^n - 1")

    guards = {int(v) for v in re.findall(r"imm\s*<\s*([0-9]+)", text)}
    _require(len(guards) == 1, f"expected one NULL guard literal in wasm.c, found {sorted(guards)}")
    guard = guards.pop()
    _require(guard & (guard - 1) == 0, f"NULL guard {guard} is not a power of two")
    guard_bits = guard.bit_length() - 1

    widths_match = re.search(
        r"width\s*!=\s*(\d+)\s*&&\s*width\s*!=\s*(\d+)\s*&&\s*width\s*!=\s*(\d+)\s*&&\s*width\s*!=\s*(\d+)",
        text,
    )
    if widths_match is not None:
        widths = {int(w) for w in widths_match.groups()}
    else:
        _require("air_rmw_width_valid(width)" in text, "wasm.c access-width check not found")
        rmw_text = (ROOT / "vendor/air/include/air/atomic_rmw.h").read_text(encoding="utf-8")
        rmw_match = re.search(
            r"air_rmw_width_valid\(unsigned\s+bytes\)\s*\{\s*return\s+bytes\s*==\s*(\d+)\s*\|\|\s*bytes\s*==\s*(\d+)\s*\|\|\s*bytes\s*==\s*(\d+)\s*\|\|\s*bytes\s*==\s*(\d+)\s*;",
            rmw_text,
        )
        _require(rmw_match is not None, "atomic_rmw.h air_rmw_width_valid check not found")
        widths = {int(w) for w in rmw_match.groups()}
    _require(widths == {1, 2, 4, 8}, f"unexpected wasm.c access widths {sorted(widths)}")
    max_access = max(widths)

    mem64 = re.search(r"if\s*\(shared\)\s*uleb\(&w,\s*memory64\?(\d+):(\d+)\)", text)
    _require(mem64 is not None, "wasm.c shared memory limit not found")
    max_pages = int(mem64.group(1))
    wasm_page_size = 65536  # WebAssembly spec: one memory page is 64 KiB.
    max_mem = max_pages * wasm_page_size
    _require(max_mem == 8 * (1 << 30), f"memory64 maximum {max_mem} is not the documented 8 GiB")
    mem_bits = max_mem.bit_length() - 1
    _require(1 << mem_bits == max_mem, "memory64 maximum is not a power of two")

    out = {
        "AIR_WASM_WORD_BITS": word_bits,
        "AIR_WASM_INT32_MAX": int32_max,
        "AIR_WASM_INT32_MAX_BITS": int32_bits,
        "AIR_WASM_NULL_GUARD": guard,
        "AIR_WASM_NULL_GUARD_BITS": guard_bits,
        "AIR_WASM_MAX_ACCESS": max_access,
        # The byte value is validated above against the "8 GiB max" comment but
        # not exported: TLC only has 32-bit integers and evaluates every
        # definition of an extended module.  The bit count is what specs use.
        "AIR_WASM_MAX_MEM_BITS": mem_bits,
    }
    for width in sorted(widths):
        out[f"AIR_WASM_WIDTH_{width}"] = width
    return out


def collect_all() -> dict[str, list[tuple[str, int]]]:
    """Return {source label: [(TLA name, value), ...]} in emission order."""
    return {
        "Src/KernelA.HH + Src/Sched.HC": sorted(collect_kernel().items()),
        "c/cir.h + c/aiwn_mem.h + c/mem.c": sorted(collect_c().items()),
        "vendor/air/include/air/*.h": sorted(collect_air_headers().items()),
        "vendor/air/src/wasm.c": list(collect_wasm().items()),
    }


def collect_flat() -> dict[str, int]:
    out: dict[str, int] = {}
    for items in collect_all().values():
        for name, val in items:
            if name in out and out[name] != val:
                raise SystemExit(
                    f"gen-tla-bindings: conflicting values for {name}: {out[name]} vs {val}"
                )
            out[name] = val
    return out


def render(groups: dict[str, list[tuple[str, int]]] | None = None) -> str:
    groups = groups or collect_all()
    lines = [
        "-------------------------- MODULE GeneratedBindings --------------------------",
        "(* GENERATED FILE - DO NOT EDIT.",
        "",
        "   TLA+ definitions for Aiwnios/AIR source constants and state-bit enums,",
        "   extracted mechanically by scripts/gen-tla-bindings.py from:",
        "     Src/KernelA.HH, Src/Sched.HC, Src/WinMgr.HC,",
        "     c/cir.h, c/aiwn_mem.h, c/mem.c,",
        "     vendor/air/include/air/*.h, vendor/air/src/wasm.c",
        "",
        "   Specs consume these by `EXTENDS GeneratedBindings`;",
        "   tests/specs/check_constants.py fails on drift or on a spec that is neither",
        "   bound nor explicitly allowlisted. Regenerate with:",
        "     python3 scripts/gen-tla-bindings.py",
        "*)",
        "",
    ]
    for label, items in groups.items():
        lines.append(f"\\* ---- {label} ----")
        for name, val in items:
            lines.append(f"{name} == {val}")
        lines.append("")
    lines.append("=" * 77)
    lines.append("")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true", help="fail if the checked-in file is stale")
    args = ap.parse_args(argv)
    text = render()
    if args.check:
        if not OUT.exists() or OUT.read_text(encoding="utf-8") != text:
            print(f"{OUT} is stale; run python3 scripts/gen-tla-bindings.py", file=sys.stderr)
            return 1
        print(f"{OUT.name} is up to date")
        return 0
    OUT.write_text(text, encoding="utf-8")
    print(f"wrote {OUT.relative_to(ROOT)} ({len(collect_flat())} bindings)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
