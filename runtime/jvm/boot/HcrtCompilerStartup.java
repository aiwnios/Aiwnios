package aiwnios.runtime;

import air.runtime.ModuleBlobs;
import air.runtime.NativeMemory;
import air.runtime.TaskContext;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/** Boot imports for the generated compiler initialization module, scoped to Adam. */
public final class HcrtCompilerStartup implements AutoCloseable {
    private static final ThreadLocal<HcrtCompilerStartup> ACTIVE = new ThreadLocal<>();
    private static final StackWalker WALKER =
            StackWalker.getInstance(StackWalker.Option.RETAIN_CLASS_REFERENCE);

    private record Site(Class<?> owner, String method, String descriptor, int bytecodeOffset) {}

    private Class<?> kernelGuest;
    private final List<Class<?>> extraModules = new ArrayList<>();
    private final Map<Site, Long> addresses = new HashMap<>();
    private final Map<Long, Site> symbols = new HashMap<>();
    private final Class<?> guest;
    private final DataHeap data;
    private final long adam, adamField, cmp;
    private final Map<String, Long> liveGlobals;
    private final List<AutoCloseable> cells = new ArrayList<>();
    private final List<GuestStrings.Source> sources = new ArrayList<>();
    private final GuestStrings.ModuleSource strings;

    public HcrtCompilerStartup(Class<?> guest, long adam, long adamField, long bootField,
            GuestStrings stringScope, Map<String, Long> addresses, Map<String, Integer> sizes,
            List<MemorySegment> blobs) throws Exception {
        if (ACTIVE.get() != null || TaskContext.load(0, 0xf0) != adam)
            throw new IllegalStateException("Boot compiler needs Adam's active task");
        this.guest = guest;
        this.adam = adam;
        this.adamField = adamField;
        this.liveGlobals = addresses;
        data = DataHeap.currentOwner();
        cmp = DataHeap.calloc((long) guest.getMethod("CmpBytes").invoke(null), 0);
        strings = stringScope.registerModule(guest);
        try {
            // These cells were already initialized by IET_MAIN. Export their
            // live identity, not task pointers copied from another thread's Fs.
            cells.add(data.publishGlobal("adam_task", adamField, Long.BYTES, NativeMemory::load));
            cells.add(data.publishGlobal("aiwnios_boot_task", bootField, Long.BYTES, NativeMemory::load));
            for (var entry : addresses.entrySet())
                cells.add(data.publishGlobal(
                        entry.getKey(), entry.getValue(), sizes.get(entry.getKey()), NativeMemory::load));
            for (var blob : blobs)
                sources.add(stringScope.registerSource(blob));
            ACTIVE.set(this);
        } catch (RuntimeException | Error failure) {
            for (var cell : cells.reversed()) {
                try {
                    cell.close();
                } catch (Exception e) {
                    throw new IllegalStateException(e);
                }
            }
            for (var source : sources)
                source.close();
            strings.close();
            throw failure;
        }
    }

    private static HcrtCompilerStartup current() {
        var scope = ACTIVE.get();
        if (scope == null || scope.adam != TaskContext.load(0, 0xf0))
            throw new IllegalStateException("Inactive boot compiler");
        return scope;
    }

    // Source links are managed code locations, not native executable addresses.
    // Depth 1 is the first guest return site above the Caller host adapter.
    public static long caller(long depth) {
        if (depth < 1)
            throw new IllegalArgumentException("Expected a guest caller depth");
        var c = current();
        var site = WALKER.walk(stream
                -> stream.filter(f -> f.getDeclaringClass() == c.guest)
                        .skip(depth - 1)
                        .findFirst()
                        .map(f
                                -> new Site(f.getDeclaringClass(), f.getMethodName(), f.getDescriptor(),
                                        f.getByteCodeIndex()))
                        .orElse(null));
        if (site == null)
            return 0;
        return c.addresses.computeIfAbsent(site, k -> {
            long address = 0x4a56000000000000L + c.addresses.size() + 1;
            c.symbols.put(address, k);
            return address;
        });
    }

    /** MStrPrint's plain text, %% and unpadded hexadecimal conversions used in boot. */
    public static long format(long address, long[] words) {
        var c = current();
        byte[] raw = ModuleBlobs.readCString(c.guest, address);
        if (raw == null)
            throw new IllegalArgumentException("Format string outside registered code module");
        var out = new StringBuilder();
        int used = 0;
        for (int i = 0; i < raw.length - 1; i++) {
            char ch = (char) (raw[i] & 255);
            if (ch != '%') {
                out.append(ch);
                continue;
            }
            if (++i >= raw.length - 1)
                throw new IllegalArgumentException("Incomplete guest format");
            ch = (char) raw[i];
            if (ch == '%') {
                out.append('%');
                continue;
            }
            if ((ch != 'x' && ch != 'X') || used == words.length)
                throw new IllegalArgumentException("Unsupported guest format");
            var hex = Long.toUnsignedString(words[used++], 16);
            out.append(ch == 'X' ? hex.toUpperCase(Locale.ROOT) : hex);
        }
        byte[] bytes = out.toString().getBytes(StandardCharsets.ISO_8859_1);
        long result = DataHeap.calloc(bytes.length + 1, 0);
        MemorySegment.copy(bytes, 0, c.data.allocation(result), ValueLayout.JAVA_BYTE, 0, bytes.length);
        return result;
    }

