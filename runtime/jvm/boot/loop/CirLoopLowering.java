package aiwnios.runtime;

import air.runtime.AirWordClass;
import air.runtime.AirWordClass.Type;
import java.lang.invoke.MethodHandle;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.BitSet;
import java.util.HashMap;
import java.util.List;

import static air.runtime.AirWordClass.Op.*;
import static air.runtime.AirWordClass.Type.*;

final class CirLoopLowering {
    // Positive KCAL slots and exception pseudo-calls must not overlap.
    // AIR permits 4096 functions, including up to three exception services.
    static final int ANY_BUILTIN = 4096, EXCEPTION_END = ANY_BUILTIN + 2, MODULE_SLOTS = ANY_BUILTIN - 3;
    private static final java.lang.constant.ClassDesc EXCEPTION =
            GuestExceptions.Thrown.class.describeConstable().orElseThrow();
    private static final AirWordClass.Op[] OPS = {IMM, NEG, BNOT, ZERO, ADD, SUB, MUL, SDIV, SMOD, AND, OR,
            XOR, SHL, SAR, EQ, NE, SLT, SLE, SGT, SGE};

    private record Pending(List<AirWordClass.Value> code, AirWordClass.Exit exit, int value, long label) {}

    // CIR's raw_type nibble matches Src/KernelA.HH. Narrow values use
    // Java long for computation; memory and variable boundaries have a width.
    private static final int WORD = 7, PTR = 9;

    private static int width(int raw) {
        return raw >= 1 && raw <= 6 ? 1 << ((raw - 1) / 2) : 8;
    }

    private static boolean unsigned(int raw) {
        return (raw >= 2 && raw <= 8 && (raw & 1) == 0) || raw == PTR;
    }

    private static int localRaw(long id) {
        return (int) (-id & 15);
    }

    private record Operand(int value, int var, int symbol, int memory, Type type, int raw, int baseRaw,
            int spill, long token, Operand chainRight, boolean beforeEquality) {
        Operand(int value, int var, int symbol, int memory, Type type, int raw, int baseRaw, int spill,
                long token, Operand chainRight) {
            this(value, var, symbol, memory, type, raw, baseRaw, spill, token, chainRight, false);
        }

        Operand(int value, int var, int symbol, int memory, Type type, int raw, int baseRaw, int spill,
                long token) {
            this(value, var, symbol, memory, type, raw, baseRaw, spill, token, null);
        }

        Operand(int value, int var, int symbol, int memory, Type type, int raw, int baseRaw, int spill) {
            this(value, var, symbol, memory, type, raw, baseRaw, spill, 0);
        }

        Operand(int value, int var, int symbol, int memory, Type type, int raw, int baseRaw) {
            this(value, var, symbol, memory, type, raw, baseRaw, -1);
        }

        Operand(int value, int var, int symbol) {
            this(value, var, symbol, 0, I64, WORD, WORD);
        }

        Operand(int value, Type type, int raw) {
            this(value, -1, -1, 0, type, raw, raw);
        }

        Operand(int value, int var, int symbol, int memory, Type type, int raw) {
            this(value, var, symbol, memory, type, raw, raw);
        }
    }

    private static int narrow(ArrayList<AirWordClass.Value> out, int v, int raw) {
        int bytes = width(raw);
        return bytes == 8 ? v : add(out, unsigned(raw) ? ZEXT : SEXT, v, 0, bytes);
    }

    private static AirWordClass.Op integerOp(AirWordClass.Op op, int left, int right) {
        if (op == SAR && unsigned(left))
            return SHR;
        if (!unsigned(left) && !unsigned(right))
            return op;
        return switch (op) {
            case SDIV -> UDIV;
            case SMOD -> UMOD;
            case SLT -> ULT;
            case SLE -> ULE;
            case SGT -> UGT;
            case SGE -> UGE;
            default -> op;
        };
    }

    private static int add(ArrayList<AirWordClass.Value> out, AirWordClass.Op op, int a, int b, long imm) {
        int i = out.size();
        out.add(new AirWordClass.Value(op, a, b, imm));
        return i;
    }

    private static int bits(ArrayList<AirWordClass.Value> out, Operand v) {
        return v.spill() < 0 ? v.value() : add(out, VGET, 0, 0, v.spill());
    }

    private static int load(ArrayList<AirWordClass.Value> out, Operand v) {
        if (v.symbol() >= 0) {
            if (v.token() == 0)
                throw new UnsupportedOperationException("Function has no managed code capability");
            return add(out, IMM, 0, 0, v.token());
        }
        if (v.memory() != 0)
            return add(out, v.type() == F64 ? FLOAD : LOAD, bits(out, v), 0,
                    v.memory() | (v.type() == I64 && v.memory() < 8 && !unsigned(v.raw()) ? 16 : 0));
        if (v.var() < 0)
            return bits(out, v);
        int word = add(out, VGET, 0, 0, v.var());
        return v.raw() == v.baseRaw() ? word : narrow(out, word, v.raw());
    }

    private static void store(ArrayList<AirWordClass.Value> out, Operand target, int value) {
        if (target.memory() != 0) {
            add(out, target.type() == F64 ? FSTORE : STORE, bits(out, target), value, target.memory());
        } else {
            if (width(target.raw()) < width(target.baseRaw())) {
                // A shrinking HolyC lvalue view modifies only its low bytes.
                long low = (1L << (8 * width(target.raw()))) - 1;
                int old = add(out, VGET, 0, 0, target.var());
                int keep = add(out, AND, old, add(out, IMM, 0, 0, ~low), 0);
                value = add(out, OR, keep, add(out, AND, value, add(out, IMM, 0, 0, low), 0), 0);
            }
            add(out, VSET, narrow(out, value, target.baseRaw()), 0, target.var());
        }
    }

    private static int truth(ArrayList<AirWordClass.Value> out, Operand operand) {
        int value = load(out, operand);
        return operand.type() == F64 ? add(out, FNE, value, add(out, FIMM, 0, 0, 0), 0)
                                     : add(out, NE, value, add(out, IMM, 0, 0, 0), 0);
    }

    private static ArrayDeque<Operand> spillStack(
            ArrayList<AirWordClass.Value> out, ArrayDeque<Operand> expr, ArrayList<Type> slots) {
        var retained = new ArrayDeque<Operand>();
        for (var item : expr) {
            if (item.value() >= 0 && item.spill() < 0) {
                int slot = slots.size();
                slots.add(item.memory() != 0 ? I64 : item.type());
                add(out, VSET, item.value(), 0, slot);
                Operand middle = item.chainRight();
                if (middle != null) {
                    int saved = slots.size();
                    slots.add(middle.type());
                    add(out, VSET, load(out, middle), 0, saved);
                    middle = new Operand(-1, -1, -1, 0, middle.type(), middle.raw(), middle.raw(), saved);
                }
                retained.addLast(new Operand(-1, item.var(), item.symbol(), item.memory(), item.type(),
                        item.raw(), item.baseRaw(), slot, item.token(), middle, item.beforeEquality()));
            } else
                retained.addLast(item);
        }
        return retained;
    }

    private record Logical(long end, long label, AirWordClass.Exit branch) {}

    private record ShortResult(int slot, long label) {}

    private static int convert(
            ArrayList<AirWordClass.Value> out, int v, Type from, int sourceRaw, Type to, int destRaw) {
        if (from == to)
            return v;
        var op = to == F64 ? (unsigned(sourceRaw) ? U2F : I2F) : (unsigned(destRaw) ? F2U : F2I);
        return add(out, op, v, 0, 0);
    }

