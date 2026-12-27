package aiwnios.runtime;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Objects;

/**
 * Java platform instance for a running Aiwnios session.
 * The embedding scheduler owns guest memory and enters a task's scope around delivery
 * and dispatch; the host services are published once in the instance's symbol namespace.
 */
public final class GuestEnvironment implements AutoCloseable {
    private final GuestHostIO io;
    private final GuestDisplay display;
    private final ProgramLinker linker;
    private final ProgramLinker.Publication platform;

    private final Registry registry;

    /** Bounded capability for the guest registry. Guest branch names are
     * never filesystem paths. Only the launcher selects the host store. */
    static final class Registry {
        private static final int CAPACITY = 256, MAX_PAYLOAD = 64 * 1024, MAX_TOTAL = 4 * 1024 * 1024;
        private static final int MAGIC = 0x41495247, VERSION = 1;
        private final Path file;
        private LinkedHashMap<String, byte[]> entries;

        Registry(Path location) {
            file = location == null ? null : location.toAbsolutePath().normalize();
            try {
                entries = file == null ? new LinkedHashMap<>() : read();
            } catch (IOException failure) {
                throw new IllegalStateException(
                        "Cannot read the Aiwnios JVM registry: " + failure.getMessage(), failure);
            }
        }

        private static String key(String path) {
            if (path.isEmpty() || path.length() > 255 || path.startsWith("/") || path.endsWith("/"))
                throw new IllegalArgumentException("Invalid HolyC registry branch");
            for (String part : path.split("/", -1))
                if (part.isEmpty() || part.equals(".") || part.equals("..")
                        || part.chars().anyMatch(Character::isISOControl))
                    throw new IllegalArgumentException("Invalid HolyC registry branch");
            return path;
        }

        private LinkedHashMap<String, byte[]> read() throws IOException {
            var result = new LinkedHashMap<String, byte[]>();
            try (var in = new DataInputStream(new java.io.BufferedInputStream(
                         Files.newInputStream(file, LinkOption.NOFOLLOW_LINKS)))) {
                if (in.readInt() != MAGIC || in.readInt() != VERSION)
                    throw new IOException("Unknown registry file format");
                int count = in.readInt(), total = 0;
                if (count < 0 || count > CAPACITY)
                    throw new IOException("Invalid registry entry count");
                for (int i = 0; i < count; i++) {
                    String name;
                    try {
                        name = key(in.readUTF());
                    } catch (IllegalArgumentException invalid) {
                        throw new IOException("Invalid stored registry branch", invalid);
                    }
                    int size = in.readInt();
                    if (size < 0 || size > MAX_PAYLOAD || (total += size) > MAX_TOTAL)
                        throw new IOException("Registry payload exceeds its bounds");
                    var bytes = in.readNBytes(size);
                    if (bytes.length != size || result.putIfAbsent(name, bytes) != null)
                        throw new IOException("Invalid or duplicate registry entry");
                }
                if (in.read() != -1)
                    throw new IOException("Unexpected bytes after the registry");
            } catch (NoSuchFileException missing) {
                return result;
            }
            return result;
        }

