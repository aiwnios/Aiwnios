import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Path;

/** Optional native compiler experiment. Scheduling still runs on Java. */
public final class HcrtLiveCompiler {
    public static MethodHandle compile(String lib, String boot, long nonce) throws Throwable {
        try (var compiler = new HolyCCompiler(Path.of(lib), Path.of(boot))) {
            String source = "I64 LiveChild(I64 n) { I64 self=Fs(); return self^n^" + nonce + "; }";
            Class<?> type = compiler.compile(source, "LiveChild", "LiveChild", true);
            return MethodHandles.publicLookup().findStatic(
                    type, "LiveChild", MethodType.methodType(long.class, long.class));
        }
    }
}