    // Match air_fmod_inline in c/backend/block_lower.inc: truncate the
    // quotient to a signed word, then subtract. JVM drem rounds differently
    // for e.g. 1.0 % 0.1. Each operand has already been evaluated once.
    private static int floatRemainder(ArrayList<AirWordClass.Value> out, int a, int b) {
        int quotient = add(out, FDIV, a, b, 0);
        int whole = add(out, F2I, quotient, 0, 0);
        int factor = add(out, I2F, whole, 0, 0);
        return add(out, FSUB, a, add(out, FMUL, factor, b, 0), 0);
    }

    private static AirWordClass.Op floatOp(AirWordClass.Op op) {
        return switch (op) {
            case ADD -> FADD;
            case SUB -> FSUB;
            case MUL -> FMUL;
            case SDIV -> FDIV;
            case EQ -> FEQ;
            case NE -> FNE;
            case SLT -> FLT;
            case SLE -> FLE;
            case SGT -> FGT;
            case SGE -> FGE;
            default -> throw new UnsupportedOperationException("Unsupported F64 CIR operator: " + op);
        };
    }

    private static int reinterpret(ArrayList<AirWordClass.Value> code, List<AirWordClass.Call> calls,
            SourceOperands operands, int value, Type to) throws Throwable {
        int result = add(code, CALL, 0, 0, calls.size());
        calls.add(new AirWordClass.Call(operands.reinterpretSlot(to), List.of(value)));
        return result;
    }

    interface SourceOperands {
        default void relocatedGlobal(AirWordClass.Value address) {
        }

        default int missingCaseSlot(Type result) throws Throwable {
            throw new UnsupportedOperationException("Read of potentially uninitialized HolyC local");
        }

        default int reinterpretSlot(Type to) throws Throwable {
            throw new UnsupportedOperationException("No bit reinterpretation in this compiler session");
        }

        default int atomicRmwSlot() throws Throwable {
            throw new UnsupportedOperationException(
                    "Atomic lock RMW is unavailable in this compiler session");
        }

        default long codeToken(int slot) {
            return 0;
        }

        default int directSlot(int slot) {
            return slot;
        }

        default int indirectSlot(List<Type> arguments, Type result) throws Throwable {
            throw new UnsupportedOperationException(
                    "Managed indirect calls are unavailable in this compiler session");
        }

        default int variadicSlot(int callee, List<Type> fixed, List<Type> extras, Type result)
                throws Throwable {
            throw new UnsupportedOperationException(
                    "Managed variadic calls are unavailable in this compiler session");
        }

        default long stringLiteral(long source, long bytes) {
            throw new UnsupportedOperationException("This compiler session has no literal storage");
        }
    }
    private static final SourceOperands NO_SOURCE_OPERANDS = new SourceOperands() {};

    static AirWordClass.Function lower(String name, int argc, List<Long> variables, long cc, long count,
            MethodHandle opCode, MethodHandle node, MethodHandle control, MethodHandle detail)
            throws Throwable {
        return lower(name, argc, variables, java.util.Collections.nCopies(variables.size(), I64), I64, cc,
                count, opCode, node, control, detail, false, 0, NO_SOURCE_OPERANDS);
    }

    static AirWordClass.Function lower(String name, int argc, List<Long> variables, List<Type> types,
            Type returnType, long cc, long count, MethodHandle opCode, MethodHandle node,
            MethodHandle control, MethodHandle detail, int frameBytes) throws Throwable {
        return lower(name, argc, variables, types, returnType, cc, count, opCode, node, control, detail, true,
                frameBytes, NO_SOURCE_OPERANDS);
    }

    static AirWordClass.Function lower(String name, int argc, List<Long> variables, List<Type> types,
            Type returnType, long cc, long count, MethodHandle opCode, MethodHandle node,
            MethodHandle control, MethodHandle detail, int frameBytes, SourceOperands operands)
            throws Throwable {
        return lower(name, argc, variables, types, returnType, cc, count, opCode, node, control, detail, true,
                frameBytes, operands);
    }