        private void save(LinkedHashMap<String, byte[]> values) throws IOException {
            var temp = Files.createTempFile(file.getParent(), ".aiwnios-registry-", ".tmp");
            try {
                try (var out = new DataOutputStream(
                             new java.io.BufferedOutputStream(Files.newOutputStream(temp)))) {
                    out.writeInt(MAGIC);
                    out.writeInt(VERSION);
                    out.writeInt(values.size());
                    for (var item : values.entrySet()) {
                        out.writeUTF(item.getKey());
                        out.writeInt(item.getValue().length);
                        out.write(item.getValue());
                    }
                }
                try (var channel = FileChannel.open(temp, StandardOpenOption.WRITE)) {
                    channel.force(true);
                }
                Files.move(temp, file, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } finally {
                Files.deleteIfExists(temp);
            }
        }

        private static boolean update(
                LinkedHashMap<String, byte[]> values, String name, byte[] data, boolean onlyDefault) {
            boolean existed =
                    values.keySet().stream().anyMatch(k -> k.equals(name) || k.startsWith(name + "/"));
            if (onlyDefault && existed)
                return false;
            if (data.length > MAX_PAYLOAD)
                throw new IllegalArgumentException("HolyC registry value exceeds source budget");
            values.keySet().removeIf(k -> k.startsWith(name + "/"));
            values.put(name, data.clone());
            if (values.size() > CAPACITY
                    || values.values().stream().mapToInt(b -> b.length).sum() > MAX_TOTAL)
                throw new IllegalArgumentException("HolyC registry cache capacity exceeded");
            return true;
        }

        private synchronized boolean change(String name, byte[] data, boolean onlyDefault) {
            key(name);
            if (file == null) {
                var values = new LinkedHashMap<>(entries);
                boolean changed = update(values, name, data, onlyDefault);
                if (changed)
                    entries = values;
                return changed;
            }
            // Refresh under a file lock so different Aiwnios processes do
            // not erase each other's saved branches.
            synchronized (Registry.class) {
                try {
                    Files.createDirectories(file.getParent());
                    var lockFile = file.resolveSibling(file.getFileName() + ".lock");
                    try (var channel = FileChannel.open(lockFile, StandardOpenOption.CREATE,
                                 StandardOpenOption.WRITE, LinkOption.NOFOLLOW_LINKS);
                            var lock = channel.lock()) {
                        var values = read();
                        boolean changed = update(values, name, data, onlyDefault);
                        if (changed)
                            save(values);
                        entries = values;
                        return changed;
                    }
                } catch (IOException failure) {
                    throw new IllegalArgumentException(
                            "Cannot save the Aiwnios JVM registry: " + failure.getMessage(), failure);
                }
            }
        }

        boolean defineDefault(String path, byte[] source) {
            return !change(path, source, true); // RegDft returns true for an existing branch.
        }

        boolean write(String path, byte[] source) {
            return change(path, source, false);
        }

        synchronized byte[] source(String path) {
            String name = key(path);
            var buffer = new java.io.ByteArrayOutputStream();
            for (var item : entries.entrySet())
                if (item.getKey().equals(name) || item.getKey().startsWith(name + "/")) {
                    if (buffer.size() + item.getValue().length + 1 > MAX_PAYLOAD)
                        throw new IllegalArgumentException("HolyC registry branch exceeds source budget");
                    buffer.writeBytes(item.getValue());
                    buffer.write('\n');
                }
            return buffer.toByteArray();
        }
    }

    Registry registry() {
        return registry;
    }

    public GuestEnvironment(DataHeap memory, OutputStream console, int inputCapacity) {
        this(memory, InputStream.nullInputStream(), console, inputCapacity);
    }

    public GuestEnvironment(DataHeap memory, InputStream terminal, OutputStream console, int inputCapacity) {
        this(memory, terminal, console, inputCapacity, null);
    }

    public GuestEnvironment(DataHeap memory, InputStream terminal, OutputStream console, int inputCapacity,
            Path registryFile) {
        Objects.requireNonNull(memory);
        registry = new Registry(registryFile);
        io = new GuestHostIO(terminal, console);
        display = new GuestDisplay(memory, inputCapacity);
        linker = new ProgramLinker();
        try {
            platform = linker.publish(new ProgramLinker.Definition("JvmPlatform", exports(), Map.of()));
        } catch (RuntimeException | Error failure) {
            linker.close();
            display.close();
            io.close();
            throw failure;
        }
    }

    public GuestHostIO io() {
        return io;
    }

    public GuestDisplay display() {
        return display;
    }

    public ProgramLinker linker() {
        return linker;
    }

    /** Guest scheduler or embedding host must already have entered the correct DataHeap. */
    public Scope enter(GuestHostIO.Task task) {
        var ioScope = io.enter(task);
        try {
            return new Scope(ioScope, display.enter());
        } catch (RuntimeException | Error failure) {
            ioScope.close();
            throw failure;
        }
    }

