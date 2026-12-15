package aiwnios.runtime;

import air.runtime.ModuleBlobs;
import air.runtime.NativeCalls;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.zip.ZipInputStream;

/** Host bindings for the stock AC worker. Indexing and ranking stay in HolyC. */
public final class HcrtComplete {
    private static final ValueLayout.OfByte BYTE = ValueLayout.JAVA_BYTE;
    private static final ValueLayout.OfLong LONG = ValueLayout.JAVA_LONG_UNALIGNED;
    private final Class<?> guest = Class.forName("HcrtAutoComplete");
    private final HcrtTaskRuntime task;
    private final MemorySegment dictionary, bitmap, key;
    private final Map<String, byte[]> files = new LinkedHashMap<>();
    private Iterator<String> listing;
    private NativeCalls.Registration entry, end, server, action, editor;
    private long sources;
    // A servant can open another file while its parent remains visible.
    // Key by the actual guest task address, so nested ESC restores the right
    // document, heap binding and callback scope. Bound the total live set.
    private final Map<Long, Long> parents = new HashMap<>();
    final Map<Long, HcrtDolDoc.ShellSession> dialogs = new LinkedHashMap<>();
    private final Map<Long, BootFile> opened = new HashMap<>();
    private long nextFileHandle;
    private static final String DEFS = "/Src/ACDefs.DATA";

    private static final class BootFile {
        final byte[] data;
        int offset;

        BootFile(byte[] data) {
            this.data = data;
        }
    }

    private long child;
    HcrtDolDoc.ShellSession terminal;

    HcrtComplete(HcrtTaskRuntime task, Arena arena) throws Exception {
        this.task = task;
        dictionary = arena.allocate((long) guest.getMethod("JvmACBytes").invoke(null), 8);
        bitmap = arena.allocate(16 * Integer.BYTES, 8);
        key = arena.allocate(Long.BYTES, 8);
    }

    private static HcrtComplete current() {
        return HcrtGraphics.completion();
    }

    private NativeCalls.Registration register(String name, String abi, Class<?>... types) throws Exception {
        var handle = MethodHandles.publicLookup().findStatic(
                guest, name, MethodType.methodType(void.class, types));
        return NativeCalls.registerManaged(
                MethodHandles.filterReturnValue(handle, MethodHandles.constant(long.class, 0L)), abi);
    }

    static void start() throws Exception {
        var ac = current();
        try (var raw = HcrtComplete.class.getResourceAsStream("/boot/ac-source.zip")) {
            if (raw == null)
                throw new IOException("Missing AutoComplete boot volume");
            try (var in = new ZipInputStream(raw)) {
                int remaining = 8 << 20;
                for (var file = in.getNextEntry(); file != null; file = in.getNextEntry()) {
                    var bytes = in.readNBytes(remaining + 1);
                    remaining -= bytes.length;
                    if (remaining < 0 || ac.files.put("/" + file.getName(), bytes) != null)
                        throw new IOException("Invalid AutoComplete boot volume");
                }
            }
        }
        ac.entry = ac.register("ACTask", "J:J", long.class);
        ac.end = ac.register("ACTaskEndCB", ":J");
        ac.server = ac.register("SrvCmdLine", "J:J", long.class);
        ac.action =
                NativeCalls.registerManaged(MethodHandles.publicLookup().findStatic(ac.guest, "JvmACAction",
                                                    MethodType.methodType(long.class, long.class)),
                        "J:J");
        ac.editor =
                NativeCalls.registerManaged(MethodHandles.publicLookup().findStatic(ac.guest, "JvmACEditor",
                                                    MethodType.methodType(long.class, long.class)),
                        "J:J");
        ac.installSources();
        ac.guest.getMethod("JvmACStart").invoke(null);
        var inspect = ac.guest.getMethod("JvmACInspect", long.class);
        System.out.printf("boot-guest-complete %d %d%n", inspect.invoke(null, 0L), inspect.invoke(null, 1L));
    }