    private static AirWordClass.Function lower(String name, int argc, List<Long> variables, List<Type> types,
            Type returnType, long cc, long count, MethodHandle opCode, MethodHandle node,
            MethodHandle control, MethodHandle detail, boolean typedAbi, int frameBytes,
            SourceOperands operands) throws Throwable {
        if (frameBytes < 0 || frameBytes > 65536)
            throw new IllegalArgumentException("Invalid live HolyC frame size: " + frameBytes);
        var ops = new HashMap<Long, AirWordClass.Op>();
        for (int i = 0; i < OPS.length; i++)
            ops.put((long) opCode.invokeExact((long) i), OPS[i]);
        // The legacy prompt adapter still publishes ()J and reports RT_I64.
        // Never silently truncate floating expressions passed through it.
        if (typedAbi) {
            ops.put((long) control.invokeExact(15L), FIMM);
            ops.put((long) control.invokeExact(16L), I2F);
            ops.put((long) control.invokeExact(17L), F2I);
        }
        long label = (long) control.invokeExact(0L), jump = (long) control.invokeExact(1L),
             branch = (long) control.invokeExact(2L), ret = (long) control.invokeExact(3L),
             base = (long) control.invokeExact(4L), set = (long) control.invokeExact(5L),
             deref = (long) control.invokeExact(6L), call = (long) control.invokeExact(7L),
             addressOf = (long) control.invokeExact(18L), cast = (long) control.invokeExact(19L),
             logicalAnd = (long) control.invokeExact(20L), logicalOr = (long) control.invokeExact(21L),
             logicalXor = (long) control.invokeExact(22L), stringLiteral = (long) control.invokeExact(24L),
             boundedSwitch = (long) control.invokeExact(34L),
             unboundedSwitch = (long) control.invokeExact(35L), subCall = (long) control.invokeExact(36L),
             subRet = (long) control.invokeExact(37L);
        var compound = new HashMap<Long, AirWordClass.Op>();
        compound.put((long) control.invokeExact(8L), ADD);
        compound.put((long) control.invokeExact(9L), SUB);
        compound.put((long) control.invokeExact(10L), MUL);
        compound.put((long) control.invokeExact(23L), SDIV);
        compound.put((long) control.invokeExact(25L), AND);
        compound.put((long) control.invokeExact(26L), OR);
        compound.put((long) control.invokeExact(27L), XOR);
        compound.put((long) control.invokeExact(28L), SHL);
        compound.put((long) control.invokeExact(29L), SAR);
        compound.put((long) control.invokeExact(30L), SMOD);
        var update = new HashMap<Long, AirWordClass.Op>();
        update.put((long) control.invokeExact(11L), ADD);
        update.put((long) control.invokeExact(12L), ADD);
        update.put((long) control.invokeExact(13L), SUB);
        update.put((long) control.invokeExact(14L), SUB);
        long postInc = (long) control.invokeExact(12L), postDec = (long) control.invokeExact(14L);
        long toBool = (long) control.invokeExact(31L), comma = (long) control.invokeExact(32L),
             vargs = (long) control.invokeExact(33L);
        // The linear CIR still references the real roots. A statement call
        // has effects but, unlike an expression, no consumer of its result.
        var used = new java.util.HashSet<Long>();
        var beginnings = new HashMap<Long, Long>();
        var shortStarts = new HashMap<Long, Logical>();
        var shortResults = new HashMap<Long, ShortResult>();
        // If a scalar has an addressable field or a direct call takes its address, all uses must
        // share one checked guest frame cell, also on paths before the call.
        // Do not turn virtual locals into escaping return values.
        // The original parser gives records a frame offset, not a scalar
        // variable id. Carry their addresses only through field/subscript
        // arithmetic into a dereference or call. Only a fresh local pointer
        // can hold an alias; never let the address escape through a store or return.
        var recordBases = new java.util.HashSet<Long>();
        var memoryLocals = new HashMap<Long, Integer>();
        var recordAddresses = new java.util.HashSet<Long>();
        var localNodes = new HashMap<Long, Integer>();
        var firstPointerUse = new long[variables.size()];
        var borrowed = new BitSet();
        var addresses = new HashMap<Long, Integer>();
        var safeUses = new java.util.HashSet<Long>();
        var cells = new HashMap<Integer, Integer>();
        var continuations = new HashMap<Long, List<Long>>();
        var resumeLabels = new HashMap<Long, Long>();
        var returnSlots = new HashMap<Long, Integer>();
        long nextLogicalLabel = -1;
        for (long i = 1; i <= count; i++) {
            used.add((long) detail.invokeExact(cc, i, 1L));
            used.add((long) detail.invokeExact(cc, i, 2L));
            long opcode = (long) node.invokeExact(cc, i, 0L);
            long id = (long) detail.invokeExact(cc, i, 0L);
            // PrsDoWhile appends HC_C_GOTO_IF after the expression with no
            // arg link. Its test is still consumed from the postfix stack.
            if (opcode == branch && i > 1)
                used.add((long) detail.invokeExact(cc, i - 1, 0L));
            if (opcode == subCall) {
                long entry = (long) node.invokeExact(cc, i, 1L);
                long continuation = nextLogicalLabel--;
                continuations.computeIfAbsent(entry, ignored -> new ArrayList<>()).add(continuation);
                resumeLabels.put(i, continuation);
            }
            if (opcode == base) {
                long local = (long) detail.invokeExact(cc, i, 3L);
                int index = variables.indexOf(local);
                if (local != 0 && index >= 0) {
                    localNodes.put(id, index);
                    if (borrowed.get(index))
                        recordAddresses.add(id);
                    if (firstPointerUse[index] == 0)
                        firstPointerUse[index] = (long) detail.invokeExact(cc, i, 12L) == PTR ? id : -1;
                }
                if (local == 0) {
                    long size = (long) detail.invokeExact(cc, i, 16L);
                    if (size > 0) {
                        long offset = (long) node.invokeExact(cc, i, 1L);
                        if (offset < -frameBytes || offset > -size)
                            throw new UnsupportedOperationException("Record outside live HolyC frame");
                        recordBases.add(id);
                    } else {
                        int bytes = Math.toIntExact((long) detail.invokeExact(cc, i, 18L));
                        if (bytes != 0) {
                            long offset = (long) node.invokeExact(cc, i, 1L);
                            if (offset < -frameBytes || offset > -bytes)
                                throw new UnsupportedOperationException("Scalar outside live HolyC frame");
                            memoryLocals.put(id, bytes);
                        }
                    }
                }
            }
            long arity = (long) detail.invokeExact(cc, i, 31L), start = i, rhs = i;
            if (arity < 0 || arity > (opcode == vargs && typedAbi ? 127 : 17))
                throw new UnsupportedOperationException("Unsupported CIR operand count");
            for (long j = 0; j < arity; j++) {
                long operand = (long) detail.invokeExact(cc, i, 32 + j);
                used.add(operand);
                if (addresses.containsKey(operand) || recordAddresses.contains(operand)) {
                    if (opcode == set && j == 0 && recordAddresses.contains(operand)) {
                        // Allow T t,*p=&t. A previous use could observe the alias
                        // through a loop backedge, so only accept initialization.
                        // Track both p's future reads and the value of (p=&t).
                        long target = (long) detail.invokeExact(cc, i, 33L);
                        Integer index = localNodes.get(target);
                        if (index == null || firstPointerUse[index] != target)
                            throw new UnsupportedOperationException("A local address cannot escape its frame");
                        borrowed.set(index);
                        recordAddresses.add(id);
                    } else if (opcode == call || opcode == deref) {
                        safeUses.add(operand);
                    } else if (opcode == comma) {
                        // CIR visits the RHS first. The left comma value is
                        // discarded; the right stays a frame address and its
                        // eventual consumer must be checked too.
                        safeUses.add(operand);
                        if (j == 0)
                            recordAddresses.add(id);
                    } else if (ops.get(opcode) == ADD
                            && (recordAddresses.contains(operand)
                                    || (long) detail.invokeExact(cc, i, 17L) != 0
                                    || (long) detail.invokeExact(cc, i, 9L) != 0)) {
                        // At offset zero views such as word.u8[i] carry
                        // ic_dim, not a separate CIR_ADDR_FIELD offset.
                        // Keep tracking the derived address to its consumer.
                        safeUses.add(operand);
                        recordAddresses.add(id);
                    } else {
                        throw new UnsupportedOperationException("A local address cannot escape its frame");
                    }
                }
                if (opcode == addressOf && memoryLocals.containsKey(operand))
                    recordAddresses.add(id);
                if (recordBases.contains(operand)) {
                    if (opcode != addressOf)
                        throw new UnsupportedOperationException("Local records require a field or address");
                    recordAddresses.add(id);
                }
                if (opcode == addressOf && localNodes.containsKey(operand))
                    addresses.put(id, localNodes.get(operand));
                long operandStart = beginnings.getOrDefault(operand, i);
                start = Math.min(start, operandStart);
                if (j == 0)
                    rhs = operandStart; // CIR walks subtrees newest first.
            }
            if (opcode == logicalAnd || opcode == logicalOr) {
                if (arity != 2 || start >= rhs || rhs >= i
                        || shortStarts.put(rhs,
                                   new Logical(i, nextLogicalLabel--,
                                           opcode == logicalAnd ? AirWordClass.Exit.JZ
                                                                : AirWordClass.Exit.JNZ))
                                != null)
                    throw new UnsupportedOperationException("Invalid short-circuit CIR operand range");
            }
            beginnings.put(id, start);
        }
        int aggregateBytes = frameBytes;
        for (var entry : addresses.entrySet()) {
            if (!safeUses.contains(entry.getKey()))
                throw new UnsupportedOperationException(
                        "Address of a virtual local must be consumed by a call or field access");
            cells.computeIfAbsent(entry.getValue(), ignored -> cells.size() * Long.BYTES);
        }
        frameBytes += cells.size() * Long.BYTES;
        if (frameBytes > 65536)
            throw new UnsupportedOperationException("Addressable locals exceed the live frame budget");
        var slots = new ArrayList<>(types);
        for (long entry : continuations.keySet()) {
            returnSlots.put(entry, slots.size());
            slots.add(I64);
        }
        var labels = new HashMap<Long, Integer>();
        var logicalMerges = new HashMap<Integer, Integer>();
        var handlers = new HashMap<Long, Long>();
        var excluded = new BitSet();
        int returnStart = -1;
        var expr = new ArrayDeque<Operand>();
        var pending = new ArrayList<Pending>();
        var switchMisses = new BitSet();
        var values = new ArrayList<AirWordClass.Value>();
        var calls = new ArrayList<AirWordClass.Call>();
        var extraWords = new HashMap<Operand, List<Operand>>();
        // Copy user arguments into their mutable virtual variables.
        for (int i = 0; i < argc; i++) {
            int arg = add(values, ARG, 0, 0, i);
            int raw = localRaw(variables.get(i));
            if (cells.containsKey(i)) {
                int addr = add(values, FRAME_ADDR, frameBytes, 0, cells.get(i));
                store(values, new Operand(addr, -1, -1, width(raw), types.get(i), raw), arg);
            } else
                add(values, VSET, narrow(values, arg, raw), 0, i);
        }
        for (long i = 1; i <= count; i++) {
            long op = (long) node.invokeExact(cc, i, 0L);
            long bits = (long) node.invokeExact(cc, i, 1L);
            int raw = (int) (long) detail.invokeExact(cc, i, 12L);
            var shortStart = shortStarts.get(i);
            if (shortStart != null) {
                if (expr.isEmpty())
                    throw new UnsupportedOperationException("Missing short-circuit left operand");
                int test = truth(values, expr.pop());
                int phi = slots.size();
                slots.add(I64);
                add(values, VSET, test, 0, phi);
                shortResults.put(shortStart.end, new ShortResult(phi, shortStart.label));
                expr = spillStack(values, expr, slots);
                pending.add(new Pending(values, shortStart.branch, test, shortStart.label));
                values = new ArrayList<>();
            }
            if (op == logicalAnd || op == logicalOr) {
                var result = shortResults.remove(i);
                if (result == null || expr.isEmpty())
                    throw new UnsupportedOperationException("Missing short-circuit right operand");
                // RHS is executed only along the fallthrough of the test.
                add(values, VSET, truth(values, expr.pop()), 0, result.slot);
                pending.add(new Pending(values, AirWordClass.Exit.JUMP, 0, result.label));
                if (labels.put(result.label, pending.size()) != null)
                    throw new IllegalArgumentException("Duplicate synthetic short-circuit label");
                logicalMerges.put(pending.size(), result.slot);
                values = new ArrayList<>();
                expr.push(new Operand(-1, -1, -1, 0, I64, WORD, WORD, result.slot));
            } else if (op == comma) {
                if (expr.size() < 2)
                    throw new UnsupportedOperationException("Missing CIR comma operand");
                var right = expr.pop();
                expr.pop();
                // Both operand subtrees have already run in source order.
                // Native IC_COMMA discards the left value, and the right
                // becomes an rvalue even when it came from an lvalue.
                expr.push(new Operand(load(values, right), right.type(), raw));
            } else if (op == toBool) {
                if (expr.isEmpty())
                    throw new UnsupportedOperationException("Missing CIR boolean operand");
                expr.push(new Operand(truth(values, expr.pop()), I64, raw));
            } else if (op == logicalXor) {
                var right = expr.pop();
                var left = expr.pop();
                int a = truth(values, left), b = truth(values, right);
                expr.push(new Operand(add(values, XOR, a, b, 0), I64, WORD));
            } else if (op == label) {
                if (!values.isEmpty())
                    pending.add(new Pending(values, AirWordClass.Exit.JUMP, 0, bits));
                if (labels.put(bits, pending.size()) != null)
                    throw new IllegalArgumentException("duplicate CIR label");
                values = new ArrayList<>();
                expr.clear();
                long kind = (long) detail.invokeExact(cc, i, 10L);
                if (kind == 1)
                    handlers.put(bits, (long) detail.invokeExact(cc, i, 11L));
                if (kind == 2) {
                    add(values, CALL, 0, 0, calls.size());
                    calls.add(new AirWordClass.Call(EXCEPTION_END, List.of()));
                }
                if (kind == 3) {
                    if (returnStart >= 0)
                        throw new IllegalArgumentException("Unfinished HolyC return");
                    returnStart = pending.size();
                }
            } else if (op == subCall) {
                // start:/end: switch groups share a prologue. A call
                // records its own resume label before entering that group.
                long resume = resumeLabels.get(i);
                add(values, VSET, add(values, IMM, 0, 0, resume), 0, returnSlots.get(bits));
                pending.add(new Pending(values, AirWordClass.Exit.JUMP, 0, bits));
                labels.put(resume, pending.size());
                values = new ArrayList<>();
                expr.clear();
            } else if (op == subRet) {
                var resumes = continuations.get(bits);
                if (resumes == null)
                    throw new UnsupportedOperationException("Missing switch group caller");
                for (int j = 0; j < resumes.size() - 1; j++) {
                    int id = add(values, VGET, 0, 0, returnSlots.get(bits));
                    int match = add(values, EQ, id, add(values, IMM, 0, 0, resumes.get(j)), 0);
                    pending.add(new Pending(values, AirWordClass.Exit.JNZ, match, resumes.get(j)));
                    values = new ArrayList<>();
                }
                pending.add(new Pending(values, AirWordClass.Exit.JUMP, 0, resumes.getLast()));
                values = new ArrayList<>();
                expr.clear();
            } else if (op == boundedSwitch || op == unboundedSwitch) {
                long n = (long) detail.invokeExact(cc, i, 20L),
                     fallback = (long) detail.invokeExact(cc, i, 21L);
                if (expr.isEmpty() || n < 0 || n > 1024 || fallback == 0)
                    throw new UnsupportedOperationException("Invalid HolyC switch range table");
                // Evaluate the selector once. Unsigned subtraction tests an
                // inclusive signed range even across zero or at I64_MIN.
                var item = expr.pop();
                int key = convert(values, load(values, item), item.type(), item.raw(), I64, WORD);
                int slot = slots.size();
                slots.add(I64);
                add(values, VSET, key, 0, slot);
                for (long j = 0; j < n; j++) {
                    long lo = (long) detail.invokeExact(cc, i, 50 + 3 * j);
                    long hi = (long) detail.invokeExact(cc, i, 51 + 3 * j);
                    long dest = (long) detail.invokeExact(cc, i, 52 + 3 * j);
                    if (lo > hi || dest == 0)
                        throw new UnsupportedOperationException("Invalid HolyC case range");
                    int value = add(values, VGET, 0, 0, slot), low = add(values, IMM, 0, 0, lo);
                    int match = lo == hi ? add(values, EQ, value, low, 0)
                                         : add(values, ULE, add(values, SUB, value, low, 0),
                                                   add(values, IMM, 0, 0, hi - lo), 0);
                    pending.add(new Pending(values, AirWordClass.Exit.JNZ, match, dest));
                    values = new ArrayList<>();
                }
                if (values.isEmpty())
                    switchMisses.set(pending.size());
                pending.add(new Pending(values, AirWordClass.Exit.JUMP, 0, fallback));
                values = new ArrayList<>();
                expr.clear();
            } else if (op == jump || op == branch || op == ret) {
                int value = 0;
                if (op != jump) {
                    if (expr.isEmpty())
                        throw new UnsupportedOperationException("Missing CIR control operand");
                    var item = expr.pop();
                    value = load(values, item);
                    if (op == branch && item.type() == F64)
                        value = add(values, FNE, value, add(values, FIMM, 0, 0, 0), 0);
                    if (op == ret)
                        value = convert(values, value, item.type(), item.raw(), returnType, raw);
                }
                var exit = op == jump  ? AirWordClass.Exit.JUMP
                        : op == branch ? AirWordClass.Exit.JNZ
                                       : AirWordClass.Exit.RET;
                pending.add(new Pending(values, exit, value, bits));
                if (op == ret && returnStart >= 0) {
                    excluded.set(returnStart, pending.size());
                    returnStart = -1;
                }
                values = new ArrayList<>();
                expr.clear();
            } else if (op == stringLiteral && op >= 0) {
                long address = (long) detail.invokeExact(cc, i, 14L),
                     length = (long) detail.invokeExact(cc, i, 15L);
                expr.push(new Operand(
                        add(values, IMM, 0, 0, operands.stringLiteral(address, length)), I64, PTR));
            } else if (op == base) {
                long local = (long) detail.invokeExact(cc, i, 3L);
                int var = variables.indexOf(local);
                int stored = memoryLocals.getOrDefault((long) detail.invokeExact(cc, i, 0L), 0);
                if (stored != 0) {
                    var type = (long) detail.invokeExact(cc, i, 8L) != 0 ? F64 : I64;
                    int addr = add(values, FRAME_ADDR, frameBytes, 0, frameBytes + bits);
                    expr.push(new Operand(addr, -1, -1, stored, type, raw));
                } else if (local == 0 && aggregateBytes > 0 && bits >= -aggregateBytes && bits < 0
                        && ((long) detail.invokeExact(cc, i, 9L) != 0
                                || recordBases.contains((long) detail.invokeExact(cc, i, 0L)))) {
                    expr.push(new Operand(add(values, FRAME_ADDR, frameBytes, 0, frameBytes + bits), -1, -1));
                } else {
                    if (local == 0 || var < 0 || (long) detail.invokeExact(cc, i, 4L) == 0)
                        throw new UnsupportedOperationException(
                                "Unsupported frame-backed CIR local: " + local + "/" + bits);
                    if (cells.containsKey(var)) {
                        int addr = add(values, FRAME_ADDR, frameBytes, 0, cells.get(var));
                        expr.push(new Operand(
                                addr, -1, -1, width(localRaw(local)), types.get(var), localRaw(local)));
                    } else
                        expr.push(new Operand(-1, var, -1, 0, types.get(var), localRaw(local)));
                }
            } else if (op == addressOf) {
                var operand = expr.pop();
                if (operand.symbol() >= 0) {
                    expr.push(new Operand(load(values, operand), I64, PTR));
                } else if (operand.memory() != 0) {
                    expr.push(new Operand(operand.value(), -1, -1, 0, I64, PTR, PTR, operand.spill()));
                } else if (operand.value() >= 0 && values.get(operand.value()).op() == FRAME_ADDR) {
                    expr.push(operand);
                } else
                    throw new UnsupportedOperationException("Unsupported address of a virtual local");
            } else if (op == deref) {
                if ((long) detail.invokeExact(cc, i, 19L) != 0) {
                    var fn = expr.pop();
                    if (fn.type() != I64)
                        throw new UnsupportedOperationException("Invalid guest function pointer");
                    expr.push(new Operand(load(values, fn), I64, PTR));
                    continue;
                }
                int width = Math.toIntExact((long) detail.invokeExact(cc, i, 7L));
                if (width == 0)
                    throw new UnsupportedOperationException("Unsupported CIR memory shape");
                var address = expr.pop();
                if (address.type() != I64)
                    throw new UnsupportedOperationException("Non-integer pointer");
                Type cell = (long) detail.invokeExact(cc, i, 8L) != 0 ? F64 : I64;
                expr.push(new Operand(load(values, address), -1, -1, width, cell, raw));
            } else if (op == cast) {
                var operand = expr.pop();
                boolean castFloat = (long) detail.invokeExact(cc, i, 8L) != 0;
                boolean castWord = (long) detail.invokeExact(cc, i, 13L) != 0;
                // A same-width memory view is a typed load/store at the
                // original address, including argv[i](F64) in HolyC varargs.
                if (operand.memory() == 8 && (castFloat || castWord && width(raw) == 8)) {
                    expr.push(new Operand(operand.value(), -1, -1, 8, castFloat ? F64 : I64, raw,
                            operand.baseRaw(), operand.spill()));
                    continue;
                }
                if ((castFloat || castWord && width(raw) == 8) && operand.type() != (castFloat ? F64 : I64)
                        && operand.symbol() < 0 && operand.memory() == 0 && width(operand.raw()) == 8) {
                    if (operand.value() >= 0 && operand.var() < 0 && operand.spill() < 0) {
                        var constant = values.get(operand.value());
                        if (constant.op() == (castFloat ? IMM : FIMM)) {
                            int reinterpreted = add(values, castFloat ? FIMM : IMM, 0, 0, constant.imm());
                            expr.push(new Operand(reinterpreted, castFloat ? F64 : I64, raw));
                            continue;
                        }
                    }
                    var to = castFloat ? F64 : I64;
                    int srcVal = (operand.var() >= 0 || operand.spill() >= 0) ? load(values, operand)
                                                                              : operand.value();
                    int bitsView = reinterpret(values, calls, operands, srcVal, to);
                    expr.push(new Operand(bitsView, to, raw));
                    continue;
                }
                if (operand.type() == F64 || !castWord)
                    throw new UnsupportedOperationException(
                            "Unsupported non-constant floating-point raw view");
                if (operand.symbol() >= 0) {
                    if (width(raw) != 8)
                        throw new UnsupportedOperationException("Managed code tokens need a full word");
                    expr.push(new Operand(load(values, operand), I64, raw));
                    continue;
                }
                if (operand.var() >= 0 && width(raw) > width(operand.baseRaw()))
                    throw new UnsupportedOperationException(
                            "Wider views of virtual locals require a native frame slot");
                if (operand.var() >= 0 && width(raw) != width(operand.baseRaw())
                        && java.nio.ByteOrder.nativeOrder() != java.nio.ByteOrder.LITTLE_ENDIAN)
                    throw new UnsupportedOperationException(
                            "Narrow virtual-local casts require little-endian host layout");
                int memory = operand.memory() == 0 ? 0 : width(raw);
                expr.push(new Operand(operand.value(), operand.var(), -1, memory, I64, raw, operand.baseRaw(),
                        operand.spill()));
            } else if (op == set || compound.containsKey(op)) {
                if (expr.size() < 2)
                    throw new UnsupportedOperationException("Missing CIR assignment operand");
                var source = expr.pop();
                int value = load(values, source);
                var target = expr.pop();
                int variable = target.var();
                if (variable < 0 && target.memory() == 0)
                    throw new UnsupportedOperationException("CIR assignment needs a virtual variable");
                boolean locked = (long) detail.invokeExact(cc, i, 23L) != 0;
                if (locked && target.memory() != 0 && target.type() == I64 && source.type() == I64) {
                    int rmwOp = 5;
                    if (op != set) {
                        var mathOp = compound.get(op);
                        rmwOp = switch (mathOp) {
                            case ADD -> 0;
                            case SUB -> 1;
                            case AND -> 2;
                            case OR -> 3;
                            case XOR -> 4;
                            default -> -1;
                        };
                    }
                    if (rmwOp >= 0) {
                        int loadMode =
                                target.memory() | (target.memory() < 8 && !unsigned(target.raw()) ? 16 : 0);
                        int addrVal = bits(values, target);
                        int modeVal = add(values, IMM, 0, 0, loadMode);
                        int opVal = add(values, IMM, 0, 0, rmwOp);
                        int res = add(values, CALL, 0, 0, calls.size());
                        calls.add(new AirWordClass.Call(
                                operands.atomicRmwSlot(), List.of(addrVal, modeVal, opVal, value)));
                        if (used.contains((long) detail.invokeExact(cc, i, 0L)))
                            expr.push(new Operand(res, target.type(), target.raw()));
                        continue;
                    }
                }
                Type valueType = source.type();
                if (op != set) {
                    var mathOp = compound.get(op);
                    int old = load(values, target);
                    if (target.type() == F64 || valueType == F64) {
                        old = convert(values, old, target.type(), target.raw(), F64, 0);
                        value = convert(values, value, valueType, source.raw(), F64, 0);
                        valueType = F64;
                        value = mathOp == SMOD ? floatRemainder(values, old, value)
                                               : add(values, floatOp(mathOp), old, value, 0);
                    } else
                        value = add(values, integerOp(mathOp, target.raw(), source.raw()), old, value, 0);
                }
                value = convert(values, value, valueType, source.raw(), target.type(), target.raw());
                store(values, target, value);
                // Keep the expression value only when a parent consumes this CIR
                // node. A standalone assignment must not leave a stack entry.
                if (used.contains((long) detail.invokeExact(cc, i, 0L)))
                    expr.push(new Operand(value, target.type(), target.raw()));
            } else if (update.containsKey(op)) {
                // CIR already records the byte stride after pointer casts. In
                // particular, *dst(I32 *)++ updates the original U8 * by four.
                if (expr.isEmpty() || bits <= 0 || bits > Integer.MAX_VALUE)
                    throw new UnsupportedOperationException(
                            "Unsupported CIR increment/decrement stride: " + bits);
                var target = expr.pop();
                if (target.var() < 0 && target.memory() == 0)
                    throw new UnsupportedOperationException("CIR update needs an lvalue");
                if (target.type() == F64 && bits != 1)
                    throw new UnsupportedOperationException("Invalid floating-point update stride");
                boolean locked = (long) detail.invokeExact(cc, i, 23L) != 0;
                var mathOp = update.get(op);
                if (locked && target.memory() != 0 && target.type() == I64) {
                    int loadMode =
                            target.memory() | (target.memory() < 8 && !unsigned(target.raw()) ? 16 : 0);
                    if (op == postInc || op == postDec)
                        loadMode |= 32;
                    int addrVal = bits(values, target);
                    int modeVal = add(values, IMM, 0, 0, loadMode);
                    int opVal = add(values, IMM, 0, 0, mathOp == ADD ? 0 : 1);
                    int stepVal = add(values, IMM, 0, 0, bits);
                    int res = add(values, CALL, 0, 0, calls.size());
                    calls.add(new AirWordClass.Call(
                            operands.atomicRmwSlot(), List.of(addrVal, modeVal, opVal, stepVal)));
                    if (used.contains((long) detail.invokeExact(cc, i, 0L)))
                        expr.push(new Operand(res, target.type(), target.raw()));
                    continue;
                }
                int old = load(values, target);
                int step = target.type() == F64 ? add(values, FIMM, 0, 0, Double.doubleToRawLongBits(1.0))
                                                : add(values, IMM, 0, 0, bits);
                int updated = add(values, target.type() == F64 ? floatOp(mathOp) : mathOp, old, step, 0);
                store(values, target, updated);
                if (used.contains((long) detail.invokeExact(cc, i, 0L)))
                    expr.push(new Operand(
                            op == postInc || op == postDec ? old : updated, target.type(), target.raw()));
            } else if (op == vargs && vargs >= 0) {
                int n = Math.toIntExact((long) detail.invokeExact(cc, i, 6L));
                // Only this live-call adapter flattens the tail into JVM
                // parameters (two descriptor slots per long/double).
                if (!typedAbi || n < 0 || n > 127 || expr.size() < n)
                    throw new UnsupportedOperationException("Unsupported HolyC variadic argument count");
                var extra = new Operand[n];
                for (int j = n - 1; j >= 0; j--)
                    extra[j] = expr.pop();
                var marker = new Operand(-1, -1, -1, 0, I64, WORD, WORD, -1, i + 1);
                extraWords.put(marker, List.of(extra));
                expr.push(marker);
            } else if (op == call) {
                int n = Math.toIntExact((long) detail.invokeExact(cc, i, 6L));
                if (n < 0 || n > 16 || expr.size() < n + 1)
                    throw new UnsupportedOperationException("Unsupported CIR call arity");
                Operand[] args = new Operand[n];
                for (int j = n - 1; j >= 0; j--)
                    args[j] = expr.pop();
                var callee = expr.pop();
                int target = callee.symbol();
                var resultType = (long) detail.invokeExact(cc, i, 8L) != 0 ? F64 : I64;
                if (!typedAbi && (resultType == F64 || target < 0))
                    throw new UnsupportedOperationException(
                            "The legacy prompt does not publish this call ABI");
                var inputs = new ArrayList<Integer>();
                if (target < 0) {
                    if (callee.type() != I64)
                        throw new UnsupportedOperationException("Invalid guest indirect target");
                    target = operands.indirectSlot(
                            java.util.Arrays.stream(args).map(Operand::type).toList(), resultType);
                    inputs.add(load(values, callee));
                }
                var extras = n == 0 ? null : extraWords.remove(args[n - 1]);
                if (extras != null) {
                    if (callee.symbol() < 0 || n < 2 || n - 2 + extras.size() > 127)
                        throw new UnsupportedOperationException(
                                "Unsupported indirect or oversized variadic call");
                    var fixed = java.util.Arrays.asList(args).subList(0, n - 2);
                    target = operands.variadicSlot(target, fixed.stream().map(Operand::type).toList(),
                            extras.stream().map(Operand::type).toList(), resultType);
                    for (var arg : fixed)
                        inputs.add(load(values, arg));
                    for (var arg : extras)
                        inputs.add(load(values, arg));
                } else {
                    if (callee.symbol() >= 0)
                        target = operands.directSlot(target);
                    for (Operand arg : args)
                        inputs.add(load(values, arg));
                }
                int result = add(values, CALL, 0, 0, calls.size());
                if (target < ANY_BUILTIN && used.contains((long) detail.invokeExact(cc, i, 0L)))
                    expr.push(new Operand(result, resultType, raw));
                calls.add(new AirWordClass.Call(target, inputs));
            } else {
                AirWordClass.Op air = ops.get(op);
                if (air == null)
                    throw new UnsupportedOperationException("Unsupported word CIR opcode: " + op);
                int a = 0, b = 0, previous = -1;
                Operand middle = null;
                boolean beforeEquality = false;
                Type resultType = I64;
                switch (air) {
                    case IMM -> {
                        long meta = (long) detail.invokeExact(cc, i, 6L);
                        if (meta
                                == 0x474C4F42L) { // JVM_GLOBAL_LITERAL: preserve the relocation, not just its bits.
                            int id = add(values, IMM, 0, 0, bits);
                            operands.relocatedGlobal(values.get(id));
                            expr.push(new Operand(id, I64, raw));
                            continue;
                        }
                        if (meta == 0x4B43414CL) { // HolyC KCAL: this is a bound function reference.
                            if (bits == 0 || bits > MODULE_SLOTS || bits < -2)
                                throw new IllegalArgumentException("Invalid function slot");
                            int target = bits > 0 ? (int) bits - 1 : ANY_BUILTIN - (int) bits - 1;
                            expr.push(new Operand(
                                    -1, -1, target, 0, I64, PTR, PTR, -1, operands.codeToken(target)));
                            continue;
                        }
                    }
                    case FIMM -> resultType = F64;
                    case I2F, F2I -> {
                        var v = expr.pop();
                        expr.push(new Operand(convert(values, load(values, v), v.type(), v.raw(),
                                                      air == I2F ? F64 : I64, raw),
                                air == I2F ? F64 : I64, raw));
                        continue;
                    }
                    case NEG, BNOT, ZERO -> {
                        var v = expr.pop();
                        a = load(values, v);
                        if (v.type() == F64) {
                            if (air == NEG) {
                                air = FNEG;
                                resultType = F64;
                            } else if (air == ZERO) {
                                air = FEQ;
                                b = add(values, FIMM, 0, 0, 0);
                            } else
                                throw new UnsupportedOperationException("Unsupported F64 unary operator");
                        }
                    }
                    default -> {
                        var r = expr.pop();
                        var l = expr.pop();
                        boolean relation = CirWordLowering.relational(air);
                        boolean equality = air == EQ || air == NE;
                        beforeEquality = (relation || equality) && (long) detail.invokeExact(cc, i, 22L) != 0;
                        if ((relation || equality && l.beforeEquality()) && l.chainRight() != null) {
                            previous = load(values, l);
                            l = l.chainRight();
                        }
                        a = load(values, l);
                        b = load(values, r);
                        // HolyC a<b<c compares adjacent pairs and combines the
                        // results eagerly. Capture b once, before conversion, so
                        // a call or load is never repeated or rounded too early.
                        if (relation || beforeEquality)
                            middle = new Operand(b, r.type(), r.raw());
                        if (l.type() == F64 || r.type() == F64) {
                            // HolyC bitwise operations use the raw operand words,
                            // even for doubles. Only reinterpret; never F2I here.
                            if (air == AND || air == OR || air == XOR || air == SHL || air == SAR
                                    || air == SHR) {
                                if (l.type() == F64)
                                    a = reinterpret(values, calls, operands, a, I64);
                                if (r.type() == F64)
                                    b = reinterpret(values, calls, operands, b, I64);
                                int v = add(values, integerOp(air, l.raw(), r.raw()), a, b, 0);
                                if ((long) detail.invokeExact(cc, i, 8L) != 0) {
                                    v = reinterpret(values, calls, operands, v, F64);
                                    resultType = F64;
                                }
                                expr.push(new Operand(v, resultType, raw));
                                continue;
                            }
                            a = convert(values, a, l.type(), l.raw(), F64, 0);
                            b = convert(values, b, r.type(), r.raw(), F64, 0);
                            if (air == SMOD) {
                                expr.push(new Operand(floatRemainder(values, a, b), F64, raw));
                                continue;
                            }
                            air = floatOp(air);
                            if (air == FADD || air == FSUB || air == FMUL || air == FDIV)
                                resultType = F64;
                        } else
                            air = integerOp(air, l.raw(), r.raw());
                    }
                }
                int value = add(values, air, a, b, bits);
                if (previous >= 0)
                    value = add(values, AND, previous, value, 0);
                expr.push(new Operand(value, -1, -1, 0, resultType, raw, raw, -1, 0, middle, beforeEquality));
            }
        }
        if (!values.isEmpty() || returnStart >= 0 || !shortResults.isEmpty())
            throw new UnsupportedOperationException("unterminated CIR block");
        var blocks = new ArrayList<AirWordClass.Block>();
        for (int i = 0; i < pending.size(); i++) {
            Pending p = pending.get(i);
            int target = 0;
            if (p.exit() != AirWordClass.Exit.RET) {
                Integer t = labels.get(p.label());
                if (t == null)
                    throw new IllegalArgumentException("unknown CIR label");
                target = t;
            }
            blocks.add(new AirWordClass.Block(p.code(), p.exit(), p.value(), target, i + 1));
        }
        var ranges = new ArrayList<AirWordClass.ExceptionRegion>();
        for (var e : handlers.entrySet()) {
            int begin = labels.get(e.getKey()), landing = labels.get(e.getValue());
            // Original HolyC executes SysUntry before the return expression,
            // so exceptions in it bypass this function's handlers, not callers'.
            for (int start = excluded.nextClearBit(begin); start < landing;) {
                int stop = excluded.nextSetBit(start);
                if (stop < 0 || stop > landing)
                    stop = landing;
                ranges.add(new AirWordClass.ExceptionRegion(start, stop, landing, EXCEPTION));
                start = excluded.nextClearBit(stop);
            }
        }
        forwardLogicalBranches(blocks, logicalMerges);
        for (;;) {
            try {
                verifyAndPrune(blocks, slots.size(), ranges);
                break;
            } catch (Unassigned ex) {
                if (!ranges.isEmpty())
                    throw ex;
                int miss = switchMisses.nextSetBit(0);
                while (miss >= 0 && !alwaysUndefined(blocks, miss, ex.slot))
                    miss = switchMisses.nextSetBit(miss + 1);
                if (miss < 0)
                    throw ex;
                // Only this unmatched tag is invalid. Matched cases retain
                // their original code, and an unknown tag fails at runtime.
                switchMisses.clear(miss);
                int target = operands.missingCaseSlot(returnType);
                var fail = new AirWordClass.Value(CALL, 0, 0, calls.size());
                calls.add(new AirWordClass.Call(target, List.of()));
                blocks.set(miss, new AirWordClass.Block(List.of(fail), AirWordClass.Exit.RET, 0, 0, 0));
            }
        }
        return new AirWordClass.Function(
                name, argc, slots.size(), blocks, calls, returnType, types.subList(0, argc), slots, ranges);
    }

