#!/usr/bin/env python3
"""Bind every TLA+ spec to source constants, or to an explicit allowlist.

Enumerates every .tla in tests/specs/ and every AIR spec in vendor/air/specs/.
Each spec must be either:

  (a) source-bound - its constants/state bits are definitions generated
      mechanically from the Aiwnios/AIR sources into
      tests/specs/GeneratedBindings.tla by scripts/gen-tla-bindings.py, and every
      numeric literal it still contains is checked against that module; or
  (b) explicitly allowlisted as an abstract model in
      tests/specs/tla_bindings.json with a documented reason.

A newly added spec, cfg file, cfg constant, or hardcoded numeric constant
that is neither bound nor allowlisted is a hard failure - nothing is skipped
silently.  The same registry classifies every constant assignment in every
TLC config (exploration bounds must say so; source-bound values are
compared exactly).

Exit status: 0 all bindings verified, 1 on any drift/unbound item.
"""

from __future__ import annotations

import ast
import importlib.util
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
SPECS_DIR = ROOT / "tests" / "specs"
AIR_SPECS_DIR = ROOT / "vendor" / "air" / "specs"
REGISTRY = SPECS_DIR / "tla_bindings.json"
GENERATED = SPECS_DIR / "GeneratedBindings.tla"
GEN_SCRIPT = ROOT / "scripts" / "gen-tla-bindings.py"

KERNEL_HH = ROOT / "Src" / "KernelA.HH"
SCHED_HC = ROOT / "Src" / "Sched.HC"
WINMGR_HC = ROOT / "Src" / "WinMgr.HC"
MC_HOLYC_REAL = ROOT / "tests" / "mc" / "mc_holyc_real.c"

C_DEFINE_RE = re.compile(
    r"^\s*#\s*define\s+([A-Za-z0-9_]+)\s+\(?\s*(0x[0-9A-Fa-f]+|[0-9]+)[uUlL]*\s*\)?(?:\s|/\*|//|$)"
)
C_ENUM_BLOCK_RE = re.compile(r"\benum\s*\{([^}]*)\}\s*;?", re.DOTALL)
C_ENUM_ITEM_RE = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(0x[0-9A-Fa-f]+|[0-9]+)\s*,?\s*$")
SYM_REF_RE = re.compile(r"\b((?:TASKf|JOBf|JOBCf|JOBT|SEMA|DOCf|CTRL_ALT)_[A-Z0-9_]+)\b")
TLA_LITERAL_DEF_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*==\s*(-?[0-9]+)\s*$")
TLA_DEF_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*==\s*(.+?)\s*$")
GENERATED_LINE_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*==\s*(-?[0-9]+)\s*$")

CFG_SECTION_WORDS = {
    "SPECIFICATION", "SPEC", "CONSTANT", "CONSTANTS", "INIT", "NEXT",
    "INVARIANT", "INVARIANTS", "PROPERTY", "PROPERTIES", "SYMMETRY",
    "CONSTRAINT", "CONSTRAINTS", "ACTION_CONSTRAINT", "ACTION_CONSTRAINTS",
    "VIEW", "POSTCONDITION", "ALIAS", "CHECK_DEADLOCK",
}

errors: list[str] = []
checked: list[str] = []


def fail(msg: str) -> None:
    errors.append(msg)


def ok(msg: str) -> None:
    checked.append(msg)


# --------------------------------------------------------------------------
# Generated module
# --------------------------------------------------------------------------

