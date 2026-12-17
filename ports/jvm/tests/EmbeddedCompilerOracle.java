import java.nio.file.Path;
import air.runtime.TaskContext;

class EmbeddedCompilerOracle {
    private static long invoke(Class<?> cls, String method, long n) throws Exception {
        return (long) cls.getMethod(method, long.class).invoke(null, n);
    }

    public static void main(String[] args) throws Throwable {
        long pid = ProcessHandle.current().pid();
        System.out.println("BEGIN EMBEDDED COMPILER PID " + pid);
        try (var compiler = new HolyCCompiler(Path.of(args[0]), Path.of(args[1]))) {
            Class<?> sum = compiler.compile("""
                I64 Sum(I64 n) {
                  I64 i,s=0;
                  for(i=1;i<=n;i++) s+=i;
                  return s;
                }
                """, "Sum", "RunTime");
            String two = "I64 Twice(I64 n){return n*2;} I64 TwicePlus(I64 n){return Twice(n)+9;}";
            Class<?> other = compiler.compile(two, "Twice,TwicePlus", "RunTime");
            if (other == sum || other.getClassLoader() == sum.getClassLoader())
                throw new AssertionError("equally named classes must stay isolated");
            for (long i = 0; i <= 1024; i++) {
                if (invoke(sum, "Sum", i) != i * (i + 1) / 2 || invoke(other, "TwicePlus", i) != 2 * i + 9)
                    throw new AssertionError("incorrect runtime-compiled result: " + i);
            }
            try {
                compiler.compile("I64 Broken(I64 n){return n+;}", "Broken", "Invalid");
                throw new AssertionError("syntax error compiled");
            } catch (IllegalArgumentException expected) {
                System.out.println("Recovered from HolyC syntax error");
            }
            Class<?> three = compiler.compile("I64 Sum(I64 n){return 9*n;}", "Sum", "RunTime");
            if (invoke(three, "Sum", 10) != 90 || invoke(sum, "Sum", 10) != 55
                    || ProcessHandle.current().pid() != pid)
                throw new AssertionError("incorrect persistent compiler or original class changed");
            String fs = "I64 CurrentTask() { return Fs(); }";
            try {
                compiler.compile(fs, "CurrentTask", "PlainContext");
                throw new AssertionError("plain compiler accepted explicit native context");
            } catch (IllegalArgumentException expected) {
                System.out.println("Plain profile refused Fs");
            }
            Class<?> task = compiler.compile(fs, "CurrentTask", "WithContext", true);
            try (var scope = TaskContext.enter(0xf0, 0x12345678, 0xf8, 0x24680135)) {
                if ((long) task.getMethod("CurrentTask").invoke(null) != 0x12345678)
                    throw new AssertionError("generated method did not read Java task context");
            }
            System.out.println("END EMBEDDED COMPILER PID " + pid + "; 2052 checked results");
        }
    }
}