    /** A logical merge that only branches on its own boolean result does
     * not need to merge the control paths first. Preserve definite assignment
     * in e.g. if (skip || !(p = find())) ... else use(p). */
    private static void forwardLogicalBranches(
            ArrayList<AirWordClass.Block> blocks, HashMap<Integer, Integer> logicalMerges) {
        for (var merge : logicalMerges.entrySet()) {
            int join = merge.getKey(), slot = merge.getValue();
            if (join >= blocks.size())
                continue;
            var test = blocks.get(join);
            if (test.exit() != AirWordClass.Exit.JZ && test.exit() != AirWordClass.Exit.JNZ)
                continue;
            var code = test.code();
            if (code.isEmpty() || code.getFirst().op() != VGET || code.getFirst().imm() != slot
                    || test.value() != code.size() - 1)
                continue;
            int k = 1;
            for (; k < code.size(); k++)
                if (code.get(k).op() != ZERO || code.get(k).a() != k - 1)
                    break;
            if (k != code.size())
                continue;
            boolean targetOnTrue = (test.exit() == AirWordClass.Exit.JNZ) == ((k & 1) != 0);
            int yes = targetOnTrue ? test.target() : test.other(),
                no = targetOnTrue ? test.other() : test.target();
            if (yes == join || no == join)
                continue;
            for (int i = 0; i < blocks.size(); i++) {
                var pred = blocks.get(i);
                if (pred.code().isEmpty())
                    continue;
                var assign = pred.code().getLast();
                if (assign.op() != VSET || assign.imm() != slot)
                    continue;
                if (pred.exit() == AirWordClass.Exit.JUMP && pred.target() == join) {
                    blocks.set(i,
                            new AirWordClass.Block(pred.code(), AirWordClass.Exit.JNZ, assign.a(), yes, no));
                } else if ((pred.exit() == AirWordClass.Exit.JZ || pred.exit() == AirWordClass.Exit.JNZ)
                        && pred.value() == assign.a() && (pred.target() == join || pred.other() == join)) {
                    boolean nonzero = pred.exit() == AirWordClass.Exit.JNZ;
                    int target = pred.target() == join ? (nonzero ? yes : no) : pred.target();
                    int other = pred.other() == join ? (nonzero ? no : yes) : pred.other();
                    blocks.set(
                            i, new AirWordClass.Block(pred.code(), pred.exit(), pred.value(), target, other));
                }
            }
        }
    }