    /** The source can contain multiple C strings separated by NULs. */
    public static long memcpy(long dst, long src, long count) {
        var c = current();
        int n = Math.toIntExact(count);
        if (n < 0)
            throw new IllegalArgumentException("Negative copy length");
        if (n == 0)
            return dst;
        var target = c.data.allocationTail(dst);
        if (target == null || target.byteSize() < n)
            throw new IndexOutOfBoundsException("MemCpy outside guest heap");
        var source = c.data.allocationTail(src);
        if (source != null)
            MemorySegment.copy(source, 0, target, 0, n);
        else {
            byte[] copy = ModuleBlobs.readBytes(c.guest, src, n);
            if (copy == null && c.kernelGuest != null)
                copy = ModuleBlobs.readBytes(c.kernelGuest, src, n);
            for (int i = 0; copy == null && i < c.extraModules.size(); i++)
                copy = ModuleBlobs.readBytes(c.extraModules.get(i), src, n);
            if (copy == null)
                throw new IllegalArgumentException("Unregistered MemCpy source");
            MemorySegment.copy(copy, 0, target, ValueLayout.JAVA_BYTE, 0, n);
        }
        return dst;
    }

    public void setKernelGuest(Class<?> owner) {
        if ((owner == null) == (kernelGuest == null) || current() != this)
            throw new IllegalStateException("Kernel string owner mismatch");
        kernelGuest = owner;
    }

    public AutoCloseable registerModuleBlobs(Class<?> module) {
        if (current() != this || module == null || extraModules.contains(module))
            throw new IllegalStateException("Invalid extra boot module");
        extraModules.add(module);
        return () -> {
            if (current() != this || !extraModules.remove(module))
                throw new IllegalStateException("Mismatched extra boot module");
        };
    }

    /** KMain's original SysDefinesLoad calls the same linked HolyC routine on Adam. */
    public static long defineList(long name, long data) throws Exception {
        return (long) current()
                .guest.getMethod("DefineLstLoad", long.class, long.class)
                .invoke(null, name, data);
    }

    /** Entry point of the original compiled startup thunk. */
    public static long loadDefines() throws Exception {
        current().guest.getMethod("CmpLoadDefines").invoke(null);
        return 0;
    }

    public static long fillTables() throws Exception {
        current().guest.getMethod("CmpFillTables").invoke(null);
        return 0;
    }

    public static long initMisc() throws Exception {
        current().guest.getMethod("CMiscInit").invoke(null);
        return 0;
    }

    public static long cmp() {
        return current().cmp;
    }

    public static long adamField() {
        return current().adamField;
    }

    public static long internalTypes() {
        Long address = current().liveGlobals.get("internal_types_table");
        if (address == null)
            throw new IllegalStateException("Type table not initialized");
        return address;
    }

    public void verify(String[] records) throws Exception {
        if (records.length != 3)
            throw new IllegalArgumentException("Expected 3 ordered compiler records");
        var name = guest.getMethod("DefName", long.class);
        var digest = guest.getMethod("DefDigest", long.class);
        var link = guest.getMethod("DefLink", long.class);
        long total = (long) guest.getMethod("DefTotal").invoke(null);
        for (long i = 0; i < total; ++i)
            if ((long) guest.getMethod("DefEntry", long.class).invoke(null, (long) name.invoke(null, i)) != 0)
                throw new AssertionError("Definition existed before init");
        Class.forName(records[0]).getMethod("run").invoke(null);
        for (long i = 0; i < total; ++i) {
            long key = (long) name.invoke(null, i);
            long hash = (long) digest.invoke(null, key);
            byte[] bytes = ModuleBlobs.readCString(guest, key);
            String keyText = new String(bytes, 0, bytes.length - 1, StandardCharsets.US_ASCII);
            long source = (long) link.invoke(null, key);
            if (source == 0 || hash == 0)
                throw new AssertionError("Missing or corrupt " + keyText);
            String location = data.allocation(source).getString(0);
            if (!location.startsWith("AD:0x"))
                throw new AssertionError("Invalid source link");
            verifySite(Long.parseUnsignedLong(location.substring(5), 16));
            System.out.printf("boot-def %s %016X%n", keyText, hash);
        }
        Class.forName(records[1]).getMethod("run").invoke(null);
        long cmpDigest = (long) guest.getMethod("CmpDigest").invoke(null);
        System.out.printf("boot-cmp %016X%n", cmpDigest);
        Class.forName(records[2]).getMethod("run").invoke(null);
        if ((long) guest.getMethod("CmpDigest").invoke(null) != cmpDigest)
            throw new AssertionError("CMiscInit overwrote the earlier token maps");
        long misc = (long) guest.getMethod("MiscDigest").invoke(null);
        if (misc == 0 || (misc >= 0xBAD00000L && misc < 0xBAD01000L))
            throw new AssertionError("Invalid compiler hash state: " + Long.toHexString(misc));
        System.out.printf("boot-misc %016X%n", misc);
    }

    public void verifySite(long address) {
        Site site = symbols.get(address);
        if (site == null || !site.method.equals("DefineLstLoad") || site.bytecodeOffset < 0)
            throw new AssertionError(
                    "Definition source link does not resolve to the actual compiled call site");
    }

    @Override
    public void close() {
        if (ACTIVE.get() != this)
            throw new IllegalStateException("Wrong compiler boot scope");
        try {
            for (var cell : cells.reversed()) {
                try {
                    cell.close();
                } catch (Exception e) {
                    throw new IllegalStateException(e);
                }
            }
            for (var source : sources)
                source.close();
            strings.close();
        } finally {
            ACTIVE.remove();
        }
    }
}
