package aiwnios.runtime;

import air.runtime.TaskContext;
import air.runtime.NativeCalls;
import java.nio.file.Path;

import static aiwnios.runtime.HolyCLexHost.method;

public final class PromptOracle {
    public static void main(String[] args) throws Throwable {
        Class<?> guest = Class.forName("HolyCLoop");
        var answer = method(guest, "PromptAnswer", long.class, 1);
        long taskBytes = (long) answer.invokeExact(0L), answerType = (long) answer.invokeExact(5L);
        long floatType = (long) answer.invokeExact(11L);
        try (var data = DataHeap.shared(64L << 20); var scope = data.enter(data.registerHeap());
                var env = new GuestEnvironment(data, System.in, System.out, 16)) {
            long task = DataHeap.calloc(taskBytes, 0);
            long cpu0 = DataHeap.calloc(4096, 0);
            boolean writable = args.length == 1 && args[0].equals("--writable-session");
            env.io().mount('T', Path.of(".").toRealPath(), writable);
            try (var tls = TaskContext.enter(0xf0, task, 0xf8, cpu0);
                    var io = env.enter(env.io().newTask(data, 'T'))) {
                if (args.length == 1
                        && (writable || args[0].equals("--session") || args[0].equals("--definitions")
                                || args[0].equals("--capability"))) {
                    method(guest, "PromptTestQueue", void.class, 0).invokeExact();
                    long queue = (long) answer.invokeExact(7L);
                    var session = PromptHost.runSession(env);
                    if (queue == 0 || queue != (long) answer.invokeExact(7L))
                        throw new AssertionError("Original HolyC compiler queue was not restored");
                    if (session.errors() > 0 && (long) answer.invokeExact(8L) == 0)
                        throw new AssertionError("Original HolyC exception catch state was not updated");
                    if (session.last() != null)
                        verify(session.last(), answerType, floatType);
                    System.out.printf("%nsession %d %d %s%n", session.commands(), session.errors(),
                            session.last() == null ? "-" : Long.toString(session.last().answer()));
                    if (args[0].equals("--capability")) {
                        if (session.last() == null || session.last().answer() == 0 || session.errors() != 0)
                            throw new AssertionError("Session did not return a real code token");
                        try {
                            NativeCalls.invokeManaged(session.last().answer(), new long[] {12}, "J:J");
                            throw new AssertionError("Managed token survived its defining terminal session");
                        } catch (IllegalArgumentException dead) {
                            System.out.println("prompt-capability expired");
                        }
                    }
                    if (args[0].equals("--definitions"))
                        System.out.printf("definitions %d%n", session.definitions());
                } else {
                    var out = PromptHost.runPrompt(env);
                    verify(out, answerType, floatType);
                    if (out.type() == floatType)
                        System.out.printf("%nprompt-f64 %016x%n",
                                Double.doubleToLongBits(Double.longBitsToDouble(out.answer())));
                    else
                        System.out.printf("%nprompt %d%n", out.answer());
                }
                if (TaskContext.load(0, 0xf0) != task || DataHeap.currentOwner() != data)
                    throw new AssertionError("Prompt did not restore its runtime scopes");
            }
        }
    }

    private static void verify(PromptHost.Result out, long answerType, long floatType) {
        if (out.returned() != out.answer() || (out.type() != answerType && out.type() != floatType)
                || !out.newAnswer() || !Double.isFinite(out.seconds()) || out.seconds() < 0)
            throw new AssertionError("Original HolyC prompt did not publish its task answer: " + out);
    }
}