    /** Rare slow path for a rejected read. Follow just the paths on which
     * the suspect local is STILL unset. After its first VSET a path can no
     * longer demonstrate an uninitialized read. This preserves facts such
     * as first==true at a loop head, or enabled==false at a branch join.
     * Unknown calls/loads never produce constants, unknown tests keep both
     * successors, and disagreeing incoming values widen to unknown (null).
     * Do not speculate about exception flow or build unbounded facts. */
    private static boolean guardedReads(List<AirWordClass.Block> blocks, int variables, int suspect) {
        if ((long) blocks.size() * variables > 1_000_000)
            return false;
        Long[][] in = new Long[blocks.size()][];
        var work = new ArrayDeque<Integer>();
        in[0] = new Long[variables];
        work.push(0);
    nextBlock:
        while (!work.isEmpty()) {
            int id = work.pop();
            var out = in[id].clone();
            var block = blocks.get(id);
            var vals = new Long[block.code().size()];
            for (int i = 0; i < vals.length; i++) {
                var v = block.code().get(i);
                if (v.op() == VSET) {
                    if (v.imm() == suspect)
                        continue nextBlock;
                    out[(int) v.imm()] = vals[v.a()];
                } else if (v.op() == VGET) {
                    if (v.imm() == suspect)
                        return false;
                    vals[i] = out[(int) v.imm()];
                } else if (v.op() == IMM)
                    vals[i] = v.imm();
                else if (v.op() == COPY)
                    vals[i] = vals[v.a()];
                else if (v.op() == ZERO && vals[v.a()] != null)
                    vals[i] = vals[v.a()] == 0 ? 1L : 0L;
                else if ((v.op() == SEXT || v.op() == ZEXT) && vals[v.a()] != null) {
                    int shift = 64 - 8 * (int) v.imm();
                    long high = vals[v.a()] << shift;
                    vals[i] = v.op() == SEXT ? high >> shift : high >>> shift;
                } else
                    switch (v.op()) {
                        case EQ, NE, SLT, SLE, SGT, SGE, ULT, ULE, UGT, UGE, AND, OR, XOR -> {
                            Long a = vals[v.a()], b = vals[v.b()];
                            if (v.op() == AND && (Long.valueOf(0).equals(a) || Long.valueOf(0).equals(b)))
                                vals[i] = 0L;
                            else if (a != null && b != null)
                                vals[i] = switch (v.op()) {
                                    case EQ -> a.equals(b) ? 1L : 0L;
                                    case NE -> !a.equals(b) ? 1L : 0L;
                                    case SLT -> a < b ? 1L : 0L;
                                    case SLE -> a <= b ? 1L : 0L;
                                    case SGT -> a > b ? 1L : 0L;
                                    case SGE -> a >= b ? 1L : 0L;
                                    case ULT -> Long.compareUnsigned(a, b) < 0 ? 1L : 0L;
                                    case ULE -> Long.compareUnsigned(a, b) <= 0 ? 1L : 0L;
                                    case UGT -> Long.compareUnsigned(a, b) > 0 ? 1L : 0L;
                                    case UGE -> Long.compareUnsigned(a, b) >= 0 ? 1L : 0L;
                                    case AND -> a & b;
                                    case OR -> a | b;
                                    case XOR -> a ^ b;
                                    default -> throw new AssertionError();
                                };
                        }
                        default -> {
                        }
                    }
            }
            if (block.exit() == AirWordClass.Exit.RET)
                continue;
            if (block.exit() == AirWordClass.Exit.JUMP)
                joinConstants(block.target(), out, in, work);
            else {
                Long test = vals[block.value()];
                boolean taken = test != null && ((test == 0) == (block.exit() == AirWordClass.Exit.JZ));
                if (test == null || taken)
                    joinConstants(block.target(), out, in, work);
                if (test == null || !taken)
                    joinConstants(block.other(), out, in, work);
            }
        }
        return true;
    }

