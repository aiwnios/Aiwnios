package aiwnios.runtime;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;

/** Resolve a fresh guest module against another guest module, never a native resolver. */
public final class LiveImportsOracle {
    private static void rejects(byte[] source, Map<String, MethodHandle> imports) throws Throwable {
        try {
            LoopHost.compile(source, imports);
        } catch (IllegalArgumentException expected) {
            return;
        }
        throw new AssertionError("Invalid HolyC extern binding accepted");
    }

    public static void main(String[] args) throws Throwable {
        byte[] source = Files.readAllBytes(Path.of(args[0]));
        var provider = LoopHost.compile(Files.readAllBytes(Path.of(args[1])));
        MethodHandle weight = provider.exportHandle("Weight");
        var first = LoopHost.compile(source, Map.of("Weight", weight));
        var second = LoopHost.compile(source, Map.of("Weight", provider.exportHandle("DifferentWeight")));
        if (first.exports().size() != 2 || !first.type().isHidden())
            throw new AssertionError("Extern re-exported or not linked into per-class storage");
        for (long x : new long[] {-8, 0, 1, 7, 111, 2000000000})
            System.out.printf("import %d %d%n", x, first.invoke("Score", x));
        if (second.invoke("Score", 10) == first.invoke("Score", 10))
            throw new AssertionError("Bindings leaked between modules");
        // No parameter or return conversions are silently inserted.
        rejects(source, Map.of());
        rejects(source, Map.of("Weight", MethodHandles.constant(long.class, 0)));
        rejects(source,
                Map.of("Weight",
                        MethodHandles.dropArguments(
                                MethodHandles.constant(int.class, 0), 0, long.class, long.class)));
        rejects(source, Map.of("Weight", weight, "Undeclared", weight));
        try (var namespace = new ProgramLinker();
                var needs = namespace.publish(new ProgramLinker.Definition("consumer", Map.of(),
                        Map.of("Weight",
                                new ProgramLinker.Import(
                                        "Weight", new ProgramLinker.CallType("JJ:J"), true))))) {
            var caller = LoopHost.compile(source, Map.of("Weight", needs.wordImport("Weight")));
            try (var scope = provider.publish(namespace, "provider")) {
                if (caller.invoke("Score", 11) != first.invoke("Score", 11))
                    throw new AssertionError("Wrong linked extern dispatch");
            }
            try {
                caller.invoke("Score", 3);
                throw new AssertionError("Stale function binding");
            } catch (IllegalStateException expected) {
            }
            try (var scope = provider.publish(namespace, "replacement")) {
                if (caller.invoke("Score", -5) != first.invoke("Score", -5))
                    throw new AssertionError("Failed to rebind a published provider");
            }
        }
        try (var linked = first.registerManaged()) {
            if (linked.handle("Score") == 0)
                throw new AssertionError("Imported caller publication failed");
        }
    }
}
