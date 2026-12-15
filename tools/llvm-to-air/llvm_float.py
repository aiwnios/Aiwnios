"""x86-64 Linux SysV scalar LLVM floating-point lowering for the AIR bridge.

The integer AIR API handles f32/f64 as one bit-pattern value, and f80 as a
(lo64, hi16) tuple. The caller must allocate two vslots for a cross-block f80
and gather both halves of all PHIs before assigning any PHI destination.
"""
import re
import struct

FLOAT_OPS = frozenset({"fadd", "fsub", "fmul", "fdiv", "fneg", "fcmp",
                       "fpext", "fptrunc", "sitofp", "uitofp", "fptosi", "fptoui"})
FLOAT_TYPES = {"float": "f32", "double": "f64", "x86_fp80": "f80"}
SIZES = {"float": 4, "double": 8, "x86_fp80": 16}
PREDICATES = ("false", "oeq", "ogt", "oge", "olt", "ole", "one", "ord",
              "uno", "ueq", "ugt", "uge", "ult", "ule", "une", "true")
UNHANDLED = object()


def typename(value):
    return str(value.type)


def is_f80(value):
    return typename(value) == "x86_fp80"


def is_float(value):
    return typename(value) in FLOAT_TYPES


def constant(operand):
    """Parse printed LLVM constants without converting f80 through host f64."""
    if hasattr(operand,"float_bits"):
        bits=operand.float_bits
        if is_f80(operand):return bits & ((1<<64)-1),bits>>64
        return bits
    ty, raw = str(operand).split()
    if ty == "x86_fp80":
        if not re.fullmatch(r"0xK[\da-fA-F]{20}", raw):
            raise NotImplementedError(f"LLVM extended float constant: {raw}")
        bits = int(raw[3:], 16)
        return bits & ((1 << 64) - 1), bits >> 64
    if ty == "double" and raw.startswith("0x"):
        return int(raw[2:], 16)
    if ty == "float" and raw.startswith("0x"):
        # LLVM hex f32 literals use the equivalent f64 representation. Use
        # direct field conversion for NaNs to preserve their sign/payload.
        bits = int(raw[2:], 16)
        exp, frac = (bits >> 52) & 2047, bits & ((1 << 52) - 1)
        if exp == 2047:
            if frac & ((1 << 29) - 1):
                raise NotImplementedError(f"non-representable LLVM float NaN: {raw}")
            return ((bits >> 63) << 31) | 0x7f800000 | (frac >> 29)
        raw = struct.unpack("<d", struct.pack("<Q", bits))[0]
    else:
        raw = float(raw)
    fmt, bits = ("f", "I") if ty == "float" else ("d", "Q")
    return struct.unpack("<" + bits, struct.pack("<" + fmt, raw))[0]