def load_generator():
    spec = importlib.util.spec_from_file_location("gen_tla_bindings", GEN_SCRIPT)
    if spec is None or spec.loader is None:  # pragma: no cover - defensive
        raise SystemExit(f"cannot load {GEN_SCRIPT}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def parse_generated(path: pathlib.Path) -> dict[str, int]:
    out: dict[str, int] = {}
    if not path.exists():
        fail(f"{path.relative_to(ROOT)} is missing (run scripts/gen-tla-bindings.py)")
        return out
    for line in path.read_text(encoding="utf-8").splitlines():
        m = GENERATED_LINE_RE.match(line)
        if m:
            out[m.group(1)] = int(m.group(2), 10)
    return out


# --------------------------------------------------------------------------
# Small TLA+ expression evaluator (arithmetic, comparisons, set membership)
# --------------------------------------------------------------------------

class TlaEvalError(Exception):
    pass


def _eval_node(node: ast.AST, env: dict[str, object]):
    if isinstance(node, ast.Expression):
        return _eval_node(node.body, env)
    if isinstance(node, ast.Constant) and isinstance(node.value, (int, str, bool)):
        return node.value
    if isinstance(node, ast.Name):
        if node.id not in env:
            raise TlaEvalError(f"unbound name {node.id}")
        return env[node.id]
    if isinstance(node, ast.BinOp):
        lhs, rhs = _eval_node(node.left, env), _eval_node(node.right, env)
        table = {
            ast.Add: lambda a, b: a + b,
            ast.Sub: lambda a, b: a - b,
            ast.Mult: lambda a, b: a * b,
            ast.FloorDiv: lambda a, b: a // b,
            ast.Mod: lambda a, b: a % b,
            ast.Pow: lambda a, b: a ** b,
        }
        for typ, fn in table.items():
            if isinstance(node.op, typ):
                return fn(lhs, rhs)
        raise TlaEvalError(f"unsupported operator {type(node.op).__name__}")
    if isinstance(node, ast.UnaryOp):
        val = _eval_node(node.operand, env)
        if isinstance(node.op, ast.USub):
            return -val
        if isinstance(node.op, ast.UAdd):
            return val
        if isinstance(node.op, ast.Not):
            return not val
        raise TlaEvalError(f"unsupported unary {type(node.op).__name__}")
    if isinstance(node, ast.Compare):
        left = _eval_node(node.left, env)
        for op, comparator in zip(node.ops, node.comparators):
            right = _eval_node(comparator, env)
            table = {
                ast.Eq: lambda a, b: a == b,
                ast.NotEq: lambda a, b: a != b,
                ast.Lt: lambda a, b: a < b,
                ast.LtE: lambda a, b: a <= b,
                ast.Gt: lambda a, b: a > b,
                ast.GtE: lambda a, b: a >= b,
                ast.In: lambda a, b: a in b,
                ast.NotIn: lambda a, b: a not in b,
            }
            matched = False
            for typ, fn in table.items():
                if isinstance(op, typ):
                    if not fn(left, right):
                        return False
                    matched = True
                    break
            if not matched:
                raise TlaEvalError(f"unsupported comparison {type(op).__name__}")
            left = right
        return True
    if isinstance(node, ast.BoolOp):
        vals = [_eval_node(v, env) for v in node.values]
        if isinstance(node.op, ast.And):
            return all(vals)
        if isinstance(node.op, ast.Or):
            return any(vals)
    if isinstance(node, ast.Set):
        return {_eval_node(e, env) for e in node.elts}
    if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and not node.args:
        if node.func.id == "set":
            return set()
        if node.func.id == "frozenset":
            return frozenset()
    raise TlaEvalError(f"unsupported syntax {type(node).__name__}")


def tla_literal(value) -> str:
    """Render a Python-side cfg/source value as a TLA/Python expression."""
    if isinstance(value, frozenset):
        if not value:
            return "set()"
        return "{" + ", ".join(tla_literal(v) for v in sorted(value, key=str)) + "}"
    if isinstance(value, str):
        return repr(value)
    if isinstance(value, tuple) and len(value) == 2 and value[0] == "model_value":
        return repr(value[1])
    return str(value)


def eval_tla(expr: str, env: dict[str, object]):
    """Evaluate the TLA subset used by binding expressions."""
    text = expr
    text = re.sub(r"\\div\b", "//", text)
    text = text.replace("/\\", " and ").replace("\\/", " or ")
    text = text.replace("\\in", " in ").replace("\\notin", " not in ")
    text = text.replace("/=", "!=")
    text = re.sub(r"(?<![<>=!\\])=(?!=)", "==", text)
    text = text.replace("#", "!=")
    text = re.sub(r"\bTRUE\b", "True", text)
    text = re.sub(r"\bFALSE\b", "False", text)
    text = text.replace("^", "**")
    # Substitute known names token by token, longest first; unknown names are
    # left in place so the evaluator reports them.
    for name in sorted(env, key=len, reverse=True):
        text = re.sub(
            rf"(?<![A-Za-z0-9_]){re.escape(name)}(?![A-Za-z0-9_])",
            tla_literal(env[name]),
            text,
        )
    try:
        tree = ast.parse(text.strip(), mode="eval")
    except SyntaxError as exc:
        raise TlaEvalError(f"cannot parse {expr!r} ({text!r}): {exc}") from exc
    try:
        return _eval_node(tree, {})
    except TlaEvalError:
        raise
    except Exception as exc:  # pragma: no cover - defensive
        raise TlaEvalError(f"cannot evaluate {expr!r}: {exc}") from exc


# --------------------------------------------------------------------------
# TLA+ and cfg parsing
# --------------------------------------------------------------------------

def strip_tla_comments(text: str) -> str:
    text = re.sub(r"\(\*.*?\*\)", "", text, flags=re.DOTALL)
    text = re.sub(r"\\\*.*", "", text)
    return text


def tla_definitions(text: str) -> dict[str, str]:
    """Top-level `Name == expr` definitions (single line, comments stripped)."""
    out: dict[str, str] = {}
    for line in strip_tla_comments(text).splitlines():
        m = TLA_DEF_RE.match(line.strip())
        if m and not line.startswith((" ", "\t")):
            out[m.group(1)] = m.group(2).strip()
    return out


def declared_constants(text: str) -> set[str]:
    """Names in the first CONSTANTS declaration of a TLA module."""
    lines = text.splitlines()
    for idx, line in enumerate(lines):
        if not re.match(r"^\s*CONSTANTS?\b", line):
            continue
        chunk = re.sub(r"^\s*CONSTANTS?\s*", "", line)
        pieces: list[str] = [chunk]
        for nxt in lines[idx + 1:]:
            if re.match(r"^\s*[A-Za-z_][A-Za-z0-9_]*\s*(==|\[)", nxt):
                break
            if re.match(r"^\s*(VARIABLES?|EXTENDS?|RECURSIVE|LOCAL|ASSUME|THEOREM|CONSTANTS?)\b", nxt):
                break
            pieces.append(nxt)
            if "\\*" not in nxt and nxt.strip() and not nxt.strip().endswith(","):
                # A bare name with no trailing comma ends the declaration.
                if re.fullmatch(r"^\s*[A-Za-z_][A-Za-z0-9_]*\s*$", nxt):
                    break
        names: set[str] = set()
        for piece in pieces:
            piece = re.sub(r"\\\*.*", "", piece)
            for token in piece.split(","):
                token = token.strip()
                if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", token):
                    names.add(token)
        return names
    return set()


def parse_cfg(path: pathlib.Path) -> dict[str, object]:
    """Parse the CONSTANTS section of a TLC cfg file."""
    constants: dict[str, object] = {}
    in_constants = False
    pending = ""
    pending_name = ""
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = re.sub(r"\\\*.*", "", raw).strip()
        if not line:
            continue
        first = line.split()[0]
        if first in CFG_SECTION_WORDS:
            in_constants = first in ("CONSTANT", "CONSTANTS")
            if in_constants:
                line = line[len(first):].strip()
                if not line:
                    continue
            else:
                continue
        if not in_constants:
            continue
        if pending_name:
            pending += " " + line
            if pending.count("{") <= pending.count("}"):
                constants[pending_name] = parse_cfg_value(pending)
                pending_name = ""
            continue
        m = re.match(r"([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*)$", line)
        if not m:
            continue
        name, value = m.group(1), m.group(2).strip()
        if value.count("{") > value.count("}"):
            pending_name, pending = name, value
            continue
        constants[name] = parse_cfg_value(value)
    return constants


def parse_cfg_value(text: str):
    text = text.strip()
    if re.fullmatch(r"-?[0-9]+", text):
        return int(text)
    if text.startswith("{") and text.endswith("}"):
        inner = text[1:-1].strip()
        if not inner:
            return frozenset()
        items = []
        for part in re.split(r"\s*,\s*", inner):
            part = part.strip()
            rng = re.fullmatch(r"(-?[0-9]+)\.\.(-?[0-9]+)", part)
            if rng:
                items.extend(range(int(rng.group(1)), int(rng.group(2)) + 1))
            elif re.fullmatch(r"-?[0-9]+", part):
                items.append(int(part))
            else:
                items.append(part)
        return frozenset(items)
    if text.startswith('"') and text.endswith('"'):
        return text[1:-1]
    if text == "TRUE":
        return True
    if text == "FALSE":
        return False
    return ("model_value", text)


def show_value(value) -> str:
    if isinstance(value, frozenset):
        return "{" + ", ".join(sorted(str(v) for v in value)) + "}"
    return str(value)


# --------------------------------------------------------------------------
# Registry
# --------------------------------------------------------------------------

def load_registry() -> dict:
    try:
        return json.loads(REGISTRY.read_text(encoding="utf-8"))
    except FileNotFoundError:
        fail(f"{REGISTRY.relative_to(ROOT)} is missing")
        return {"specs": {}}
    except json.JSONDecodeError as exc:
        fail(f"{REGISTRY.relative_to(ROOT)}: invalid JSON: {exc}")
        return {"specs": {}}


def resolve_reason(reason: str, reasons: dict[str, str]) -> str | None:
    if reason.startswith("@"):
        key = reason[1:]
        if key not in reasons:
            fail(f"binding reason @{key} is not defined in the registry's reasons table")
            return None
        return reasons[key]
    if not reason.strip():
        return None
    return reason


# --------------------------------------------------------------------------
# Per-spec source checks
# --------------------------------------------------------------------------

def check_extends(text: str, spec: str) -> bool:
    m = re.search(r"^\s*EXTENDS\s+(.+)$", text, re.MULTILINE)
    mods = set() if not m else {part.strip() for part in m.group(1).split(",")}
    if "GeneratedBindings" not in mods:
        fail(f"{spec}.tla does not EXTENDS GeneratedBindings")
        return False
    ok(f"{spec}: EXTENDS GeneratedBindings")
    return True


def check_symbol_refs(text: str, spec: str, generated: dict[str, int]) -> None:
    refs = sorted(set(SYM_REF_RE.findall(text)))
    missing = [name for name in refs if name not in generated]
    if missing:
        fail(f"{spec}.tla references symbols missing from GeneratedBindings: {', '.join(missing)}")
    else:
        ok(f"{spec}: {len(refs)} source symbol reference(s) resolve in GeneratedBindings")


def check_no_unbound_literals(text: str, spec: str, generated: dict[str, int]) -> None:
    seen = 0
    for name, expr in tla_definitions(text).items():
        m = TLA_LITERAL_DEF_RE.match(f"{name} == {expr}")
        if not m:
            continue
        seen += 1
        if name in generated:
            fail(
                f"{spec}.tla hardcodes {name} == {expr}; it must come from "
                f"GeneratedBindings ({name} == {generated[name]})"
            )
        else:
            fail(f"{spec}.tla defines unbound numeric constant {name} == {expr}")
    if not seen:
        ok(f"{spec}: no hardcoded numeric constants")


def check_sched_wasm(text: str, generated: dict[str, int]) -> None:
    check_extends(text, "AiwnSchedWasm")
    check_no_unbound_literals(text, "AiwnSchedWasm", generated)
    check_symbol_refs(text, "AiwnSchedWasm", generated)


def check_src_full(text: str, generated: dict[str, int]) -> None:
    check_extends(text, "AiwnSrcFull")
    check_no_unbound_literals(text, "AiwnSrcFull", generated)
    check_symbol_refs(text, "AiwnSrcFull", generated)


def check_heap_ownership(text: str, generated: dict[str, int]) -> None:
    check_extends(text, "AiwnHeapOwnership")
    check_no_unbound_literals(text, "AiwnHeapOwnership", generated)
    expr = tla_definitions(text).get("Classes")
    granule = generated.get("AIWN_MEM_SIZE_CLASS_GRANULE")
    if expr is None:
        fail("AiwnHeapOwnership.tla: Classes is not defined")
    elif granule is None:
        fail("GeneratedBindings: AIWN_MEM_SIZE_CLASS_GRANULE missing")
    elif "AIWN_MEM_SIZE_CLASS_GRANULE" not in expr:
        fail(
            f"AiwnHeapOwnership.tla: Classes == {expr} does not consume "
            "AIWN_MEM_SIZE_CLASS_GRANULE from GeneratedBindings"
        )
    else:
        try:
            value = eval_tla(expr, generated)
        except TlaEvalError as exc:
            fail(f"AiwnHeapOwnership.tla: cannot evaluate Classes: {exc}")
        else:
            expected = {granule, 2 * granule}
            if value != expected:
                fail(f"AiwnHeapOwnership.tla: Classes == {sorted(value)} != {sorted(expected)}")
            else:
                ok(f"AiwnHeapOwnership: Classes == {sorted(value)} from c/mem.c size classes")


AIR_CONST_BINDINGS = {
    "WORD": "AIR_WASM_WORD_BITS",
    "GUARD": "AIR_WASM_MAX_ACCESS",
    "MEM_LIMIT": "AIR_WASM_MAX_MEM_BITS",
    "INT32_MAX_M": "AIR_WASM_INT32_MAX_BITS",
}


def check_air_invariants(text: str, generated: dict[str, int]) -> None:
    check_extends(text, "AirInvariants")
    defs = tla_definitions(text)
    env = dict(generated)

    for name, anchor in AIR_CONST_BINDINGS.items():
        expr = defs.get(name)
        if expr is None:
            fail(f"AirInvariants.tla: {name} is not defined")
            continue
        if anchor not in expr:
            fail(
                f"AirInvariants.tla: {name} == {expr} does not reference the wasm.c anchor "
                f"{anchor}; hardcoded literals are not accepted"
            )
            continue
        if anchor not in generated:
            continue
        try:
            value = eval_tla(expr, env)
        except TlaEvalError as exc:
            fail(f"AirInvariants.tla: cannot evaluate {name} == {expr}: {exc}")
            continue
        if value != generated[anchor]:
            fail(
                f"AirInvariants.tla: {name} == {value} but {anchor} == {generated[anchor]}"
            )
        else:
            ok(f"AirInvariants: {name} == {anchor} == {value}")

    # Exact big-integer side conditions (TLC only has 32-bit ints, so the TLA
    # module checks the equivalent exponent relations).
    word = generated.get(AIR_CONST_BINDINGS["WORD"], 0)
    guard = generated.get(AIR_CONST_BINDINGS["GUARD"], 0)
    mem = generated.get(AIR_CONST_BINDINGS["MEM_LIMIT"], 0)
    int32 = generated.get(AIR_CONST_BINDINGS["INT32_MAX_M"], 0)
    conditions = {
        "frame fold cannot wrap": 2 ** mem + 2 ** int32 <= 2 ** word,
        "negative base misses the window": 2 ** word - 2 ** int32 >= 2 ** mem,
        "NULL guard below memory bound": 2 ** guard <= 2 ** mem,
    }
    for label, condition in conditions.items():
        if not condition:
            fail(f"AirInvariants: real-value side condition failed: {label}")
        else:
            ok(f"AirInvariants: real-value side condition holds: {label}")

    toy = defs.get("ToyWindow")
    if toy is None:
        fail("AirInvariants.tla: ToyWindow is not defined")
    else:
        try:
            toy_val = eval_tla(toy, {**env, "WORD": word, "GUARD": guard})
        except TlaEvalError as exc:
            fail(f"AirInvariants.tla: cannot evaluate ToyWindow == {toy}: {exc}")
        else:
            if toy_val != word - 2 * guard:
                fail(f"AirInvariants.tla: ToyWindow == {toy_val} != WORD - 2*GUARD")
            else:
                ok(f"AirInvariants: ToyWindow == WORD - 2*GUARD == {toy_val}")

    # Shadow-map values must cover the normal 0..8 granules and the freed
    # poison parsed from c/mem.c.
    shadow = defs.get("SHADOW_VALS")
    if shadow is None:
        fail("AirInvariants.tla: SHADOW_VALS is not defined")
    else:
        try:
            svals = eval_tla(shadow, env)
        except TlaEvalError as exc:
            fail(f"AirInvariants.tla: cannot evaluate SHADOW_VALS: {exc}")
            svals = set()
        freed = generated.get("BC_POISON_FREED")
        if freed is None:
            fail("GeneratedBindings: BC_POISON_FREED missing")
        else:
            missing = (set(range(0, guard + 1)) | {freed}) - set(svals)
            if missing:
                fail(f"AirInvariants.tla: SHADOW_VALS missing {sorted(missing)}")
            else:
                ok(f"AirInvariants: SHADOW_VALS covers 0..{guard} and BC_POISON_FREED={freed}")

    widths = defs.get("WIDTHS")
    if widths is None:
        fail("AirInvariants.tla: WIDTHS is not defined")
    else:
        try:
            wset = eval_tla(widths, env)
        except TlaEvalError as exc:
            fail(f"AirInvariants.tla: cannot evaluate WIDTHS: {exc}")
        else:
            unbound = [w for w in wset if f"AIR_WASM_WIDTH_{w}" not in widths]
            if unbound:
                fail(f"AirInvariants.tla: WIDTHS hardcodes {unbound} instead of AIR_WASM_WIDTH_*")
            elif max(wset) != guard:
                fail("AirInvariants.tla: max WIDTHS != wasm.c max access")
            else:
                ok(f"AirInvariants: WIDTHS == {sorted(wset)} from wasm.c access widths")

    for name in defs:
        if name in AIR_CONST_BINDINGS or name in {"ToyWindow", "SHADOW_VALS", "WIDTHS"}:
            continue
        if TLA_LITERAL_DEF_RE.match(f"{name} == {defs[name]}"):
            fail(f"AirInvariants.tla: unbound numeric constant {name} == {defs[name]}")


SOURCE_CHECKS = {
    "AiwnSchedWasm": check_sched_wasm,
    "AiwnSrcFull": check_src_full,
    "AiwnHeapOwnership": check_heap_ownership,
    "AirInvariants": check_air_invariants,
}


# --------------------------------------------------------------------------
# Global cross-file checks
# --------------------------------------------------------------------------

def check_header_collisions(gen) -> None:
    kernel = {
        n: v for n, v in gen.resolve_defines(KERNEL_HH).items() if n.startswith("TASKf_")
    }
    sched = {
        n: v for n, v in gen.resolve_defines(SCHED_HC).items() if n.startswith("TASKf_")
    }
    for name in sorted(set(kernel) & set(sched)):
        if kernel[name] != sched[name]:
            fail(
                f"bit collision: Src/Sched.HC {name}={sched[name]} collides with "
                f"Src/KernelA.HH {name}={kernel[name]}"
            )
    ok("KernelA.HH/Sched.HC TASKf_* bit indices are collision-free")


def check_winmgr_refs(generated: dict[str, int]) -> None:
    if not WINMGR_HC.exists():  # pragma: no cover - repo invariant
        fail(f"{WINMGR_HC.relative_to(ROOT)} missing")
        return
    refs = sorted(set(SYM_REF_RE.findall(WINMGR_HC.read_text(encoding="utf-8", errors="latin1"))))
    missing = [name for name in refs if name not in generated]
    if missing:
        fail(f"Src/WinMgr.HC references undefined flags: {', '.join(missing)}")
    else:
        ok(f"Src/WinMgr.HC: {len(refs)} referenced flag(s) resolve in GeneratedBindings")


def parse_c_defines(path: pathlib.Path) -> dict[str, int]:
    out: dict[str, int] = {}
    with path.open("rb") as f:
        for raw in f:
            line = raw.decode("latin1")
            m = C_DEFINE_RE.match(line)
            if m:
                out[m.group(1)] = int(m.group(2), 0)
    return out


def parse_c_enum_constants(path: pathlib.Path) -> dict[str, int]:
    text = path.read_text(encoding="utf-8")
    out: dict[str, int] = {}
    for m in C_ENUM_BLOCK_RE.finditer(text):
        for line in m.group(1).splitlines():
            line = re.sub(r"//.*$", "", line)
            line = re.sub(r"/\*.*?\*/", "", line).strip()
            if not line:
                continue
            im = C_ENUM_ITEM_RE.match(line)
            if im:
                name, val = im.group(1), int(im.group(2), 0)
                if name.startswith(("JOB", "TASKf_", "DOCf_", "SEMA_")):
                    out[name] = val
    return out


def check_holyc_harness(generated: dict[str, int]) -> None:
    enums = parse_c_enum_constants(MC_HOLYC_REAL)
    defines = parse_c_defines(MC_HOLYC_REAL)
    if not enums:
        fail(f"no JOB*/TASKf_*/DOCf_*/SEMA_* enum constants found in {MC_HOLYC_REAL}")
    for name, val in sorted(enums.items()):
        if name not in generated:
            fail(f"mc_holyc_real.c: {name}={val} missing from GeneratedBindings")
        elif generated[name] != val:
            fail(f"mc_holyc_real.c: {name}={val} != source {generated[name]}")
    for name in ("JIFFY_FREQ",):
        if name not in defines:
            fail(f"mc_holyc_real.c: missing #define {name}")
        elif defines[name] != generated.get(name):
            fail(f"mc_holyc_real.c: {name}={defines[name]} != source {generated.get(name)}")
        else:
            ok(f"mc_holyc_real.c: {name} matches source")


def check_model_assumptions(generated: dict[str, int]) -> None:
    """Invariants the structural TLA models assume about the C layout."""
    assumptions = {
        "CIR_CHUNK_BITS": 8,
        "CIR_CHUNK_SZ": 256,
        "CIR_HEAD": 0,
        "MEM_PAG_BITS": 12,
        "MEM_PAG_SIZE": 4096,
        "BC_SHADOW_GRANULE": 8,
        "BC_POISON_FREED": 0xFD,
    }
    for name, expected in assumptions.items():
        got = generated.get(name)
        if got != expected:
            fail(f"model assumption {name} == {expected} no longer holds (source has {got})")
    semas = {
        name: val for name, val in generated.items()
        if name.startswith("SEMA_") and name != "SEMA_SEMAS_NUM"
    }
    if semas and generated.get("SEMA_SEMAS_NUM") != max(semas.values()) + 1:
        fail(
            f"SEMA_SEMAS_NUM == {generated.get('SEMA_SEMAS_NUM')} but the highest "
            f"SEMA index is {max(semas.values())}"
        )
    if not errors:
        ok(f"structural model assumptions hold ({len(assumptions)} constants)")


# --------------------------------------------------------------------------
# Main
# --------------------------------------------------------------------------

def main() -> int:
    registry = load_registry()
    reasons = registry.get("reasons", {})
    spec_registry: dict[str, dict] = registry.get("specs", {})
    cfg_overrides: dict[str, str] = registry.get("cfg_spec", {})

    gen = load_generator()
    generated = parse_generated(GENERATED)
    fresh_text = gen.render()
    if GENERATED.exists() and GENERATED.read_text(encoding="utf-8") != fresh_text:
        fail(
            "tests/specs/GeneratedBindings.tla is stale; run "
            "python3 scripts/gen-tla-bindings.py"
        )
    elif not GENERATED.exists():
        pass
    else:
        ok(f"GeneratedBindings.tla is current ({len(generated)} source constants)")

    # TLC drops *_TTrace_*.tla artifacts next to the spec when it finds an
    # error; they are traces, not specs (verify-models.sh deletes them).
    spec_paths = [
        p for p in sorted(SPECS_DIR.glob("*.tla")) + sorted(AIR_SPECS_DIR.glob("*.tla"))
        if "_TTrace_" not in p.name
    ]
    spec_names = {p.stem for p in spec_paths}
    for path in spec_paths:
        name = path.stem
        entry = spec_registry.get(name)
        if entry is None:
            fail(
                f"{path.relative_to(ROOT)} has no binding: add a `source` entry or an "
                f"`abstract` allowlist entry to tests/specs/tla_bindings.json"
            )
            continue
        kind = entry.get("kind")
        text = path.read_text(encoding="utf-8", errors="latin1")
        if kind == "generated":
            if name != "GeneratedBindings":
                fail(f"{name}.tla: only GeneratedBindings may use kind=generated")
            continue
        if kind == "abstract":
            reason = resolve_reason(entry.get("reason", ""), reasons)
            if not reason:
                fail(f"{name}.tla is allowlisted as abstract but has no documented reason")
            else:
                ok(f"{name}: abstract-model allowlist ({reason})")
        elif kind == "source":
            check = SOURCE_CHECKS.get(name)
            if check is None:
                fail(
                    f"{name}.tla is declared source-bound but check_constants.py has no "
                    f"binding check for it (add one to SOURCE_CHECKS)"
                )
            else:
                check(text, generated)
        else:
            fail(f"{name}.tla: unknown binding kind {kind!r}")

    stale_specs = sorted(set(spec_registry) - spec_names)
    if stale_specs:
        fail(f"tla_bindings.json lists specs that no longer exist: {', '.join(stale_specs)}")

    # Every cfg file, and every constant assignment in it, needs a disposition.
    cfg_paths = sorted(SPECS_DIR.glob("*.cfg")) + sorted(AIR_SPECS_DIR.glob("*.cfg"))
    cfg_names = {p.name for p in cfg_paths}
    for cfg_path in cfg_paths:
        spec_name = cfg_overrides.get(cfg_path.name)
        if spec_name is None:
            candidate = cfg_path.with_suffix(".tla")
            spec_name = cfg_path.stem if candidate.exists() else None
        if spec_name is None or spec_name not in spec_registry:
            fail(f"{cfg_path.relative_to(ROOT)} cannot be mapped to a spec (add cfg_spec)")
            continue
        entry = spec_registry[spec_name]
        cfg_bindings = entry.get("cfg", {}).get(cfg_path.name, {})
        constants = parse_cfg(cfg_path)
        declared = declared_constants(
            (SPECS_DIR / f"{spec_name}.tla").read_text(encoding="utf-8", errors="latin1")
            if (SPECS_DIR / f"{spec_name}.tla").exists()
            else (AIR_SPECS_DIR / f"{spec_name}.tla").read_text(encoding="utf-8", errors="latin1")
        )
        extra = sorted(set(constants) - declared)
        missing = sorted(declared - set(constants))
        if extra:
            fail(f"{cfg_path.name}: assigns undeclared constant(s): {', '.join(extra)}")
        if missing:
            fail(f"{cfg_path.name}: does not assign declared constant(s): {', '.join(missing)}")
        for cname, value in sorted(constants.items()):
            binding = cfg_bindings.get(cname)
            if binding is None:
                fail(
                    f"{cfg_path.name}: constant {cname} = {show_value(value)} has no binding; "
                    f"add it to tla_bindings.json (source binding or documented model bound)"
                )
                continue
            if isinstance(binding, str):
                binding = {"reason": binding}
            reason = binding.get("reason")
            if reason is not None:
                resolved = resolve_reason(reason, reasons)
                if not resolved:
                    fail(f"{cfg_path.name}: {cname} has an empty/missing binding reason")
            if "source" in binding:
                anchor = binding["source"]
                if anchor not in generated:
                    fail(f"{cfg_path.name}: {cname} binds to unknown source constant {anchor}")
                elif value != generated[anchor]:
                    fail(
                        f"{cfg_path.name}: {cname} = {show_value(value)} != "
                        f"{anchor} = {generated[anchor]}"
                    )
                else:
                    ok(f"{cfg_path.name}: {cname} == {anchor} == {show_value(value)}")
            elif "expect" in binding:
                env: dict[str, object] = dict(generated)
                env.update(constants)
                env[cname] = value
                try:
                    result = eval_tla(binding["expect"], env)
                except TlaEvalError as exc:
                    fail(f"{cfg_path.name}: cannot check {cname}: {exc}")
                else:
                    if result is not True:
                        fail(
                            f"{cfg_path.name}: {cname} = {show_value(value)} violates "
                            f"`{binding['expect']}`"
                        )
                    else:
                        ok(f"{cfg_path.name}: {cname} satisfies `{binding['expect']}`")
            elif reason is None:
                fail(f"{cfg_path.name}: {cname} has neither a source binding nor a reason")
        for cname in sorted(set(cfg_bindings) - set(constants)):
            fail(f"{cfg_path.name}: stale binding entry for removed constant {cname}")

    stale_cfgs = sorted(
        {name for entry in spec_registry.values() for name in entry.get("cfg", {})} - cfg_names
    )
    if stale_cfgs:
        fail(f"tla_bindings.json lists cfg files that no longer exist: {', '.join(stale_cfgs)}")
    for override in cfg_overrides:
        if override not in cfg_names:
            fail(f"cfg_spec maps a missing cfg file: {override}")

    check_header_collisions(gen)
    check_winmgr_refs(generated)
    check_holyc_harness(generated)
    check_model_assumptions(generated)

    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        print(f"\n{len(errors)} binding error(s)", file=sys.stderr)
        return 1

    source_specs = sum(1 for e in spec_registry.values() if e.get("kind") == "source")
    abstract_specs = sum(1 for e in spec_registry.values() if e.get("kind") == "abstract")
    print(
        f"OK: {len(checked)} checks; {source_specs} source-bound spec(s), "
        f"{abstract_specs} abstract allowlisted spec(s), "
        f"{len(generated)} generated source constants, "
        f"{len(cfg_names)} cfg files fully classified"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
