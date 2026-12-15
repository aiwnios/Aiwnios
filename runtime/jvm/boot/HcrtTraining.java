package aiwnios.runtime;

import java.util.function.LongFunction;

/** Bounded string carriers for Training.HC. The guest owns key dispatch, sorting and rendering. */
public final class HcrtTraining {
    private HcrtTraining() {
    }

    public static long string(long value) {
        return GuestStrings.strNew(value, 0);
    }

    public static long format(long address, long[] arguments) throws Exception {
        LongFunction<byte[]> strings = HcrtComplete::string;
        byte[] text = (byte[]) Class.forName("aiwnios.runtime.PromptHost")
                              .getMethod("formatScalarFields", LongFunction.class, String.class, long.class,
                                      long[].class)
                              .invoke(null, strings, "MStrPrint", address, arguments);
        return HcrtComplete.copy(text);
    }
}
