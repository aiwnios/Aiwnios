package aiwnios.runtime;

import air.runtime.ModuleBlobs;
import air.runtime.NativeCalls;
import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.Comparator;
import java.util.HexFormat;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/** Bounded DolDoc over the live Java task and virtual drive environment. */
public final class HcrtDolDoc implements AutoCloseable {
    private static final ThreadLocal<HcrtDolDoc> ACTIVE = new ThreadLocal<>();
    private static final String DOCUMENT_PATH = "R:/Doc/Viewer.DD";
    private static final int MAX_DOCUMENT_BYTES = 64 * 1024;
    private static final ThreadLocal<LocalFile> LOCAL_FILE = new ThreadLocal<>();
    private static final ValueLayout.OfByte BYTE = ValueLayout.JAVA_BYTE;
    private final Arena arena = Arena.ofShared();
    private final Class<?> guest = Class.forName("HcrtCompiledDolDoc");
    private final DataHeap heap = DataHeap.currentOwner();
    private final MemorySegment state;
    private final MemorySegment[] bitmaps = new MemorySegment[8];
    private final long diskAddress;
    private final FormattedSource formatted;
    private final NativeCalls.Registration link;
    private long completedWrites;
    private long tokenCtrl;
    private AutoCloseable lexicalState;
    private final java.util.ArrayList<Long> tokenAllocations = new java.util.ArrayList<>();
    private ShellSession shell;

    private HcrtDolDoc(HcrtTaskRuntime task, FormattedSource formatted) throws Exception {
        this.formatted = formatted;
        diskAddress = task.blkdevSegment().address();
        try {
            var layout = guest.getMethod("JvmDocLayout", long.class);
            state = arena.allocate((long) layout.invoke(null, 0L), 8);
            for (int i = 0; i < bitmaps.length; i++)
                bitmaps[i] = arena.allocate(16L * Integer.BYTES, 8);
            var cb = MethodHandles.publicLookup().findStatic(
                    guest, "EdLeftClickLink", MethodType.methodType(long.class, long.class, long.class));
            link = NativeCalls.registerManaged(cb, "JJ:J");
        } catch (Exception | Error error) {
            arena.close();
            throw error;
        }
    }

    private static HcrtDolDoc scope() {
        var doc = ACTIVE.get();
        if (doc == null || DataHeap.currentOwner() != doc.heap)
            throw new IllegalStateException("DolDoc heap not bound");
        return doc;
    }

    static void verify(HcrtTaskRuntime task, HcrtCompilerStartup compiler, GuestEnvironment environment)
            throws Exception {
        Path directory = Files.createTempDirectory("aiwn-jvm-doldoc-").toAbsolutePath();
        try {
            var destination = directory.resolve("save.txt");
            Files.writeString(
                    destination, "pre-existing data that is longer than the edited file\n".repeat(4));
            try (var mount = environment.io().mountTemporary('J', directory, true);
                    var doc = new HcrtDolDoc(task, null);
                    var strings = task.stringScope().registerModule(doc.guest);
                    var blobs = compiler.registerModuleBlobs(doc.guest)) {
                if (ACTIVE.get() != null)
                    throw new IllegalStateException("Nested plain DolDoc probe");
                ACTIVE.set(doc);
                try {
                    doc.initialize();
                    byte[] edited = doc.edit(destination, "(EDIT)", "(EDIT)");
                    System.out.printf("boot-doldoc-write %d %s%n", edited.length, digest(edited));
                    edited = doc.edit(destination, "xz\b", "x");
                    System.out.printf("boot-doldoc-key %d %s%n", edited.length, digest(edited));
                    long a = doc.allocate("A"), b = doc.allocate("B\tC\n");
                    try {
                        long style = (long) doc.guest.getMethod("JvmDocStyleGeometry", long.class, long.class)
                                             .invoke(null, a, b);
                        if (style == 0)
                            throw new AssertionError("Guest styled layout failed");
                        System.out.printf("boot-doldoc-style %016X%n", style);
                    } finally {
                        free(b);
                        free(a);
                    }
                    System.out.printf("boot-doldoc-controls %d%n",
                            doc.guest.getMethod("GameDocCheck", long.class).invoke(null, 1L));
                } finally {
                    ACTIVE.remove();
                }
            }
        } finally {
            try (var files = Files.list(directory)) {
                for (Path child : files.toList())
                    Files.delete(child);
            }
            Files.delete(directory);
        }
    }

    record FormattedSource(String title, byte[] content, boolean bundled) {}

    private record LocalFile(FormattedSource source, Path bootRoot) {}

