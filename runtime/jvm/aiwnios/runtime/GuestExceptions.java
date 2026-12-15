package aiwnios.runtime;

import air.runtime.TaskContext;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

/** Java throw/PutExcept/EndCatch service for native-free generated HolyC. */
public final class GuestExceptions {
    private GuestExceptions() {
    }

    /** Only this exception type enters HolyC catches; JVM host failures never do. */
    public static final class Thrown extends RuntimeException {
        private final long code;

        Thrown(long code) {
            super("HolyC throw (0x" + Long.toHexString(code) + ")", null, false, false);
            this.code = code;
        }

        public long code() {
            return code;
        }
    }

    private static final class State {
        long code;
        boolean caught;
    }

    // Ordinary standalone module calls can run without a registered HolyC task.
    private static final ThreadLocal<State> STANDALONE = ThreadLocal.withInitial(State::new);

    private record Layout(long size, long code, long caught) {
        private static final Layout GUEST = load();

        private static Layout load() {
            try {
                var layout = MethodHandles.publicLookup().findStatic(Class.forName("HolyCLoop"),
                        "LoopExceptionLayout", MethodType.methodType(long.class, long.class));
                long size = (long) layout.invokeExact(0L);
                long code = (long) layout.invokeExact(1L);
                long caught = (long) layout.invokeExact(2L);
                if ((long) layout.invokeExact(3L) != 8 || code < 0 || code + 8 > size || caught < 0
                        || caught + 8 > size)
                    throw new IllegalStateException("Unsupported HolyC task exception layout");
                return new Layout(size, code, caught);
            } catch (Throwable failure) {
                throw new ExceptionInInitializerError(failure);
            }
        }
    }

    private static MemorySegment task() {
        long fs = TaskContext.fsOrZero(0xf0);
        if (fs == 0)
            return null;
        var task = DataHeap.currentOwner().allocation(fs);
        if (task.byteSize() < Layout.GUEST.size())
            throw new IllegalStateException("Exception handler needs a live HolyC task allocation");
        return task;
    }

    public static long raise(long code, long noLog) {
        var task = task();
        if (task == null) {
            State state = STANDALONE.get();
            state.code = code;
            state.caught = false;
        } else {
            task.set(ValueLayout.JAVA_LONG_UNALIGNED, Layout.GUEST.code(), code);
            task.set(ValueLayout.JAVA_LONG_UNALIGNED, Layout.GUEST.caught(), 0L);
        }
        throw new Thrown(code);
    }

    public static long put(long caught) {
        var task = task();
        if (task == null)
            STANDALONE.get().caught = caught != 0;
        else
            task.set(ValueLayout.JAVA_LONG_UNALIGNED, Layout.GUEST.caught(), caught != 0 ? 1L : 0L);
        return 0;
    }

    public static long code() {
        var task = task();
        return task == null ? STANDALONE.get().code
                            : task.get(ValueLayout.JAVA_LONG_UNALIGNED, Layout.GUEST.code());
    }

    public static long end() {
        var task = task();
        if (task == null) {
            State state = STANDALONE.get();
            if (!state.caught)
                throw new Thrown(state.code);
        } else if (task.get(ValueLayout.JAVA_LONG_UNALIGNED, Layout.GUEST.caught()) == 0)
            throw new Thrown(task.get(ValueLayout.JAVA_LONG_UNALIGNED, Layout.GUEST.code()));
        return 0;
    }
}
