package aiwnios.runtime;

import air.runtime.TaskContext;
import java.lang.foreign.ValueLayout;

/** Fresh HolyC in an otherwise empty JVM runtime directory. */
public final class LiveExceptionOracle {
    private static void answer(LoopHost.CompiledModule module, String name, long... values) throws Throwable {
        for (long n : values)
            System.out.printf("exception %s %d %d%n", name, n, module.invoke(name, n));
    }

    private static long tag(String text) {
        long packed = 0;
        for (int i = 0; i < text.length(); i++)
            packed |= (long) text.charAt(i) << (8 * i);
        return packed;
    }

    private static void uncaught(LoopHost.CompiledModule module, String method, String expected)
            throws Throwable {
        try {
            module.invoke(method, -1);
            throw new AssertionError("HolyC throw returned");
        } catch (GuestExceptions.Thrown ex) {
            if (ex.code() != tag(expected))
                throw new AssertionError("Incorrect exception payload", ex);
        }
    }

    public static void main(String[] args) throws Throwable {
        System.out.println("ready");
        var module = LoopHost.compile(System.in.readAllBytes());
        answer(module, "Nested", 1, -1, -2, 7);
        answer(module, "Early", 9, -1, 0);
        answer(module, "Relay", 2, 4);
        answer(module, "CatchOther", -1, 3);
        answer(module, "HostTrap", 2);
        answer(module, "ReturnOuter", -1, 4);
        uncaught(module, "MayFail", "bad");
        uncaught(module, "Relay", "bad");
        uncaught(module, "CatchRelay", "other");
        try {
            module.invoke("HostTrap", 0);
            throw new AssertionError("JVM host arithmetic failure was swallowed");
        } catch (ArithmeticException expected) {
        }
        var layout = HolyCLexHost.method(Class.forName("HolyCLoop"), "LoopExceptionLayout", long.class, 1);
        long bytes = (long) layout.invokeExact(0L), code = (long) layout.invokeExact(1L),
             caught = (long) layout.invokeExact(2L);
        try (var heap = new DataHeap(4L << 20); var scope = heap.enter(heap.registerHeap())) {
            long task = DataHeap.calloc(bytes, 0), peer = DataHeap.calloc(bytes, 0);
            answer(module, "FrameCatch", -1, 4);
            try (var fs = TaskContext.enter(0xf0, task, 0xf8, 1)) {
                if (module.invoke("CatchOther", -1) != 45
                        || heap.allocation(task).get(ValueLayout.JAVA_LONG_UNALIGNED, code) != tag("other")
                        || heap.allocation(task).get(ValueLayout.JAVA_LONG_UNALIGNED, caught) == 0)
                    throw new AssertionError("Guest catch did not update actual Fs");
            }
            try (var fs = TaskContext.enter(0xf0, peer, 0xf8, 1)) {
                uncaught(module, "Relay", "bad");
                if (heap.allocation(peer).get(ValueLayout.JAVA_LONG_UNALIGNED, code) != tag("bad")
                        || heap.allocation(peer).get(ValueLayout.JAVA_LONG_UNALIGNED, caught) != 0
                        || heap.allocation(task).get(ValueLayout.JAVA_LONG_UNALIGNED, code) != tag("other"))
                    throw new AssertionError("Guest exception state leaked to another task");
                if (module.invoke("Early", 3) != 7)
                    throw new AssertionError("An old failed invocation left a live catch region");
            }
        }
        System.out.println("exception-state verified");
    }
}
