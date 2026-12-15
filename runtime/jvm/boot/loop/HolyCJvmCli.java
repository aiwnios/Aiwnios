package aiwnios.runtime;

import java.nio.file.Files;
import java.nio.file.Path;

/** Standalone command-line entry for the bounded, trusted-source compiler. */
public final class HolyCJvmCli {
    private static final String USAGE = """
        Usage: java -jar AiwniosJvmCompiler.jar --list source.HC
           or: java -jar AiwniosJvmCompiler.jar --run source.HC function [I64/F64 ...]
        """;

    public static void main(String[] args) throws Throwable {
        if (args.length == 1 && ("--help".equals(args[0]) || "-h".equals(args[0]))) {
            System.out.print(USAGE);
            return;
        }
        try {
            boolean list = args.length == 2 && "--list".equals(args[0]);
            boolean run = args.length >= 3 && "--run".equals(args[0]);
            if (!list && !run)
                throw new IllegalArgumentException(USAGE.strip());
            byte[] source;
            try (var in = Files.newInputStream(Path.of(args[1]))) {
                source = in.readNBytes(4097);
            }
            var module = LoopHost.compile(source);
            if (list) {
                for (var f : module.exports())
                    System.out.printf("%s/%d%n", f.name(), f.arity());
            } else {
                var signature = module.export(args[2]);
                Object[] values = new Object[args.length - 3];
                if (values.length != signature.arity())
                    throw new IllegalArgumentException(
                            args[2] + " expects " + signature.arity() + " arguments");
                for (int i = 0; i < values.length; i++)
                    values[i] = signature.parameters().get(i) == air.runtime.AirWordClass.Type.F64
                            ? (Object) Double.valueOf(args[i + 3])
                            : (Object) Long.valueOf(args[i + 3]);
                System.out.println(module.invokeTyped(args[2], values));
            }
        } catch (IllegalArgumentException | java.io.IOException | UnsupportedOperationException failure) {
            System.err.println(failure.getMessage());
            System.exit(2);
        }
    }
}