    private static void joinConstants(int target, Long[] state, Long[][] in, ArrayDeque<Integer> work) {
        if (in[target] == null) {
            in[target] = state.clone();
            work.push(target);
            return;
        }
        boolean changed = false;
        for (int i = 0; i < state.length; i++)
            if (in[target][i] != null && !in[target][i].equals(state[i])) {
                in[target][i] = null;
                changed = true;
            }
        if (changed)
            work.push(target);
    }

    private static final class Unassigned extends UnsupportedOperationException {
        final int slot;

        Unassigned(int slot) {
            super("Read of potentially uninitialized HolyC local");
            this.slot = slot;
        }
    }

    /** A tag-dispatch switch can omit default if all valid cases assign a
     * variable. Only trap the miss if (1) no path to this edge could already
     * hold a value, including any loop backedge, and (2) following the miss
     * unconditionally reads the unset slot before observable work. Unknown
     * control flow remains a compile error. */
    private static boolean alwaysUndefined(List<AirWordClass.Block> blocks, int miss, int slot) {
        for (int i = 0; i < blocks.size(); i++) {
            var b = blocks.get(i);
            if (i <= miss) {
                for (var v : b.code())
                    if (v.op() == VSET && v.imm() == slot)
                        return false;
            } else if (b.exit() != AirWordClass.Exit.RET
                    && (b.target() <= miss || b.exit() != AirWordClass.Exit.JUMP && b.other() <= miss))
                return false;
        }
        for (int i = miss; i < blocks.size();) {
            var b = blocks.get(i);
            for (var v : b.code())
                switch (v.op()) {
                    case VGET -> {
                        if (v.imm() == slot)
                            return true;
                    }
                    case VSET -> {
                        if (v.imm() == slot)
                            return false;
                    }
                    case IMM, FIMM, COPY -> {
                    }
                    default -> {
                        return false;
                    }
                }
            if (b.exit() != AirWordClass.Exit.JUMP || b.target() <= i)
                return false;
            i = b.target();
        }
        return false;
    }