    public record Scope(GuestHostIO.Scope io, GuestDisplay.Scope display) implements AutoCloseable {
        @Override
        public void close() {
            try {
                display.close();
            } finally {
                io.close();
            }
        }
    }

    public long token(String symbol) {
        return platform.exportToken(symbol);
    }

    private static void add(Map<String, ProgramLinker.Export> exports, String guest, Class<?> host,
            String name, int arity, boolean returnsWord) {
        Class<?>[] params = new Class<?>[arity];
        Arrays.fill(params, long.class);
        try {
            var handle = MethodHandles.publicLookup().findStatic(
                    host, name, MethodType.methodType(returnsWord ? long.class : void.class, params));
            String signature = "J".repeat(arity) + ":J";
            exports.put(guest,
                    returnsWord ? new ProgramLinker.Code(handle, signature)
                                : ProgramLinker.Code.guestVoid(handle, signature));
        } catch (ReflectiveOperationException failure) {
            throw new IllegalStateException("Missing Java host method for " + guest, failure);
        }
    }

    private static Map<String, ProgramLinker.Export> exports() {
        var table = new LinkedHashMap<String, ProgramLinker.Export>();
        Class<?> io = GuestHostIO.class, video = GuestDisplay.class;
        add(table, "PutS", io, "putS", 1, false);
        add(table, "PutS2", io, "putS", 1, false);
        add(table, "CmdLineGetStr", io, "cmdLineGetStr", 1, true);
        add(table, "DbgPutS", io, "putS", 1, false);
        add(table, "__GetTicksHP", io, "ticksMicros", 0, true);
        add(table, "__GetTicks", io, "ticksMillis", 0, true);
        add(table, "UnixNow", io, "unixNow", 0, true);
        add(table, "VFsSetDrv", io, "setDrive", 1, false);
        add(table, "VFsDriveMounted", io, "driveMounted", 1, true);
        add(table, "VFsSetPwd", io, "setPwd", 1, false);
        add(table, "VFsExists", io, "exists", 1, true);
        add(table, "VFsIsDir", io, "isDir", 1, true);
        add(table, "VFsFSize", io, "fileSize", 1, true);
        add(table, "FSize", io, "fileSize", 1, true);
        add(table, "FUnixTime", io, "fileUnixTime", 1, true);
        add(table, "VFsDirMk", io, "mkdir", 1, true);
        add(table, "VFsDir", io, "list", 0, true);
        add(table, "VFsFRead", io, "read", 2, true);
        add(table, "VFsFWrite", io, "write", 3, true);
        add(table, "VFsFOpen", io, "open", 2, true);
        add(table, "VFsFClose", io, "closeFile", 1, false);
        add(table, "VFsFSeek", io, "seek", 2, true);
        add(table, "VFsFBlkRead", io, "blockRead", 4, true);
        add(table, "VFsFBlkWrite", io, "blockWrite", 4, true);
        add(table, "VFsFTrunc", io, "truncate", 2, true);
        add(table, "VFsDel", io, "delete", 1, true);
        add(table, "DrawWindowNew", video, "drawWindowNew", 0, false);
        add(table, "UpdateScreen", video, "updateScreen", 4, false);
        add(table, "ScreenUpdateInProgress", video, "screenUpdateInProgress", 0, true);
        add(table, "__GrPaletteColorSet", video, "paletteColorSet", 2, false);
        add(table, "SetKBCallback", video, "setKeyboardCallback", 1, false);
        add(table, "SetMSCallback", video, "setMouseCallback", 1, false);
        add(table, "AIWNIOS_SetCaptureMouse", video, "setCaptureMouse", 1, false);
        return table;
    }

    /** Close only after any scoped guest work or desktop frontend has stopped. */
    @Override
    public void close() {
        display.close();
        platform.close();
        linker.close();
        io.close();
    }
}