    /** Publish source links exported by the native compiler, not guessed
     * from the completion index or associated with host addresses. */
    private void installSources() throws Exception {
        try (var in = HcrtComplete.class.getResourceAsStream("/hcrt-sources.tsv")) {
            if (in == null)
                throw new IOException("Missing HCRT source metadata");
            byte[] raw = in.readNBytes((1 << 20) + 1);
            if (raw.length > 1 << 20)
                throw new IOException("Oversized source metadata");
            var records = new ByteArrayOutputStream();
            for (String line : new String(raw, StandardCharsets.US_ASCII).split("\n")) {
                if (!line.matches("[A-Za-z_]\\w*\t[A-Za-z_]\\w*\\.H[CH]\t[0-9]{1,6}"))
                    throw new IOException("Invalid HCRT source metadata");
                String[] parts = line.split("\t");
                if (!files.containsKey("/Src/" + parts[1]))
                    continue;
                records.writeBytes((parts[0] + "\0FL:::/Src/" + parts[1] + "," + parts[2] + "\0")
                                .getBytes(StandardCharsets.US_ASCII));
            }
            long bytes = copy(records.toByteArray());
            try {
                sources = (long) guest.getMethod("JvmACSources", long.class, long.class)
                                  .invoke(null, bytes, 0L);
            } finally {
                DataHeap.free(bytes);
            }
        }
    }

    static void stop() throws Exception {
        var ac = current();
        try {
            ac.guest.getMethod("JvmACEnd").invoke(null);
            ac.guest.getMethod("JvmACSources", long.class, long.class).invoke(null, 0L, ac.sources);
        } finally {
            ac.entry.close();
            ac.end.close();
            ac.server.close();
            ac.action.close();
            ac.editor.close();
            ac.opened.clear();
            ac.files.clear();
        }
    }

    void run(long arg) throws Exception {
        boolean dialog = arg == serverToken();
        try (var doc = new HcrtDolDoc.ShellSession(task, () -> true, null); var active = doc.enter();
                var strings = GuestStrings.enter(task.data())) {
            long self = air.runtime.TaskContext.load(0, 0xf0);
            if (dialog)
                dialogs.put(self, doc);
            else
                terminal = doc;
            doc.registerStrings(strings);
            strings.registerModule(guest);
            try {
                guest.getMethod(dialog ? "SrvCmdLine" : "ACTask", long.class).invoke(null, 0L);
            } catch (java.lang.reflect.InvocationTargetException e) {
                if (e.getCause() instanceof RuntimeException err)
                    throw err;
                if (e.getCause() instanceof Error err)
                    throw err;
                throw e;
            } finally {
                try {
                    if (!dialog)
                        guest.getMethod("JvmACFinished").invoke(null);
                } finally {
                    try {
                        doc.detach();
                    } finally {
                        if (dialog)
                            dialogs.remove(self);
                        else
                            terminal = null;
                    }
                }
            }
        }
    }

    public static long startToken() {
        return current().entry.handle();
    }

    public static long serverToken() {
        return current().server.handle();
    }

    public static long editorToken() {
        return current().editor.handle();
    }

    public static long actionToken() {
        return current().action.handle();
    }

    public static long endToken() {
        return current().end.handle();
    }

    public static long dictionary() {
        return current().dictionary.address();
    }

    public static long key() {
        return current().key.address();
    }

    public static long bitmap() {
        return current().bitmap.address();
    }

    public static void attach() throws Exception {
        var ac = current();
        long self = air.runtime.TaskContext.load(0, 0xf0);
        if (ac.parents.containsKey(self))
            ac.dialogs.get(self).attachTerminal();
        else if (self == ac.child && self != 0)
            ac.terminal.attachTerminal();
        else
            throw new IllegalStateException("Unregistered completion task");
    }

    public static long room() {
        return current().parents.size() < 6 ? 1 : 0;
    }

    public static long spawn(long token, long arg, long name, long cpu, long parent, long stack, long flags)
            throws Throwable {
        var ac = current();
        if (arg != 0)
            throw new IllegalArgumentException("Unexpected AutoComplete argument");
        if (token == serverToken() && room() != 0 && parent == air.runtime.TaskContext.load(0, 0xf0)) {
            long servant = HcrtDynamicSpawn.spawnApplication(
                    token, HcrtGraphics.completionEntry(), null, token, name, cpu, parent, stack, flags);
            if (servant == 0)
                throw new OutOfMemoryError("AutoComplete popup");
            ac.parents.put(servant, parent);
            return servant;
        }
        if (token != startToken() || ac.child != 0)
            throw new IllegalStateException("Invalid AutoComplete spawn");
        ac.child = HcrtDynamicSpawn.spawnApplication(
                token, HcrtGraphics.completionEntry(), null, arg, name, cpu, parent, stack, flags);
        if (ac.child == 0)
            throw new OutOfMemoryError("AutoComplete worker");
        return ac.child;
    }

