import air.runtime.NativeMemory;
import java.lang.reflect.Method;
import java.util.Arrays;

/* Unmodified Src/KGlbls.HC: the first two double globals and CCntsGlbls.
 * Pass the 11 emitted classes in IET_MAIN order. run(cell) evaluates the
 * actual HolyC initialization bytecode, with the cell owned by this JVM. */
class HcrtStartupPrefix {
    static final long POISON = 0x7575757575757575L;
    static final long[] EXPECTED = {Double.doubleToRawLongBits(5.030), Double.doubleToRawLongBits(30.0), 1, 0,
            2676302000L, 2676302L, 2676302000L, 0, 0, 0, 0};
    interface Tail {
        void run(long counts) throws Exception;
    }

    public static void main(String[] args) throws Exception {
        run(args, counts -> {});
    }

    static void run(String[] args, Tail tail) throws Exception {
        if (args.length != EXPECTED.length)
            throw new IllegalArgumentException("Need 11 classes");
        final long[] model = new long[EXPECTED.length + 2];
        Arrays.fill(model, POISON); // left/right canaries, and detect stores of zero
        long data = NativeMemory.allocate(8 * model.length);
        try {
            long cell = NativeMemory.allocate(8);
            try {
                for (int i = 0; i < model.length; ++i)
                    NativeMemory.store(data + i * 8L, POISON, 8);
                for (int i = 0; i < args.length; ++i) {
                    String[] binding = args[i].split(":");
                    long base = switch (binding[1]) {
                        case "sys_os_version" -> 0;
                        case "target_fps" -> 8;
                        case "cnts" -> 16;
                        default -> throw new IllegalArgumentException("Unbound symbol: " + binding[1]);
                    };
                    long offset = Math.addExact(base, Long.parseLong(binding[2]));
                    if (offset < 0 || offset > (EXPECTED.length - 1L) * 8 || (offset & 7) != 0)
                        throw new IllegalArgumentException("Out-of-range relocation");
                    long target = data + 8 + offset;
                    NativeMemory.store(cell, target, 8);
                    Method run = Class.forName(binding[0]).getMethod("run", long.class);
                    run.invoke(null, cell);
                    model[i + 1] = EXPECTED[i];
                    for (int w = 0; w < model.length; ++w) {
                        long got = NativeMemory.load(data + w * 8L, 8);
                        if (got != model[w])
                            throw new AssertionError(args[i] + " word " + w + " got=0x"
                                    + Long.toHexString(got) + " expected=0x" + Long.toHexString(model[w]));
                    }
                }
                tail.run(data + 24); // subsequent records still see live bootstrap storage
            } finally {
                NativeMemory.free(cell);
            }
        } finally {
            NativeMemory.free(data);
        }
        System.out.println("JVM HCRT initializers: 11/11; globals, CCntsGlbls offsets and canaries OK");
    }
}
