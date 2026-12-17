package aiwnios.runtime;

import java.io.IOException;
import java.lang.classfile.*;
import java.lang.classfile.attribute.CodeAttribute;
import java.lang.classfile.instruction.*;
import java.util.*;

/** Human-readable JVM bytecode disassembler for HolyC Uf() using the JDK 24 ClassFile API. */
public final class JvmDisassembler {
    private JvmDisassembler() {
    }

    public static String disassemble(byte[] classBytes, String methodName) {
        if (classBytes == null || classBytes.length == 0) {
            return "; jvm: no bytecode available for '" + methodName + "'\n";
        }
        ClassModel cm = ClassFile.of().parse(classBytes);
        for (MethodModel mm : cm.methods()) {
            if (!mm.methodName().stringValue().equals(methodName))
                continue;
            return formatMethod(cm.thisClass().asInternalName(), mm);
        }
        return "; jvm: method '" + methodName + "' not found in " + cm.thisClass().asInternalName() + "\n";
    }

    public static String disassembleResource(
            ClassLoader loader, String internalClassName, String methodName) {
        String resource = internalClassName.replace('.', '/') + ".class";
        try (var stream = loader.getResourceAsStream(resource)) {
            if (stream == null) {
                return "; jvm: class resource not found: " + resource + "\n";
            }
            return disassemble(stream.readAllBytes(), methodName);
        } catch (IOException ex) {
            return "; jvm: failed to read " + resource + ": " + ex.getMessage() + "\n";
        }
    }

    private static String formatMethod(String owner, MethodModel mm) {
        StringBuilder sb = new StringBuilder(1024);
        String name = mm.methodName().stringValue();
        String desc = mm.methodType().stringValue();
        var codeOpt = mm.code();
        if (codeOpt.isEmpty()) {
            sb.append("; jvm: ").append(owner).append('.').append(name).append(desc).append(
                    " (no Code attribute)\n");
            return sb.toString();
        }
        CodeModel code = codeOpt.get();
        sb.append("; jvm: ").append(owner).append('.').append(name).append(desc);
        if (code instanceof CodeAttribute ca) {
            sb.append(" (max_stack=")
                    .append(ca.maxStack())
                    .append(", max_locals=")
                    .append(ca.maxLocals())
                    .append(", code=")
                    .append(ca.codeLength())
                    .append(" bytes)");
        }
        sb.append('\n');

        Map<Label, String> labels = new IdentityHashMap<>();
        int nextLabel = 0;
        for (CodeElement el : code) {
            if (el instanceof LabelTarget lt) {
                labels.putIfAbsent(lt.label(), "L" + (nextLabel++));
            }
        }
        int pc = 0;
        for (CodeElement el : code) {
            if (el instanceof LabelTarget lt) {
                String lbl = labels.get(lt.label());
                if (lbl != null)
                    sb.append(lbl).append(":\n");
                continue;
            }
            if (!(el instanceof Instruction insn))
                continue;
            sb.append(String.format("  %04x: %-18s", pc, insn.opcode().name().toLowerCase(Locale.ROOT)));
            String operand = formatOperand(insn, labels);
            if (!operand.isEmpty())
                sb.append(' ').append(operand);
            sb.append('\n');
            pc += insn.sizeInBytes();
        }
        var handlers = code.exceptionHandlers();
        if (!handlers.isEmpty()) {
            sb.append("  ; exception table:\n");
            for (var h : handlers) {
                String catchType = h.catchType().map(c -> c.asInternalName()).orElse("any");
                sb.append("  ;   try ")
                        .append(labelName(labels, h.tryStart()))
                        .append("..")
                        .append(labelName(labels, h.tryEnd()))
                        .append(" -> ")
                        .append(labelName(labels, h.handler()))
                        .append(" (")
                        .append(catchType)
                        .append(")\n");
            }
        }
        return sb.toString();
    }

    private static String labelName(Map<Label, String> labels, Label label) {
        return labels.getOrDefault(label, "?");
    }

    private static String formatOperand(Instruction insn, Map<Label, String> labels) {
        return switch (insn) {
            case BranchInstruction br -> labelName(labels, br.target());
            case InvokeInstruction inv ->
                inv.owner().asInternalName() + "." + inv.name().stringValue() + ":"
                        + inv.type().stringValue();
            case InvokeDynamicInstruction indy ->
                indy.name().stringValue() + ":" + indy.type().stringValue() + " ["
                        + indy.bootstrapMethod().owner().displayName() + "."
                        + indy.bootstrapMethod().methodName() + "]";
            case FieldInstruction fld ->
                fld.owner().asInternalName() + "." + fld.name().stringValue() + ":"
                        + fld.type().stringValue();
            case LoadInstruction ld -> "#" + ld.slot();
            case StoreInstruction st -> "#" + st.slot();
            case IncrementInstruction inc -> "#" + inc.slot() + ", " + inc.constant();
            case ConstantInstruction.IntrinsicConstantInstruction ignored -> "";
            case ConstantInstruction.ArgumentConstantInstruction arg -> Integer.toString(arg.constantValue());
            case ConstantInstruction.LoadConstantInstruction ldc -> formatConstant(ldc.constantValue());
            case NewObjectInstruction nw -> nw.className().asInternalName();
            case NewPrimitiveArrayInstruction nw -> nw.typeKind().name().toLowerCase(Locale.ROOT);
            case NewReferenceArrayInstruction nw -> nw.componentType().asInternalName();
            case TypeCheckInstruction tc -> tc.type().asInternalName();
            case TableSwitchInstruction ts -> {
                StringBuilder s = new StringBuilder();
                s.append(ts.lowValue())
                        .append("..")
                        .append(ts.highValue())
                        .append(" default=")
                        .append(labelName(labels, ts.defaultTarget()));
                for (var c : ts.cases()) {
                    s.append(", ").append(c.caseValue()).append("->").append(labelName(labels, c.target()));
                }
                yield s.toString();
            }
            case LookupSwitchInstruction ls -> {
                StringBuilder s = new StringBuilder();
                s.append("default=").append(labelName(labels, ls.defaultTarget()));
                for (var c : ls.cases()) {
                    s.append(", ").append(c.caseValue()).append("->").append(labelName(labels, c.target()));
                }
                yield s.toString();
            }
            default -> "";
        };
    }

    private static String formatConstant(Object value) {
        if (value instanceof String s)
            return "\"" + s.replace("\\", "\\\\").replace("\n", "\\n") + "\"";
        if (value instanceof Long l)
            return l + "L (0x" + Long.toHexString(l) + ")";
        if (value instanceof Integer i)
            return i + " (0x" + Integer.toHexString(i) + ")";
        return String.valueOf(value);
    }
}