    public static long kill(long target, long wait, long justBreak) throws Throwable {
        var ac = current();
        long self = air.runtime.TaskContext.load(0, 0xf0);
        if (target == 0 || target != ac.child && ac.parents.getOrDefault(target, 0L) != self || wait == 0
                || justBreak != 0 || !HcrtDynamicSpawn.stopService(target))
            throw new IllegalStateException("Invalid AutoComplete stop");
        if (target == ac.child)
            ac.child = 0;
        else
            ac.parents.remove(target);
        return 1;
    }

    static byte[] string(long address) {
        byte[] literal = ModuleBlobs.readCString(current().guest, address);
        if (literal != null)
            return literal;
        var view = DataHeap.currentOwner().viewTail(address);
        if (view != null) {
            byte[] bytes = view.cString(1 << 16, true);
            if (bytes != null)
                return bytes;
        }
        throw new IllegalArgumentException("Invalid AutoComplete string");
    }

    private static String text(long address) {
        byte[] bytes = string(address);
        return new String(bytes, 0, bytes.length - 1, StandardCharsets.ISO_8859_1);
    }

    static long copy(byte[] bytes) {
        long address = DataHeap.calloc(bytes.length + 1, 0);
        if (address == 0)
            throw new OutOfMemoryError("AutoComplete buffer");
        MemorySegment.copy(MemorySegment.ofArray(bytes), 0, DataHeap.currentOwner().allocation(address), 0,
                bytes.length);
        return address;
    }

    private static String path(long path) {
        String name = text(path);
        if (name.startsWith("::/"))
            name = name.substring(2);
        // The build volume contains the decompressed originals.
        if (name.endsWith(".Z"))
            name = name.substring(0, name.length() - 2);
        return name;
    }

    private static byte[] file(long path) {
        return current().files.get(path(path));
    }

    /** Read-only virtual disk. A handle indexes this desktop session only;
     * the guest path never reaches the host filesystem. */
    public static long open(long path, long write) throws IOException {
        var ac = current();
        if (write != 0)
            throw new UnsupportedOperationException("Read-only boot volume");
        String name = path(path);
        if (DEFS.equals(name) && !ac.files.containsKey(name)) {
            try (var in = HcrtComplete.class.getResourceAsStream("/boot/ACDefs.DATA")) {
                if (in == null)
                    return 0;
                var data = in.readNBytes((32 << 20) + 1);
                if (data.length > 32 << 20)
                    throw new IOException("Oversized AutoComplete dictionary");
                ac.files.put(name, data);
            }
        }
        var bytes = ac.files.get(name);
        if (bytes == null)
            return 0;
        long fd = ++ac.nextFileHandle;
        ac.opened.put(fd, new BootFile(bytes));
        return fd;
    }

    private static BootFile handle(long fd) {
        var file = current().opened.get(fd);
        if (file == null)
            throw new IllegalArgumentException("Closed AutoComplete file");
        return file;
    }

    public static long seek(long offset, long fd) {
        var f = handle(fd);
        if (offset < 0 || offset > f.data.length)
            return -1;
        f.offset = (int) offset;
        return 0;
    }

    public static long read(long dest, long width, long count, long fd) {
        var f = handle(fd);
        if (width <= 0 || count < 0)
            throw new IllegalArgumentException("Invalid guest block count");
        long size = Math.multiplyExact(width, count);
        var target = DataHeap.currentOwner().viewBase(dest);
        if (target == null || size > target.byteSize())
            throw new IllegalArgumentException("Invalid guest block buffer");
        int length = (int) Math.min(size, f.data.length - f.offset);
        DataHeap.View.copy(MemorySegment.ofArray(f.data), f.offset, target, 0, length);
        if (length < size)
            target.asSlice(length, size - length).fill((byte) 0);
        f.offset += length;
        return length / width;
    }

    public static void close(long fd) {
        if (current().opened.remove(fd) == null)
            throw new IllegalArgumentException("Closed AutoComplete file");
    }

    public static long fileFound(long path, long entry, long flags) {
        if (entry != 0)
            throw new UnsupportedOperationException("AutoComplete file metadata");
        return file(path) != null
                        || DEFS.equals(path(path))
                                && HcrtComplete.class.getResource("/boot/ACDefs.DATA") != null
                ? 1
                : 0;
    }