    /** A local must have been set along every reachable path before its read.
     * AIR variables start at zero but an uninitialized HolyC local doesn't. */
    private static void verifyAndPrune(
            List<AirWordClass.Block> blocks, int variables, List<AirWordClass.ExceptionRegion> ranges) {
        if (blocks.isEmpty())
            throw new IllegalArgumentException("Empty CIR control flow");
        var in = new BitSet[blocks.size()];
        var work = new ArrayDeque<Integer>();
        in[0] = new BitSet(variables);
        work.push(0);
        while (!work.isEmpty()) {
            int id = work.pop();
            var out = (BitSet) in[id].clone();
            var block = blocks.get(id);
            // Only a call can throw the declared guest exception type. At
            // each call use locals assigned before the potentially taken edge.
            int landing = -1, span = Integer.MAX_VALUE;
            for (var r : ranges)
                if (r.first() <= id && id < r.end() && r.end() - r.first() < span) {
                    landing = r.target();
                    span = r.end() - r.first();
                }
            for (var v : block.code()) {
                if (v.op() == CALL && landing >= 0)
                    join(landing, out, in, work);
                if (v.op() == VSET)
                    out.set(Math.toIntExact(v.imm()));
            }
            switch (block.exit()) {
                case RET -> {
                }
                case JUMP -> join(block.target(), out, in, work);
                case JZ, JNZ -> {
                    join(block.target(), out, in, work);
                    join(block.other(), out, in, work);
                }
            }
        }
        var guarded = new BitSet(variables);
        for (int i = 0; i < blocks.size(); i++)
            if (in[i] != null) {
                var set = (BitSet) in[i].clone();
                for (var v : blocks.get(i).code()) {
                    if (v.op() == VSET)
                        set.set(Math.toIntExact(v.imm()));
                    if (v.op() == VGET && !set.get(Math.toIntExact(v.imm())) && !guarded.get((int) v.imm())) {
                        if (!ranges.isEmpty() || !guardedReads(blocks, variables, (int) v.imm()))
                            throw new Unassigned((int) v.imm());
                        guarded.set((int) v.imm());
                    }
                }
            }
        // PrsIf emits a jump over the else arm even when the then arm
        // returned. Its unused label can legally mark the end of the body.
        // Discard unreachable code before AIR validates *all* emitted edges.
        // join() above has already rejected every reachable invalid target.
        int live = 0;
        for (var state : in)
            if (state != null)
                live++;
        if (live == blocks.size())
            return;
        int[] index = new int[blocks.size() + 1]; // includes the half-open end
        for (int i = 0; i < blocks.size(); i++)
            index[i + 1] = index[i] + (in[i] == null ? 0 : 1);
        for (int i = 0; i < blocks.size(); i++)
            if (in[i] != null) {
                var b = blocks.get(i);
                boolean conditional = b.exit() == AirWordClass.Exit.JZ || b.exit() == AirWordClass.Exit.JNZ;
                blocks.set(index[i],
                        new AirWordClass.Block(b.code(), b.exit(), b.value(),
                                b.exit() == AirWordClass.Exit.RET ? 0 : index[b.target()],
                                conditional ? index[b.other()] : 0));
            }
        blocks.subList(live, blocks.size()).clear();
        // Preserve inner-first dispatch also when trimming makes two
        // nested intervals equal. A handler with no live throwing edge
        // need not be emitted unless normal control flow reaches it.
        ranges.sort(java.util.Comparator.comparingInt(r -> r.end() - r.first()));
        ranges.removeIf(r -> index[r.first()] == index[r.end()] || in[r.target()] == null);
        ranges.replaceAll(r
                -> new AirWordClass.ExceptionRegion(
                        index[r.first()], index[r.end()], index[r.target()], r.type()));
    }

    private static void join(int next, BitSet out, BitSet[] in, ArrayDeque<Integer> work) {
        if (next < 0 || next >= in.length)
            throw new IllegalArgumentException("Reachable fallthrough without return");
        var updated = (BitSet) out.clone();
        if (in[next] != null)
            updated.and(in[next]);
        if (!updated.equals(in[next])) {
            in[next] = updated;
            work.push(next);
        }
    }
}
