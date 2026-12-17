package aiwnios.runtime;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.lang.foreign.ValueLayout;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.charset.StandardCharsets;

public final class GuestEnvironmentOracle {
    private static long keyCharacter, keyScan;

    public static long key(long ascii, long sc) {
        keyCharacter = ascii;
        keyScan = sc;
        return 0;
    }

    private static final ProgramLinker.CallType J0 = new ProgramLinker.CallType(":J"),
                                                J1 = new ProgramLinker.CallType("J:J"),
                                                J2 = new ProgramLinker.CallType("JJ:J"),
                                                J4 = new ProgramLinker.CallType("JJJJ:J");

    private static long invoke(
            GuestEnvironment environment, String name, ProgramLinker.CallType type, long... values) {
        return environment.linker().invoke(environment.token(name), type, values);
    }

    private static void equal(Object a, Object b) {
        if (!a.equals(b))
            throw new AssertionError(a + " != " + b);
    }

    public static void main(String[] args) throws Throwable {
        Path root = Path.of(args[0]);
        Files.writeString(root.resolve("payload.bin"), "AIR");
        var tty = new ByteArrayOutputStream();
        try (var heap = new DataHeap(4L << 20);
                var env = new GuestEnvironment(heap,
                        new ByteArrayInputStream("2+2;\r\n\n".getBytes(StandardCharsets.UTF_8)), tty, 32)) {
            env.io().mount('T', root, true);
            long handle = heap.registerHeap();
            var task = env.io().newTask(heap, 'T');
            var guest = Class.forName("HostIoGuest");
            env.io().registerCode(guest);
            try (var scope = heap.enter(handle); var platform = env.enter(task)) {
                equal((long) guest.getMethod("HostIoFrame").invoke(null), 3L);
                equal(tty.toString(StandardCharsets.UTF_8), "OK\n");
                equal((long) guest.getMethod("HostIoTerminal").invoke(null), 3L);
                equal(tty.toString(StandardCharsets.UTF_8), "OK\nT:/> T:/> T:/> ");
                invoke(env, "DrawWindowNew", J0);
                invoke(env, "__GrPaletteColorSet", J2, 1, 0xffff00000000L);
                long pixel = DataHeap.calloc(1, 0);
                heap.allocation(pixel).set(ValueLayout.JAVA_BYTE, 0, (byte) 1);
                invoke(env, "UpdateScreen", J4, pixel, 1, 1, 1);
                equal(env.display().image().getRGB(0, 0) & 0xffffff, 0xff0000);
                var handleType = java.lang.invoke.MethodType.methodType(long.class, long.class, long.class);
                var keyHandle = java.lang.invoke.MethodHandles.lookup().findStatic(
                        GuestEnvironmentOracle.class, "key", handleType);
                try (var guestModule = env.linker().publish(new ProgramLinker.Definition("TestKeyboard",
                             java.util.Map.of("KeyboardTest", new ProgramLinker.Code(keyHandle, "JJ:J")),
                             java.util.Map.of()))) {
                    invoke(env, "SetKBCallback", J1, guestModule.exportToken("KeyboardTest"));
                    if (!env.display().postKey(65, 30))
                        throw new AssertionError("Queue did not accept synthetic key");
                    equal(env.display().drainInput(1), 1);
                    equal(keyCharacter, 65L);
                    equal(keyScan, 30L);
                }
                if (invoke(env, "__GetTicksHP", J0) < 0)
                    throw new AssertionError("Monotonic guest clock went backwards");
            }
        }
        System.out.println(
                "Java guest environment: compiled HolyC frame/file/console, typed platform dispatch, framebuffer and managed input checked together");
    }
}