    public static void startFiles(long pattern, long flags) {
        if (!"~:/Src/*.HC*;*.HH*".equals(text(pattern)))
            throw new UnsupportedOperationException("Unbundled AutoComplete source mask");
        var ac = current();
        ac.listing = ac.files.keySet()
                             .stream()
                             .filter(n -> n.startsWith("/Src/") && (n.endsWith(".HC") || n.endsWith(".HH")))
                             .iterator();
    }

    public static long nextFile() {
        var names = current().listing;
        return names.hasNext() ? copy(names.next().getBytes(StandardCharsets.US_ASCII)) : 0;
    }

    public static long plain(long path) {
        return path(path).endsWith(".DD") ? 0 : 1;
    }

    public static long readDocument(long path, long length) {
        String name = path(path);
        if (!name.endsWith(".HC") && !name.endsWith(".HH") && !name.endsWith(".DD"))
            return 0;
        byte[] text = current().files.get(name);
        if (text == null || text.length > (512 << 10))
            return 0;
        // A DolDoc consists of a text layer and optional packed CDocBin
        // records. Verify their lengths before the guest DocLoad allocates
        // their exact-size payloads. The boot volume is the only file source.
        int p = 0;
        while (p < text.length && text[p] != 0)
            p++;
        if (p < text.length && !name.endsWith(".DD"))
            return 0;
        var packed = java.nio.ByteBuffer.wrap(text).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        for (p++; p < text.length;) {
            if (text.length - p < 16)
                return 0;
            int n = packed.getInt(p + 8);
            p += 16;
            if (n < 0 || n > text.length - p)
                return 0;
            p += n;
        }
        DataHeap.currentOwner().viewBase(length).set(LONG, 0, (long) text.length);
        return copy(text);
    }

    public static long fileRead(long path, long size, long attr) {
        byte[] bytes = file(path);
        if (attr != 0)
            throw new UnsupportedOperationException("AutoComplete file attributes");
        if (bytes == null)
            return 0;
        if (size != 0)
            DataHeap.currentOwner().viewBase(size).set(LONG, 0, (long) bytes.length);
        return copy(bytes);
    }

    public static long allocate(long bytes, long heap) {
        long address = DataHeap.guestAlloc(bytes, heap);
        if (address == 0 && bytes != 0)
            throw new OutOfMemoryError("AutoComplete memory");
        return address;
    }

    public static long strNew(long address, long heap) {
        if (address == 0)
            return allocate(1, heap);
        byte[] literal = ModuleBlobs.readCString(current().guest, address);
        if (literal != null) {
            long dst = allocate(literal.length, heap);
            DataHeap.View.copy(MemorySegment.ofArray(literal), 0, DataHeap.currentOwner().viewBase(dst), 0,
                    literal.length);
            return dst;
        }
        long len = HcrtGraphics.strLen(address) + 1;
        long copy = allocate(len, heap);
        HcrtGraphics.memCpy(copy, address, len);
        return copy;
    }

    public static long ignoreCase(long left, long right) {
        return text(left).compareToIgnoreCase(text(right));
    }

    private static void write(long doc, byte[] text) throws Exception {
        long address = copy(text);
        try {
            Class.forName("HcrtCompiledDolDoc")
                    .getMethod("DocPutS", long.class, long.class)
                    .invoke(null, doc, address);
        } finally {
            DataHeap.free(address);
        }
    }

    public static void type(long path, long flags) throws Exception {
        var bytes = file(path);
        if (bytes == null || flags != 0)
            throw new IOException("Missing AutoComplete document");
        write(current().terminal.inspect(0), bytes);
    }

    public static void print(long format, long first, long second) throws Exception {
        docPrint(current().terminal.inspect(0), format, first, second);
    }

    public static void docPrint(long doc, long format, long first, long second) throws Exception {
        java.util.function.LongFunction<byte[]> strings = HcrtComplete::string;
        byte[] text = (byte[]) Class.forName("aiwnios.runtime.PromptHost")
                              .getMethod("formatScalarFields", java.util.function.LongFunction.class,
                                      String.class, long.class, long[].class)
                              .invoke(null, strings, "AutoComplete", format, new long[] {first, second});
        write(doc, text);
    }
}