    /** Snapshot exactly one regular file before starting the guest. The caller's
     * path (and its parent directory) are never exposed to guest code. */
    public static AutoCloseable openLocalFile(Path path) throws IOException {
        if (LOCAL_FILE.get() != null)
            throw new IllegalStateException("A DolDoc file is already open");
        Path name = path.getFileName();
        if (name == null || !name.toString().toUpperCase(Locale.ROOT).endsWith(".DD"))
            throw new IllegalArgumentException("DolDoc viewer requires a local .DD file");
        var attrs = Files.readAttributes(path, BasicFileAttributes.class, LinkOption.NOFOLLOW_LINKS);
        if (!attrs.isRegularFile())
            throw new IllegalArgumentException(
                    "DolDoc viewer requires a regular .DD file, not a directory or link");
        if (attrs.size() > MAX_DOCUMENT_BYTES)
            throw new IllegalArgumentException("DolDoc file exceeds 64 KiB");
        byte[] content;
        try (var in = Files.newInputStream(path, StandardOpenOption.READ, LinkOption.NOFOLLOW_LINKS)) {
            content = in.readNBytes(MAX_DOCUMENT_BYTES + 1);
        }
        checkSource(content);
        Path empty = Files.createTempDirectory("aiwn-jvm-viewer-");
        try {
            // KMain enters Compiler at startup; give it no host media.
            Files.createDirectory(empty.resolve("Compiler"));
            LOCAL_FILE.set(new LocalFile(new FormattedSource("Aiwnios " + name, content, false), empty));
        } catch (Exception | Error failure) {
            try {
                Files.deleteIfExists(empty.resolve("Compiler"));
                Files.deleteIfExists(empty);
            } catch (IOException cleanup) {
                failure.addSuppressed(cleanup);
            }
            throw failure;
        }
        return () -> {
            LOCAL_FILE.remove();
            Files.delete(empty.resolve("Compiler"));
            Files.delete(empty);
        };
    }

    private static void checkSource(byte[] content) {
        if (content.length == 0 || content.length > MAX_DOCUMENT_BYTES)
            throw new IllegalArgumentException("DolDoc file must contain 1..65536 bytes");
        // A terminal zero is ordinary DolDoc; bytes after it are binary media.
        boolean open = false;
        for (int i = 0; i < content.length; i++) {
            if (content[i] == 0 && i + 1 < content.length)
                throw new IllegalArgumentException("DolDoc binary attachments are not supported");
            // DocPutS treats each pair of dollar delimiters as a command,
            // including the empty command for a literal dollar.
            if (content[i] == '$')
                open = !open;
        }
        if (open)
            throw new IllegalArgumentException("Unterminated DolDoc command");
    }

    private static final ThreadLocal<Path> BOOT_ROOT = new ThreadLocal<>();

    public static AutoCloseable withBootDriveRoot(Path root) {
        Path abs = root.toAbsolutePath().normalize();
        if (!Files.isDirectory(abs))
            throw new IllegalArgumentException("Boot drive directory does not exist: " + root);
        Path prev = BOOT_ROOT.get();
        BOOT_ROOT.set(abs);
        return () -> {
            if (prev == null)
                BOOT_ROOT.remove();
            else
                BOOT_ROOT.set(prev);
        };
    }

    public static AutoCloseable openBundledDriveIfPresent() throws IOException {
        if (BOOT_ROOT.get() != null || LOCAL_FILE.get() != null || Files.isDirectory(Path.of("Src")))
            return () -> {};
        try (var raw = HcrtDolDoc.class.getResourceAsStream("/boot/drive-t.zip")) {
            if (raw == null)
                return () -> {};
            Path tmp = Files.createTempDirectory("aiwn-jvm-drive-");
            try (var zis = new ZipInputStream(raw)) {
                ZipEntry entry;
                while ((entry = zis.getNextEntry()) != null) {
                    Path dest = tmp.resolve(entry.getName()).normalize();
                    if (!dest.startsWith(tmp))
                        throw new IOException("Invalid bundled drive entry: " + entry.getName());
                    if (entry.isDirectory()) {
                        Files.createDirectories(dest);
                    } else {
                        Files.createDirectories(dest.getParent());
                        Files.copy(zis, dest);
                    }
                    zis.closeEntry();
                }
            } catch (Exception | Error failure) {
                deleteTree(tmp);
                throw failure;
            }
            Path prev = BOOT_ROOT.get();
            BOOT_ROOT.set(tmp);
            return () -> {
                if (prev == null)
                    BOOT_ROOT.remove();
                else
                    BOOT_ROOT.set(prev);
                deleteTree(tmp);
            };
        }
    }

    private static void deleteTree(Path root) throws IOException {
        if (!Files.exists(root))
            return;
        try (var walk = Files.walk(root)) {
            for (Path p : walk.sorted(Comparator.reverseOrder()).toList())
                Files.deleteIfExists(p);
        }
    }

    public static Path bootDriveRoot() {
        var file = LOCAL_FILE.get();
        if (file != null)
            return file.bootRoot();
        Path explicit = BOOT_ROOT.get();
        return explicit != null ? explicit : Path.of(".");
    }

    static FormattedSource localSource() {
        var file = LOCAL_FILE.get();
        return file == null ? null : file.source();
    }

