import air.runtime.NativeCalls;
import air.runtime.TaskContext;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

class IndirectGuestOracle {
    static void same(long x, long y) {
        if (x != y)
            throw new AssertionError(x + " != " + y);
    }

    static void reject(Runnable r) {
        try {
            r.run();
        } catch (IllegalArgumentException expected) {
            return;
        }
        throw new AssertionError("Unexpected successful target");
    }

    static MethodHandle dispatch;

    static long call(long handle, long n) {
        try {
            return (long) dispatch.invokeExact(handle, n);
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new AssertionError(failure);
        }
    }

    static double other(double x) {
        return x;
    }

    public static void main(String[] args) throws Exception {
        var lookup = MethodHandles.lookup();
        var type = MethodType.methodType(long.class, long.class);
        Class<?> module = args.length == 0 ? null : Class.forName(args[0]);
        Class<?> caller = module == null ? Class.forName("Dispatch") : module;
        Class<?> work = module == null ? Class.forName("GuestWork") : module;
        Class<?> other = module == null ? Class.forName("GuestOther") : module;
        dispatch = lookup.findStatic(
                caller, "Dispatch", MethodType.methodType(long.class, long.class, long.class));
        long stale;
        try (var a = NativeCalls.registerManaged(lookup.findStatic(work, "GuestWork", type), "J:J");
                var b = NativeCalls.registerManaged(lookup.findStatic(other, "GuestOther", type), "J:J");
                var bad = NativeCalls.registerManaged(
                        lookup.findStatic(IndirectGuestOracle.class, "other",
                                MethodType.methodType(double.class, double.class)),
                        "D:D")) {
            stale = a.handle();
            for (long t = 1; t <= 8; t++) {
                try (var scope = TaskContext.enter(240, t * 93, 248, t * 71)) {
                    for (long x = -256; x < 256; x++) {
                        same(call(a.handle(), x), x * 5 - 7 + t * 93);
                        same(call(b.handle(), x), x / 3 + t * 71);
                    }
                }
            }
            reject(() -> call(25, 2));
            reject(() -> call(bad.handle(), 2));
        }
        reject(() -> call(stale, 2));
        System.out.println(
                "8192 dynamic indirect HolyC calls matched both compiled guest targets across eight task scopes.");
    }
}
