import java.nio.charset.StandardCharsets;
import java.nio.file.Path;

class Main {
    public static void main(String[] args) throws Throwable {
        try (var compiler = new HolyCCompiler(Path.of(args[0]), Path.of(args[1]))) {
            System.out.printf("JVM PID %d ready for HolyC source%n", ProcessHandle.current().pid());
            String source = new String(System.in.readAllBytes(), StandardCharsets.UTF_8);
            var code = compiler.compile(source, args[2], "RuntimeHolyC");
            System.out.println(code.getMethod(args[2], long.class)
                .invoke(null, Long.parseLong(args[3])));
        }
    }
}