    static FormattedSource bundledWelcome() throws IOException {
        try (var in = HcrtDolDoc.class.getResourceAsStream("/boot/Start.DD")) {
            if (in == null)
                throw new IOException("Boot image is missing the original Start.DD");
            byte[] content = in.readNBytes(MAX_DOCUMENT_BYTES + 1);
            checkSource(content);
            return new FormattedSource("Aiwnios Start.DD", content, true);
        }
    }

    static void verifyWelcome(HcrtTaskRuntime task, HcrtCompilerStartup compiler,
            GuestEnvironment environment) throws Exception {
        try (var session = new EditorSession(task, compiler, environment, bundledWelcome());
                var active = session.enter()) {
            try {
                session.attach();
            } finally {
                session.detach();
            }
        }
    }

    private void initialize() throws Exception {
        guest.getMethod("JvmDocBitmaps").invoke(null);
        guest.getMethod("JvmDocDefaults").invoke(null);
    }

    private static String digest(byte[] data) throws Exception {
        return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(data));
    }

    private byte[] edit(Path output, String keys, String inserted) throws Exception {
        long name = allocate("J:/save.txt"), a = allocate("alpha $$ literal\nbeta\tsecond\n"),
             b = allocate(keys);
        try {
            var exercise = guest.getMethod("JvmDocExercise", long.class, long.class, long.class);
            if ((long) exercise.invoke(null, name, a, b) != 1)
                throw new AssertionError("Original DocWrite did not write");
            byte[] written = Files.readAllBytes(output);
            byte[] expected =
                    ("al" + inserted + "pha $$ literal\nbeta\tsecond\n").getBytes(StandardCharsets.US_ASCII);
            if (!Arrays.equals(written, expected))
                throw new AssertionError("DocWrite disagreed with the inserted text: "
                        + new String(written, StandardCharsets.US_ASCII));
            return written;
        } finally {
            free(b);
            free(a);
            free(name);
        }
    }

    private long allocate(String s) {
        long address = DataHeap.calloc(s.length() + 1L, 0);
        if (address == 0)
            throw new OutOfMemoryError("DolDoc test string");
        heap.allocation(address).setString(0, s);
        return address;
    }

    /** A guest document bound to the scheduled foreground task. */
    static final class EditorSession implements AutoCloseable {
        private final Path directory;
        private final java.util.ArrayDeque<AutoCloseable> scopes = new java.util.ArrayDeque<>();
        private final HcrtDolDoc host;
        private long document;
        private boolean saved;
        private final FormattedSource formatted;

        EditorSession(HcrtTaskRuntime task, HcrtCompilerStartup compiler, GuestEnvironment environment,
                FormattedSource formatted) throws Exception {
            this.formatted = formatted;
            directory = formatted == null ? Files.createTempDirectory("aiwn-jvm-editor-") : null;
            try {
                if (directory != null)
                    scopes.push(environment.io().mountTemporary('J', directory, true));
                host = new HcrtDolDoc(task, formatted);
                scopes.push(host);
                scopes.push(task.stringScope().registerModule(host.guest));
                scopes.push(compiler.registerModuleBlobs(host.guest));
                if (directory != null)
                    Files.writeString(directory.resolve("save.txt"), "old longer content\n".repeat(12));
            } catch (Exception | Error failure) {
                try {
                    close();
                } catch (Exception cleanup) {
                    failure.addSuppressed(cleanup);
                }
                throw failure;
            }
        }

        AutoCloseable enter() {
            if (ACTIVE.get() != null)
                throw new IllegalStateException("Editor scope is already active");
            var strings = GuestStrings.enter(host.heap);
            var documentStrings = strings.registerModule(host.guest);
            ACTIVE.set(host);
            return () -> {
                if (ACTIVE.get() != host)
                    throw new IllegalStateException("Mismatched editor scope");
                try {
                    documentStrings.close();
                } finally {
                    try {
                        strings.close();
                    } finally {
                        ACTIVE.remove();
                    }
                }
            };
        }

        boolean attached() {
            return document != 0;
        }

        void attach() throws Exception {
            host.initialize();
            if (formatted != null) {
                host.guest.getMethod("JvmDocMarkupTables").invoke(null);
                long path = host.allocate(DOCUMENT_PATH);
                try {
                    document = (long) host.guest.getMethod("JvmDocReadOnly", long.class).invoke(null, path);
                    long decoded = (long) host.guest.getMethod("JvmDocVerifyRead", long.class)
                                           .invoke(null, document);
                    if (decoded < 0)
                        throw new IllegalArgumentException("Malformed DolDoc markup");
                    if (formatted.bundled() && decoded >>> 32 != 3)
                        throw new AssertionError(
                                "Original Start.DD did not parse with three links: " + decoded);
                    long hash = (long) host.guest.getMethod("JvmDocWelcomeHash", long.class)
                                        .invoke(null, document);
                    System.out.printf(
                            "boot-doldoc-open %d %d %016X%n", decoded & 0xffffffffL, decoded >>> 32, hash);
                } finally {
                    free(path);
                }
                return;
            }
            long name = host.allocate("J:/save.txt"),
                 sample = host.allocate("alpha $$ literal\nbeta\tsecond\n");
            try {
                document = (long) host.guest.getMethod("JvmDocAttach", long.class, long.class)
                                   .invoke(null, name, sample);
                if (document == 0)
                    throw new IllegalStateException("Editor needs an unused guest document slot");
            } finally {
                free(sample);
                free(name);
            }
        }

        void paint(long task) throws Exception {
            if (document != 0)
                host.guest.getMethod("JvmDocPaint", long.class, long.class).invoke(null, task, document);
        }

        boolean owns(long address) {
            return address != 0 && address == document;
        }

        long recalc(long address, long flags) throws Exception {
            if (!owns(address))
                throw new IllegalStateException("Unknown visible DolDoc");
            return (long) host.guest.getMethod("DocRecalc", long.class, long.class)
                    .invoke(null, address, flags);
        }

        void deliver(long code, long key, long scan) throws Exception {
            if (document == 0 || formatted != null)
                return;
            long old = host.completedWrites;
            host.guest.getMethod("JvmDocMessage", long.class, long.class, long.class, long.class)
                    .invoke(null, code, key, scan, document);
            if (host.completedWrites != old)
                saved = true;
        }

        void detach() throws Exception {
            if (document != 0) {
                host.guest.getMethod("JvmDocDetach", long.class).invoke(null, document);
                document = 0;
            }
            if (formatted != null) {
                if (host.tokenCtrl != 0)
                    closeLex(host.tokenCtrl);
                host.guest.getMethod("JvmDocFreeMarkupTables").invoke(null);
            }
        }

        @Override
        public void close() throws Exception {
            Exception failure = null;
            while (!scopes.isEmpty())
                try {
                    scopes.pop().close();
                } catch (Exception cleanup) {
                    if (failure == null)
                        failure = cleanup;
                    else
                        failure.addSuppressed(cleanup);
                }
            if (directory != null)
                try {
                    Path output = directory.resolve("save.txt");
                    if (saved) {
                        byte[] data = Files.readAllBytes(output);
                        System.out.printf("boot-doldoc-desktop-saved %d %s%n", data.length, digest(data));
                    }
                    Files.deleteIfExists(output);
                    Files.deleteIfExists(directory);
                } catch (Exception cleanup) {
                    if (failure == null)
                        failure = cleanup;
                    else
                        failure.addSuppressed(cleanup);
                }
            if (failure != null)
                throw failure;
        }
    }

    public static long newLex(long source, long flags, long filename) throws Throwable {
        var doc = scope();
        if (doc.tokenCtrl != 0 || filename != 0)
            throw new IllegalStateException("Nested or file-backed markup lexer");
        byte[] text = doc.cString(source);
        if (text.length > 4096)
            throw new IllegalArgumentException("DolDoc command is too long");
        try {
            doc.lexicalState = HolyCLexHost.suspend();
            doc.tokenCtrl =
                    HolyCLexHost.prepare(Class.forName("HolyCLex"), doc.heap, text, doc.tokenAllocations);
            return doc.tokenCtrl;
        } catch (Throwable failure) {
            try {
                doc.freeLexer();
            } catch (Exception cleanup) {
                failure.addSuppressed(cleanup);
            }
            throw failure;
        }
    }

    public static long lex(long cc) throws Throwable {
        if (cc == 0 || scope().tokenCtrl != cc)
            throw new IllegalStateException("Unowned DolDoc lexer state");
        return HolyCLexHost.Lex(cc);
    }

    public static long literal(long cc) throws Exception {
        var doc = scope();
        return (long) doc.guest.getMethod("JvmDocLiteral", long.class).invoke(null, cc);
    }

    public static void closeLex(long cc) throws Exception {
        var doc = scope();
        if (cc == 0 || doc.tokenCtrl != cc)
            throw new IllegalStateException("Unowned DolDoc lexer state");
        try {
            doc.guest.getMethod("JvmDocReleaseLex", long.class).invoke(null, cc);
        } finally {
            doc.freeLexer();
        }
    }

    private void freeLexer() throws Exception {
        try {
            for (int i = tokenAllocations.size() - 1; i >= 0; i--)
                free(tokenAllocations.get(i));
        } finally {
            tokenAllocations.clear();
            tokenCtrl = 0;
            if (lexicalState != null) {
                try {
                    lexicalState.close();
                } finally {
                    lexicalState = null;
                }
            }
        }
    }

    public static long firstBit(long value) {
        return value != 0 ? Long.numberOfTrailingZeros(value) : -1;
    }

    private static HcrtDolDoc requireViewerPath(long path, long flags) {
        var doc = scope();
        String name = new String(doc.cString(path), StandardCharsets.US_ASCII);
        if (doc.formatted == null || !(doc.shell == null ? DOCUMENT_PATH : "::/Doc/Start.DD").equals(name)
                || flags != 0)
            throw new IllegalArgumentException("DolDoc viewer cannot read another guest path");
        return doc;
    }

    public static long readonlyPath(long path, long flags) {
        var doc = requireViewerPath(path, flags);
        return doc.allocate(doc.shell == null ? DOCUMENT_PATH : "::/Doc/Start.DD");
    }

    public static long readMarkup(long path, long length, long attributes) {
        var doc = requireViewerPath(path, 0);
        byte[] content = doc.formatted.content();
        var size = doc.heap.viewTail(length);
        var attr = doc.heap.viewTail(attributes);
        if (size == null || size.byteSize() < Long.BYTES || attr == null || attr.byteSize() < Long.BYTES)
            throw new IllegalStateException("Unowned DolDoc read metadata");
        long copy = DataHeap.calloc(content.length + 1L, 0);
        if (copy == 0)
            throw new OutOfMemoryError("DolDoc viewer input");
        MemorySegment.copy(MemorySegment.ofArray(content), 0, doc.heap.allocation(copy), 0, content.length);
        size.set(DataHeap.LE_LONG, 0, (long) content.length);
        attr.set(DataHeap.LE_LONG, 0, 0L);
        return copy;
    }

    public static void checkViewerPath(long name, long flags) {
        // Source highlighting checks the extension of unnamed terminal and border documents.
        if (terminalActive() != 0 && flags == 0) {
            scope().cString(name);
            return;
        }
        requireViewerPath(name, flags);
    }

    public static void rejectedMarkup(long source) {
        // Do not display user-provided macro source or control characters in errors.
        byte[] command = scope().cString(source);
        int n = 0;
        while (n < command.length && n < 20
                && (command[n] >= 'A' && command[n] <= 'Z' || command[n] >= 'a' && command[n] <= 'z'
                        || command[n] >= '0' && command[n] <= '9' || command[n] == '_'))
            n++;
        throw new IllegalArgumentException("Unsupported DolDoc viewer tag or flags"
                + (n == 0 ? "" : ": " + new String(command, 0, n, StandardCharsets.US_ASCII)));
    }

    public static void checkNoBinary(long doc) throws Exception {
        scope().guest.getMethod("JvmDocAssertNoBins", long.class).invoke(null, doc);
    }

    /** Terminal input/echo/result all flow through the same guest DolDoc. */
    static final class ShellSession implements GuestTerminal, AutoCloseable {
        private final HcrtDolDoc host;
        private final java.util.function.BooleanSupplier open;
        private final MemorySegment newline;
        private final java.util.Map<String, NativeCalls.Registration> callbacks = new java.util.HashMap<>();
        private long owner, document, border;
        private boolean stock;
        private GuestEnvironment environment;

        ShellSession(HcrtTaskRuntime task, java.util.function.BooleanSupplier open, FormattedSource welcome)
                throws Exception {
            this.open = open;
            host = new HcrtDolDoc(task, welcome);
            host.shell = this;
            newline = host.arena.allocateFrom("\n");
        }

        AutoCloseable enter() {
            HcrtDolDoc previous = ACTIVE.get();
            ACTIVE.set(host);
            return () -> {
                if (ACTIVE.get() != host)
                    throw new IllegalStateException("Mismatched shell DolDoc scope");
                if (previous == null)
                    ACTIVE.remove();
                else
                    ACTIVE.set(previous);
            };
        }

        @Override
        public void registerStrings(GuestStrings strings) {
            strings.registerModule(host.guest);
        }

        private void initializeTerminal() throws Exception {
            stock = true;
            owner = air.runtime.TaskContext.load(0, 0xf0);
            host.initialize();
            host.guest.getMethod("JvmDocMarkupTables").invoke(null);
            var controls = java.util.Set.of("EdFilterCB", "EdOverStrikeCB", "EdDollarCB", "EdMoreCB",
                    "EdDollarTypeCB", "DrawWinScroll", "WinDerivedScrollValsUpdate", "LeftClickHWinScroll",
                    "LeftClickVWinScroll", "WheelChangeWinScroll", "TermRightClickLink");
            for (var method : host.guest.getMethods())
                if (controls.contains(method.getName())) {
                    var target = MethodHandles.publicLookup().unreflect(method);
                    if (method.getReturnType() == void.class)
                        target = MethodHandles.filterReturnValue(
                                target, MethodHandles.constant(long.class, 0L));
                    callbacks.put(method.getName(),
                            NativeCalls.registerManaged(
                                    target, "J".repeat(method.getParameterCount()) + ":J"));
                }
            if (callbacks.size() != controls.size())
                throw new IllegalStateException("Missing terminal callbacks");
        }

        void attachTerminal() throws Exception {
            initializeTerminal();
            host.guest.getMethod("DocTermNew").invoke(null);
            takeTerminal();
        }

        long inspect(long field) throws Exception {
            return (long) host.guest.getMethod("JvmDocTermInspect", long.class).invoke(null, field);
        }

        private void takeTerminal() throws Exception {
            document = inspect(0);
            border = inspect(1);
            if (inspect(2) == 0)
                throw new IllegalStateException("Incomplete guest terminal");
        }

        void attach() throws Exception {
            if (host.formatted != null) {
                initializeTerminal();
                return;
            }
            host.initialize();
            document = (long) host.guest.getMethod("JvmDocShellAttach").invoke(null);
            if (document == 0)
                throw new IllegalStateException("Shell requires a guest task with no document");
        }

        void run(GuestEnvironment environment) throws Exception {
            this.environment = environment;
            try {
                if (!stock)
                    runPrompt();
                else {
                    Class.forName("HcrtGameSettings").getMethod("WinMax", long.class).invoke(null, 0L);
                    host.guest.getMethod("UserCmdLine", long.class).invoke(null, 0L);
                }
            } finally {
                this.environment = null;
            }
        }

        private void runPrompt() throws Exception {
            Class.forName("aiwnios.runtime.PromptHost")
                    .getMethod("runSession", GuestEnvironment.class, GuestTerminal.class)
                    .invoke(null, environment, this);
        }

        @Override
        public boolean showDirectory() {
            return stock;
        }

        void detach() throws Exception {
            try {
                if (document != 0)
                    host.guest.getMethod(stock ? "JvmDocTermDetach" : "JvmDocShellDetach", long.class)
                            .invoke(null, document);
            } finally {
                document = border = 0;
                if (stock) {
                    if (host.tokenCtrl != 0)
                        closeLex(host.tokenCtrl);
                    host.guest.getMethod("JvmDocFreeMarkupTables").invoke(null);
                }
            }
        }

        boolean attached() {
            return document != 0;
        }

        void paint(long task) throws Exception {
            if (document == 0 || stock && task != owner)
                return;
            try (var scope = enter()) {
                if (stock)
                    host.guest.getMethod("DocUpdateTaskDocs", long.class).invoke(null, task);
                else
                    host.guest.getMethod("JvmDocPaint", long.class, long.class).invoke(null, task, document);
            }
        }

        boolean owns(long address) {
            return address != 0 && (address == document || address == border);
        }

        long recalc(long address, long flags) throws Exception {
            if (!owns(address))
                throw new IllegalStateException("Unknown visible shell DolDoc");
            try (var scope = enter()) {
                return (long) host.guest.getMethod("DocRecalc", long.class, long.class)
                        .invoke(null, address, flags);
            }
        }

        @Override
        public long read(long message, long fallback, long flags) throws Exception {
            if (message != 0 || fallback != 0)
                throw new IllegalArgumentException("Expected the original CmdLinePmt input request");
            return (long) host.guest.getMethod("JvmDocShellRead", long.class, long.class)
                    .invoke(null, document, flags);
        }

        @Override
        public void write(long string) throws Exception {
            host.guest.getMethod("JvmDocShellPutS", long.class, long.class).invoke(null, document, string);
        }

        void writeCharacter(long chr) throws Exception {
            long pointer = DataHeap.calloc(2, 0);
            if (pointer == 0)
                throw new OutOfMemoryError("HolyC terminal character");
            try {
                host.heap.allocation(pointer).set(ValueLayout.JAVA_BYTE, 0, (byte) chr);
                write(pointer);
            } finally {
                DataHeap.free(pointer);
            }
        }

        @Override
        public long unlock(long doc) throws Exception {
            if (doc != document)
                throw new IllegalArgumentException("Unowned prompt document");
            return (long) host.guest.getMethod("DocUnlock", long.class).invoke(null, doc);
        }

        void reportProof() throws Exception {
            if (!Boolean.getBoolean("hcrt.graphicsShellVerify"))
                return;
            var line = host.guest.getMethod("JvmDocShellLine", long.class, long.class);
            var contents = new StringBuilder();
            for (long i = 0; i < 64; i++) {
                long address = (long) line.invoke(null, document, i);
                if (address == 0)
                    break;
                try {
                    contents.append(new String(host.cString(address), StandardCharsets.UTF_8)).append('\n');
                } finally {
                    free(address);
                }
            }
            System.out.println("boot-guest-shell-doc "
                    + java.util.Base64.getEncoder().encodeToString(
                            contents.toString().getBytes(StandardCharsets.UTF_8)));
        }

        @Override
        public void close() {
            try {
                for (var callback : callbacks.values())
                    callback.close();
            } finally {
                host.close();
            }
        }
    }

    /** Cross-module continuation from KTask.HC into the compiled HolyC prompt loop. */
    public static void userTaskCont() throws Exception {
        var shell = scope().shell;
        shell.takeTerminal();
        long decoded = (long) shell.host.guest.getMethod("JvmDocVerifyRead", long.class)
                               .invoke(null, shell.document);
        if (decoded < 0 || decoded >>> 32 != 3)
            throw new IllegalStateException("Incomplete Start.DD: " + decoded);
        System.out.printf("boot-guest-startup %d %d %d %d %d %d%n", decoded & 0xffffffffL, decoded >>> 32,
                shell.inspect(3), shell.inspect(4), shell.inspect(5), shell.inspect(6));
        HcrtComplete.start();
        try {
            shell.runPrompt();
        } finally {
            HcrtComplete.stop();
        }
    }

    public static long terminalActive() {
        var shell = scope().shell;
        return shell != null && shell.stock ? 1 : 0;
    }

    public static long menuFile(long file, long flags, long task) throws Exception {
        var doc = scope();
        if (flags != 0
                || !"::/Doc/EdPullDown.DD".equals(new String(doc.cString(file), StandardCharsets.US_ASCII)))
            throw new IllegalArgumentException("Only the bundled editor menu is available");
        if (task == 0)
            task = air.runtime.TaskContext.load(0, 0xf0);
        return (long) Class.forName("HcrtCompiledGraphics")
                .getMethod("GraphicsMenuLoad", long.class)
                .invoke(null, task);
    }

    public static long lastBit(long n) {
        return 63 - Long.numberOfLeadingZeros(n);
    }

    public static long strMatch(long needle, long haystack) {
        var doc = scope();
        var pattern = doc.cString(needle);
        var text = doc.cString(haystack);
        for (int i = 0; i + pattern.length <= text.length; i++)
            if (Arrays.equals(text, i, i + pattern.length, pattern, 0, pattern.length))
                return haystack + i;
        return 0;
    }

    private byte[] terminated(long p) {
        var bytes = cString(p);
        return Arrays.copyOf(bytes, bytes.length + 1);
    }

    private static byte[] scalarFields(long format, long[] args) throws Exception {
        java.util.function.LongFunction<byte[]> strings = scope()::terminated;
        return (byte[]) Class.forName("aiwnios.runtime.PromptHost")
                .getMethod("formatScalarFields", java.util.function.LongFunction.class, String.class,
                        long.class, long[].class)
                .invoke(null, strings, "DolDoc", format, args);
    }

    public static long strPrint(long dst, long format, long[] args) throws Exception {
        var bytes = scalarFields(format, args);
        var out = scope().heap.viewTail(dst);
        if (out == null || out.byteSize() <= bytes.length)
            throw new IndexOutOfBoundsException("Short DolDoc output: got "
                    + (out == null ? -1 : out.byteSize()) + ", need " + (bytes.length + 1));
        DataHeap.View.copy(MemorySegment.ofArray(bytes), 0, out, 0, bytes.length);
        out.set(BYTE, bytes.length, (byte) 0);
        return dst;
    }

    public static long mStrPrint(long format, long[] args) throws Exception {
        byte[] b = scalarFields(format, args);
        long p = DataHeap.calloc(b.length + 1L, 0);
        if (p == 0)
            throw new OutOfMemoryError("DolDoc format");
        MemorySegment.copy(MemorySegment.ofArray(b), 0, scope().heap.allocation(p), 0, b.length);
        return p;
    }

    public static long docPrint(long doc, long format, long[] args) throws Exception {
        var host = scope();
        long string = mStrPrint(format, args);
        try {
            return (long) host.guest.getMethod("DocPutS", long.class, long.class).invoke(null, doc, string);
        } finally {
            free(string);
        }
    }

    public static long EdFilterCB() {
        return scope().shell.callbacks.get("EdFilterCB").handle();
    }

    public static long EdOverStrikeCB() {
        return scope().shell.callbacks.get("EdOverStrikeCB").handle();
    }

    public static long EdDollarCB() {
        return scope().shell.callbacks.get("EdDollarCB").handle();
    }

    public static long EdMoreCB() {
        return scope().shell.callbacks.get("EdMoreCB").handle();
    }

    public static long EdDollarTypeCB() {
        return scope().shell.callbacks.get("EdDollarTypeCB").handle();
    }

    public static long DrawWinScroll() {
        return scope().shell.callbacks.get("DrawWinScroll").handle();
    }

    public static long WinDerivedScrollValsUpdate() {
        return scope().shell.callbacks.get("WinDerivedScrollValsUpdate").handle();
    }

    public static long LeftClickHWinScroll() {
        return scope().shell.callbacks.get("LeftClickHWinScroll").handle();
    }

    public static long LeftClickVWinScroll() {
        return scope().shell.callbacks.get("LeftClickVWinScroll").handle();
    }

    public static long WheelChangeWinScroll() {
        return scope().shell.callbacks.get("WheelChangeWinScroll").handle();
    }

    public static long TermRightClickLink() {
        return scope().shell.callbacks.get("TermRightClickLink").handle();
    }

    public static long shellOpen() {
        var shell = scope().shell;
        return shell != null && shell.open.getAsBoolean() ? 1 : 0;
    }

    public static long shellNewline() {
        var shell = scope().shell;
        if (shell == null)
            throw new IllegalStateException("No bound shell newline buffer");
        return shell.newline.address();
    }

    private byte[] cString(long address) {
        byte[] source = ModuleBlobs.readCString(guest, address);
        if (source != null)
            return Arrays.copyOf(source, source.length - 1);
        var ptr = heap.viewTail(address);
        if (ptr != null) {
            byte[] bytes = ptr.cString(ptr.byteSize(), false);
            if (bytes != null)
                return bytes;
        }
        throw new IndexOutOfBoundsException("Invalid guest DolDoc string");
    }

    public static long docState() {
        return scope().state.address();
    }

    public static long graphics() {
        return HcrtGraphics.graphics();
    }

    public static long winmgr() {
        return HcrtGraphics.winmgr();
    }

    public static long counts() {
        return HcrtGraphics.counts();
    }

    public static long text() {
        return HcrtTaskRuntime.text();
    }

    public static long blkdev() {
        return scope().diskAddress;
    }

    public static long leftClick() {
        return scope().link.handle();
    }

    public static long bitmap0() {
        return scope().bitmaps[0].address();
    }

    public static long bitmap1() {
        return scope().bitmaps[1].address();
    }

    public static long bitmap2() {
        return scope().bitmaps[2].address();
    }

    public static long bitmap3() {
        return scope().bitmaps[3].address();
    }

    public static long bitmap4() {
        return scope().bitmaps[4].address();
    }

    public static long bitmap5() {
        return scope().bitmaps[5].address();
    }

    public static long bitmap6() {
        return scope().bitmaps[6].address();
    }

    public static long bitmap7() {
        return scope().bitmaps[7].address();
    }

    public static long allocSize(long pointer) {
        return scope().heap.payloadSize(pointer);
    }

    public static long upper(long ch) {
        return ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch;
    }

    public static double seconds() {
        return HcrtGraphics.seconds();
    }

    public static long isCmdLineMode() {
        return 0;
    }

    public static void free(long pointer) {
        if (pointer != 0)
            DataHeap.free(pointer);
    }

    public static long length(long a) {
        return scope().cString(a).length;
    }

    public static long compare(long a, long b) {
        return Arrays.compareUnsigned(scope().cString(a), scope().cString(b));
    }

    public static long copy(long dst, long src, long size) {
        if (size == 0)
            return dst;
        var state = scope();
        var target = state.heap.viewTail(dst).asSlice(0, size);
        var source = state.heap.viewTail(src);
        if (source == null && state.shell != null && src == state.shell.newline.address())
            source = state.heap.view(state.shell.newline);
        if (source != null)
            DataHeap.View.copy(source, 0, target, 0, size);
        else {
            var bytes = ModuleBlobs.readBytes(state.guest, src, Math.toIntExact(size));
            if (bytes == null)
                throw new IndexOutOfBoundsException("Unowned DolDoc copy source");
            DataHeap.View.copy(MemorySegment.ofArray(bytes), 0, target, 0, size);
        }
        return dst;
    }

    public static long stringCopy(long dst, long src) {
        var state = scope();
        var content = state.cString(src);
        var target = state.heap.viewTail(dst).asSlice(0, content.length + 1L);
        DataHeap.View.copy(MemorySegment.ofArray(content), 0, target, 0, content.length);
        target.set(BYTE, content.length, (byte) 0);
        return dst;
    }

    public static long cloneAllocation(long pointer, long task) {
        long bytes = scope().heap.payloadSize(pointer);
        long result = DataHeap.malloc(bytes, task);
        if (result == 0)
            throw new OutOfMemoryError("DolDoc clone");
        return copy(result, pointer, bytes);
    }

    public static long occurrences(long pointer, long key) {
        long count = 0;
        for (byte b : scope().cString(pointer))
            if (Byte.toUnsignedInt(b) == key)
                count++;
        return count;
    }

    public static long write(long path, long data, long size, long date, long attr) {
        if (scope().formatted != null)
            throw new IllegalStateException("DolDoc viewer is read-only");
        if (date != 0 || attr != 0)
            throw unsupported();
        long result = GuestHostIO.replaceFile(path, data, size);
        if (result != 0)
            scope().completedWrites++;
        return result;
    }

    private static UnsupportedOperationException unsupported() {
        return new UnsupportedOperationException(
                "Plain DolDoc checkpoint does not support this rich editor operation");
    }

    public static long unsupportedLink(long a, long b) {
        if (scope().formatted != null && scope().shell == null)
            return 0;
        throw unsupported();
    }

    public static long unsupported0J() {
        throw unsupported();
    }

    public static void unsupported0V() {
        throw unsupported();
    }

    public static long unsupported1J(long a) {
        throw unsupported();
    }

    public static void unsupported1V(long a) {
        throw unsupported();
    }

    public static long unsupported2J(long a, long b) {
        throw unsupported();
    }

    public static void unsupported2V(long a, long b) {
        throw unsupported();
    }

    public static long unsupported3J(long a, long b, long c) {
        throw unsupported();
    }

    public static void unsupported3V(long a, long b, long c) {
        throw unsupported();
    }

    public static long unsupported4J(long a, long b, long c, long d) {
        throw unsupported();
    }

    public static long unsupported5J(long a, long b, long c, long d, long e) {
        throw unsupported();
    }

    public static void unsupported6V(long a, long b, long c, long d, long e, long f) {
        throw unsupported();
    }

    public static long unsupportedJD(long a, double b) {
        throw unsupported();
    }

    @Override
    public void close() {
        try {
            link.close();
        } finally {
            arena.close();
        }
    }
}