class FloatLowering:
    """Bounded helper for the Lower API.

    Integration: call instruction(i, value, f80_value) before integer
    dispatch. UNHANDLED means keep ordinary lowering, None means a handled
    void instruction, tuple means extended result; int means scalar result.
    The two value callbacks must handle constants and the relevant slot/load
    implementation. Supply call(name, positional integer AIR values), an
    optional callback, to support alternate Lower call table layouts.
    """
    def __init__(self, lower, call=None):
        self.lower = lower
        self.emit = lower.emit
        self.imm = lower.imm
        self.call = call or self._call

    def _call(self, name, args):
        l = self.lower
        first = len(l.callargs)
        l.callargs.extend(args)
        k = len(l.calls)
        l.calls.append((first, len(args), 0))
        return self.emit("call", l.symbol(name), aux=k)

    def alloc(self):
        l = self.lower
        l.frame = (l.frame + 16 + 15) & -16
        return self.emit("frame_addr", imm=-l.frame)

    def load(self, addr):
        hi = self.emit("add", addr, self.imm(8))
        return self.emit("load", addr, aux=8), self.emit("load", hi, aux=2)

    def store(self, addr, pair):
        self.emit("store", addr, pair[0], aux=8)
        hi = self.emit("add", addr, self.imm(8))
        self.emit("store", hi, pair[1], aux=2)

    def temp(self, pair):
        addr = self.alloc()
        self.store(addr, pair)
        return addr

    def output(self, name, args):
        dst = self.alloc()
        self.call(name, [dst, *args])
        return self.load(dst)

    def instruction(self, ins, value, f80_value):
        op = ins.opcode
        ops = list(ins.operands)
        ty = typename(ins)

        def as_arg(o):
            return self.temp(f80_value(o)) if is_f80(o) else value(o)

        if op == "load" and is_f80(ins):
            if re.search(r"\bload (?:atomic|volatile)\b", str(ins)):
                raise NotImplementedError("atomic/volatile f80 load")
            return self.load(value(ops[0]))
        if op == "store" and is_f80(ops[0]):
            if re.search(r"\bstore (?:atomic|volatile)\b", str(ins)):
                raise NotImplementedError("atomic/volatile f80 store")
            self.store(value(ops[1]), f80_value(ops[0]))
            return None
        if op in {"freeze", "select"} and is_f80(ins):
            if op == "freeze":
                return f80_value(ops[0])
            c, (a, b), (d, e) = value(ops[0]), f80_value(ops[1]), f80_value(ops[2])
            return self.emit("select", c, a, d), self.emit("select", c, b, e)
        if op in FLOAT_OPS:
            if ty not in FLOAT_TYPES and not is_float(ops[0]):
                raise NotImplementedError(f"LLVM FP operation/type: {op} {ty}")
            if op == "fneg":
                if is_f80(ins):
                    lo, hi = f80_value(ops[0])
                    return lo, self.emit("xor", hi, self.imm(1 << 15))
                sign = 31 if ty == "float" else 63
                return self.emit("xor", value(ops[0]), self.imm(1 << sign))
            if op in {"fadd", "fsub", "fmul", "fdiv"}:
                if ty == "float":
                    a,b=(self.emit("bitcast_i2f",value(o),ty="f32") for o in ops)
                    return self.emit("bitcast_f2i",self.emit(op,a,b,ty="f32"))
                args = [self.imm(("fadd", "fsub", "fmul", "fdiv").index(op)),
                        as_arg(ops[0]), as_arg(ops[1])]
                name = f"c2air_{FLOAT_TYPES[ty]}_bin"
                return self.output(name, args) if is_f80(ins) else self.call(name, args)
            if op == "fcmp":
                m = re.search(r"\bfcmp\s+(?:(?:fast|nnan|ninf|nsz|arcp|contract|afn|reassoc)\s+)*(\w+)", str(ins))
                if not m or m[1] not in PREDICATES:
                    raise NotImplementedError(f"LLVM FP predicate: {ins}")
                return self.call(f"c2air_{FLOAT_TYPES[typename(ops[0])]}_cmp",
                                 [self.imm(PREDICATES.index(m[1])), as_arg(ops[0]), as_arg(ops[1])])
            if op in {"fptrunc", "fpext"}:
                src, dst = FLOAT_TYPES[typename(ops[0])], FLOAT_TYPES[ty]
                if dst == "f80":
                    return self.output(f"c2air_f80_from_{src}", [as_arg(ops[0])])
                return self.call(f"c2air_{src}_to_{dst}", [as_arg(ops[0])])
            if op in {"sitofp", "uitofp"}:
                n = _int_bits(typename(ops[0]))
                v = value(ops[0])
                v = self.lower.signed(v, n) if op == "sitofp" else self.lower.norm(v, n)
                name = f"c2air_{FLOAT_TYPES[ty]}_from_{'s' if op == 'sitofp' else 'u'}64"
                return self.output(name, [v]) if is_f80(ins) else self.call(name, [v])
            if op in {"fptosi", "fptoui"}:
                name = f"c2air_{FLOAT_TYPES[typename(ops[0])]}_to_{'s' if op == 'fptosi' else 'u'}64"
                return self.lower.norm(self.call(name, [as_arg(ops[0])]), _int_bits(ty))
        if op == "call":
            dest, args = ops[-1], ops[:-1]
            name = dest.name
            sig = ty, tuple(map(typename, args))
            if name in {"strtold", "strtof", "strtod", "ldexpl", "fprintf"} and (
                    is_float(ins) or any(map(is_float, args))):
                if dest.value_kind.name != "function" or not self.lower.m.get_function(name).is_declaration:
                    raise NotImplementedError(f"FP libc shim requires an external declaration: {name}")
            if name == "llvm.fabs.f64" and sig == ("double", ("double",)):
                return self.emit("and", value(args[0]), self.imm((1 << 63)-1))
            if name == "llvm.fabs.f32" and sig == ("float", ("float",)):
                return self.emit("and", value(args[0]), self.imm((1 << 31)-1))
            if name == "llvm.fmuladd.f80" and sig == ("x86_fp80", ("x86_fp80",) * 3):
                return self.output("c2air_f80_muladd", [as_arg(o) for o in args])
            if name == "ldexpl" and sig == ("x86_fp80", ("x86_fp80", "i32")):
                return self.output("c2air_f80_ldexpl", [as_arg(o) for o in args])
            if name in {"strtold", "strtof", "strtod"} and sig == (
                    {"strtold": "x86_fp80", "strtof": "float", "strtod": "double"}[name],
                    ("ptr", "ptr")):
                values = [value(o) for o in args]
                helper = f"c2air_{FLOAT_TYPES[ty]}_{name}"
                return self.output(helper, values) if is_f80(ins) else self.call(helper, values)
            if name == "fprintf" and sig == ("i32", ("ptr", "ptr", "i32", "i32", "i32",
                                                       "double", "i32", "double")):
                fmt = r'c"# %d idents, %d lines, %u bytes\0A# %0.3f s, %u lines/s, %0.1f MB/s\0A\00"'
                if args[1].value_kind.name != "global_variable" or fmt not in str(args[1]):
                    raise NotImplementedError("FP fprintf shim requires TinyCC stats format")
                return self.call("c2air_fprintf_iiudud", [value(o) for o in args])
            if is_float(ins) or any(map(is_float, args)):
                raise NotImplementedError(f"unmodeled scalar FP call ABI: {name or 'indirect'} {sig}")
        return UNHANDLED


def _int_bits(ty):
    if ty in {"i1", "i8", "i16", "i32", "i64"}:
        return int(ty[1:])
    raise NotImplementedError(f"unsupported FP conversion integer type: {ty}")
