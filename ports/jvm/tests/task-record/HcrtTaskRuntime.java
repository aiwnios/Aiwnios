package aiwnios.runtime;

/** Test-only external call recorder. It does not initialize a task. */
public final class HcrtTaskRuntime {
    private HcrtTaskRuntime() {
    }

    public static long task;
    public static long stackSize;
    public static int calls;

    public static long taskInit(long address, long stack) {
        task = address;
        stackSize = stack;
        ++calls;
        return 0x6a6a6a6a6a6a6a6aL; // IET_MAIN deliberately ignores this value
    }
}
