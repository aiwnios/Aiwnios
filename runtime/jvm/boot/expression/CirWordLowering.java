package aiwnios.runtime;

import air.runtime.AirWordClass;
import java.lang.invoke.MethodHandle;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;

import static air.runtime.AirWordClass.Op.*;

/** The signed-word subset of HolyC's ordered CIR, lowered to AIR and never
 * directly to bytecode. The bytecode emitter has no HolyC knowledge. */
final class CirWordLowering {
    private static final AirWordClass.Op[] OPS = {IMM, NEG, BNOT, ZERO, ADD, SUB, MUL, SDIV, SMOD, AND, OR,
            XOR, SHL, SAR, EQ, NE, SLT, SLE, SGT, SGE};

    static boolean relational(AirWordClass.Op op) {
        return op == SLT || op == SLE || op == SGT || op == SGE;
    }

    static List<AirWordClass.Block> expression(long cc, long count, MethodHandle opCode, MethodHandle node)
            throws Throwable {
        long[] ops = new long[OPS.length];
        for (int i = 0; i < ops.length; i++)
            ops[i] = (long) opCode.invokeExact((long) i);
        var values = new ArrayList<AirWordClass.Value>();
        var expr = new ArrayDeque<Integer>();
        for (long i = 1; i <= count; i++) {
            long op = (long) node.invokeExact(cc, i, 0L);
            AirWordClass.Op air = null;
            for (int q = 0; q < ops.length; q++)
                if (ops[q] == op) {
                    air = OPS[q];
                    break;
                }
            if (air == null)
                throw new UnsupportedOperationException("Unsupported word CIR opcode: " + op);
            int a = 0, b = 0;
            long imm = 0;
            switch (air) {
                case IMM -> imm = (long) node.invokeExact(cc, i, 1L);
                case NEG, BNOT, ZERO -> a = expr.pop();
                default -> {
                    b = expr.pop();
                    a = expr.pop();
                    if (relational(air) && relational(values.get(a).op()))
                        throw new UnsupportedOperationException(
                                "Chained HolyC comparisons need CIR chain lowering");
                }
            }
            expr.push(values.size());
            values.add(new AirWordClass.Value(air, a, b, imm));
        }
        if (expr.size() != 1)
            throw new IllegalArgumentException("Expected a complete scalar CIR expression");
        return List.of(new AirWordClass.Block(values, AirWordClass.Exit.RET, expr.pop(), 0, 0));
    }
}
