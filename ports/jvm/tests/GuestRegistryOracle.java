package aiwnios.runtime;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

public final class GuestRegistryOracle {
    private static byte[] bytes(String value) {
        return value.getBytes(StandardCharsets.UTF_8);
    }

    private static String text(GuestEnvironment.Registry registry, String key) {
        return new String(registry.source(key), StandardCharsets.UTF_8);
    }

    public static void main(String[] args) throws Exception {
        Path path = Path.of(args[0]);
        var first = new GuestEnvironment.Registry(path);
        if (first.defineDefault("Games/One", bytes("I64 score=0;")))
            throw new AssertionError("Unexpected branch");
        var second = new GuestEnvironment.Registry(path);
        if (!second.defineDefault("Games/One", bytes("I64 score=-1;")))
            throw new AssertionError("Default was lost");
        first.write("Games/One", bytes("I64 score=8;"));
        second.write("Games/Two", bytes("I64 score=13;"));
        var check = new GuestEnvironment.Registry(path);
        if (!text(check, "Games").equals("I64 score=8;\nI64 score=13;\n"))
            throw new AssertionError("Concurrent registry snapshots lost a branch");
        try {
            check.write("Games/../outside", bytes("invalid"));
            throw new AssertionError("Accepted invalid registry branch");
        } catch (IllegalArgumentException expected) {
        }
        check.write("Games", bytes("I64 score=21;"));
        if (!text(new GuestEnvironment.Registry(path), "Games").equals("I64 score=21;\n"))
            throw new AssertionError("RegWrite did not replace subtree");
        var bad = path.resolveSibling("bad.bin");
        Files.write(bad, bytes("not a registry"));
        try {
            new GuestEnvironment.Registry(bad);
            throw new AssertionError("Loaded a malformed registry");
        } catch (IllegalStateException expected) {
        }
        if (!Files.readString(bad).equals("not a registry"))
            throw new AssertionError("Malformed input was overwritten");
        System.out.println(
                "registry: bounded branches, atomic writes, reload, stale snapshots and corrupt input passed");
    }
}
