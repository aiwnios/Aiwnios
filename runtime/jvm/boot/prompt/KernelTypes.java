package aiwnios.runtime;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.foreign.MemorySegment;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HexFormat;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import aiwnios.runtime.LiveDataMemory.Checked.Shape;

/** Project the compiler's own offline class records into fresh guest hash tables.
 * All references are names or raw scalar IDs, never native addresses. */
final class KernelTypes {
    private static final Set<String> PRIMITIVES =
            Set.of("I0", "U0", "I8", "U8", "I16", "U16", "I32", "U32", "I64", "U64", "F64", "Bool");

    private record Dim(long count, long total) {}

    private record Field(String name, String type, long stars, long offset, long bytes, long raw, long flags,
            List<Dim> dims) {}

    private record Type(String name, long size, long raw, String base, List<Field> fields) {}

    private record AbiType(String name, long stars, long raw) {
        static AbiType parse(String value) {
            var f = value.split(":");
            return new AbiType(f[0], n(f[1]), n(f[2]));
        }
    }

    private record Callback(AbiType result, List<AbiType> args) {}

    private record
            Graph(Map<String, Type> types, Map<String, String> literals, Map<String, Callback> callbacks) {}

    private static final class Image {
        static final Graph GRAPH = load();
    }

    static long recordBytes(String name) {
        var type = Image.GRAPH.types().get(name);
        if (type == null || type.size() <= 0)
            throw new IllegalStateException("Unknown HCRT layout: " + name);
        return type.size();
    }

    /** Rebuild the graph from native layout metadata. A field in a union,
     * a callback, or an opaque target is never a pointer capability. Install
     * type identities first so recursive records refer to one another. */
    private static final class Layouts {
        static final Map<String, Shape> records = build();

        // Repeat the packaging proof against the native layout, not the
        // method's descriptor. A pointer array has both a count and stride.
        private static boolean fixed(long size, Field f) {
            if (f.offset() < 0 || f.offset() > size || f.bytes() < 0 || f.bytes() > size - f.offset()
                    || f.bytes() == 0 && f.raw() != -1 && f.raw() != -2)
                return false;
            var dims = f.dims();
            boolean single = dims.size() == 1 && dims.getFirst().count() == 0 && dims.getFirst().total() == 1;
            if ((f.flags() & 8) != 0)
                return f.flags() == 8 && f.stars() == 1 && f.raw() == 7 && f.bytes() == 8 && single;
            if ((f.flags() & 30) != 0)
                return false;
            if (f.stars() == 0)
                return true;
            if (f.stars() > 2 || f.bytes() == 0 || f.bytes() % 8 != 0)
                return false;
            long count = f.bytes() / 8;
            return single && count == 1
                    || f.stars() == 1 && dims.size() == 2 && dims.getFirst().count() == 0
                    && dims.getFirst().total() == count && dims.getLast().count() == count
                    && dims.getLast().total() == 1;
        }

        private static boolean overlaps(Type t, Field f) {
            return t.fields().stream().anyMatch(g
                    -> g != f && g.bytes() > 0 && g.offset() < f.offset() + f.bytes()
                            && f.offset() < g.offset() + g.bytes());
        }

        // A queue head may itself be stored by value. Project the exact
        // offsets of the nested record; no target may come from its padding
        // or a union alias. Pointer cycles do not recurse through here.
        private static void embed(Map<String, Shape> out, Type t, Set<String> active, Set<String> done) {
            var layout = out.get(t.name());
            if (layout == null || done.contains(t.name()))
                return;
            if (active.size() >= 64 || !active.add(t.name()))
                throw new IllegalStateException("Cyclic or too deep inline HCRT record: " + t.name());
            var parent = out.get(t.base());
            if (parent != null) {
                embed(out, Image.GRAPH.types().get(t.base()), active, done);
                layout.graph |= parent.graph;
                layout.code.addAll(parent.code);
                layout.fields.putAll(parent.fields);
            }
            for (var f : t.fields()) {
                if (f.stars() != 0 || f.raw() != 9 || f.dims().size() != 1 || f.dims().getFirst().total() != 1
                        || f.dims().getFirst().count() != 0)
                    continue;
                var child = out.get(f.type());
                if (child == null || child.width != f.bytes())
                    continue;
                embed(out, Image.GRAPH.types().get(f.type()), active, done);
                layout.graph |= child.graph;
                for (long offset : child.code)
                    layout.code.add(f.offset() + offset);
                if (!overlaps(t, f))
                    child.fields.forEach((offset, target) -> layout.fields.put(f.offset() + offset, target));
            }
            active.remove(t.name());
            done.add(t.name());
        }

        private static Shape fieldType(Map<String, Shape> records, Field f) {
            return switch ((int) f.raw()) {
                case 1, 2 -> new Shape(1);
                case 3, 4 -> new Shape(2);
                case 5, 6 -> new Shape(4);
                case 7, 8, 10 -> new Shape(8);
                case 9 -> records.get(f.type());
                default -> null;
            };
        }

        // A wide argument must be partitionable into <=256 known packed
        // fields of <=64 KiB each. Embedded arrays contribute a single
        // stride and a regular leaf layout, never thousands of map entries.
        private static Shape segments(Type t, Map<String, Shape> children, boolean leaf) {
            if (!t.base().equals("-") || t.fields().isEmpty() || t.fields().size() > 256 || t.size() <= 0
                    || t.size() > (1L << 20))
                return null;
            var shape = new Shape(t.size());
            shape.graph = true;
            if (!leaf)
                shape.segments = new java.util.TreeMap<>();
            long end = 0;
            for (var f : t.fields()) {
                if (f.offset() != end || f.bytes() <= 0 || f.bytes() > 65536 || f.flags() != 0
                        || f.stars() > 1 || !fixed(t.size(), f))
                    return null;
                var target = leaf && f.stars() == 0 && f.raw() == 9 ? null : fieldType(children, f);
                if (target == null)
                    return null;
                long stride = f.stars() == 1 ? 8 : target.width, count = f.bytes() / stride;
                if (count * stride != f.bytes()
                        || !(count == 1 && f.dims().equals(List.of(new Dim(0, 1)))
                                || f.dims().equals(List.of(new Dim(0, count), new Dim(count, 1)))))
                    return null;
                if (!leaf)
                    shape.segments.put(end,
                            new Shape.Segment(end, stride, f.stars() == 1 ? target : null,
                                    f.stars() == 0 && f.raw() == 9 ? target : null));
                end += f.bytes();
            }
            return end == t.size() ? shape : null;
        }

        private static Map<String, Shape> build() {
            var out = new LinkedHashMap<String, Shape>();
            for (var t : Image.GRAPH.types().values()) {
                if (t.size() < 1 || t.size() > 65536 || t.fields().isEmpty())
                    continue;
                if (t.fields().stream().allMatch(f -> fixed(t.size(), f)))
                    out.put(t.name(), new Shape(t.size()));
            }
            // Fields declared in a base class occupy the original prefix.
            // Filter before wiring pointer edges, including opaque ancestors.
            var ordered = new ArrayList<>(Image.GRAPH.types().values());
            ordered.sort(java.util.Comparator.comparingLong(Type::size));
            for (var t : ordered) {
                if (t.base().equals("-") || !out.containsKey(t.name()))
                    continue;
                var parent = out.get(t.base());
                if (parent == null || parent.width >= t.size()
                        || t.fields().stream().anyMatch(f -> f.bytes() > 0 && f.offset() < parent.width))
                    out.remove(t.name());
            }
            for (var t : Image.GRAPH.types().values()) {
                var layout = out.get(t.name());
                if (layout == null)
                    continue;
                for (var f : t.fields()) {
                    if (f.stars() == 0)
                        continue;
                    layout.graph = true;
                    if ((f.flags() & 8) != 0) {
                        layout.code.add(f.offset());
                        continue;
                    }
                    // A union never grants a link, including a partial
                    // overlap anywhere in the declared array.
                    if (overlaps(t, f))
                        continue;
                    var to = fieldType(out, f);
                    if (to != null) {
                        var target = f.stars() == 2 ? Shape.slots(to) : to;
                        for (long i = 0; i < f.bytes(); i += 8)
                            layout.fields.put(f.offset() + i, target);
                    }
                }
            }
            var active = new java.util.HashSet<String>();
            var done = new java.util.HashSet<String>();
            for (var t : Image.GRAPH.types().values())
                embed(out, t, active, done);
            var children = new LinkedHashMap<String, Shape>();
            for (var t : Image.GRAPH.types().values())
                if (out.containsKey(t.name()) && segments(t, out, true) != null)
                    children.put(t.name(), out.get(t.name()));
            for (var t : Image.GRAPH.types().values())
                if (t.size() > 65536) {
                    var layout = segments(t, children, false);
                    if (layout != null)
                        out.put(t.name(), layout);
                }
            return Map.copyOf(out);
        }
    }

    static Shape checkedLayout(String name) {
        var shape = Layouts.records.get(name);
        if (shape == null)
            throw new IllegalStateException("Unsupported checked HCRT layout: " + name);
        return shape;
    }

    static boolean hasDataLinks(String name) {
        return checkedLayout(name).graph;
    }

    /** Use the callback declaration on the actual CJob field, not the
     * outer JobQue parameter (whose JVM descriptor erases pointee types). */
    static String jobAbi() {
        var fn = Image.GRAPH.callbacks().get("CJob.addr");
        if (fn == null || fn.result().stars() != 0 || fn.result().raw() != 7 || fn.args().size() != 1
                || fn.args().getFirst().stars() != 1 || fn.args().getFirst().raw() != 2)
            throw new IllegalStateException("Expected CJob.addr to be an I64 (U8 *) callback");
        return "callback_" + fn.result().raw() + "_p" + fn.args().getFirst().raw();
    }

    // Bound a host C-string import to the declared byte array, including
    // nested embedded records. Do not write through an ambiguous union.
    static long byteArrayCapacity(String record, long offset) {
        for (int depth = 0; depth < 32; depth++) {
            var type = Image.GRAPH.types().get(record);
            if (type == null || offset < 0 || offset >= type.size())
                return 0;
            Field field = null;
            for (var f : type.fields())
                if (offset >= f.offset() && offset - f.offset() < f.bytes()) {
                    if (field != null)
                        return 0;
                    field = f;
                }
            if (field == null || field.stars() != 0 || field.offset() < 0
                    || field.bytes() > type.size() - field.offset())
                return 0;
            offset -= field.offset();
            if (field.raw() == 2 || field.raw() == 1)
                return field.bytes() - offset;
            if (field.raw() != 9)
                return 0;
            record
            = field.type();
        }
        return 0;
    }

    static long memberOffset(String record, String name) {
        var type = Image.GRAPH.types().get(record);
        if (type != null)
            for (var f : type.fields())
                if (f.name().equals(name) && f.offset() >= 0 && f.bytes() > 0
                        && f.offset() <= type.size() - f.bytes())
                    return f.offset();
        throw new IllegalStateException("Missing HCRT member: " + record + "." + name);
    }

    static long taskScalarOffset(String name) {
        var task = Image.GRAPH.types().get("CTask");
        for (var field : task.fields())
            if (field.name().equals(name) && field.type().equals("I64") && field.stars() == 0
                    && field.bytes() == 8 && field.offset() >= 0 && field.offset() <= task.size() - 8)
                return field.offset();
        throw new IllegalStateException("Missing CTask scalar: " + name);
    }

    static long taskFlagsOffset(String name) {
        var task = Image.GRAPH.types().get("CTask");
        for (var field : task.fields())
            if (field.name().equals(name) && field.type().equals("U32") && field.stars() == 0
                    && field.bytes() == 4 && field.offset() >= 0 && field.offset() <= task.size() - 4)
                return field.offset();
        throw new IllegalStateException("Missing CTask flag word: " + name);
    }

    static void verifyQueueLayout() {
        var type = Image.GRAPH.types().get("CQue");
        if (type == null || type.size() != 2 * Long.BYTES || type.fields().size() != 2)
            throw new IllegalStateException("Unexpected HCRT CQue size");
        for (int i = 0; i < 2; i++) {
            var field = type.fields().get(i);
            if (!field.name().equals(i == 0 ? "next" : "last") || !field.type().equals("CQue")
                    || field.stars() != 1 || field.offset() != i * Long.BYTES || field.bytes() != Long.BYTES)
                throw new IllegalStateException("Unexpected HCRT CQue links");
        }
    }

    private static Graph load() {
        var types = new LinkedHashMap<String, Type>();
        var counts = new LinkedHashMap<String, Long>();
        var literals = new LinkedHashMap<String, String>();
        var callbacks = new LinkedHashMap<String, Callback>();
        try (var in = KernelTypes.class.getResourceAsStream("/kernel-types.tsv")) {
            if (in == null)
                throw new IllegalStateException("Absent HolyC kernel type graph");
            try (var lines = new BufferedReader(new InputStreamReader(in, StandardCharsets.US_ASCII))) {
                if (!"AIWNIOS-KERNEL-TYPES-1".equals(lines.readLine()))
                    throw new IllegalStateException("Unexpected HolyC kernel type graph version");
                String line;
                Field last = null;
                for (int rows = 0; (line = lines.readLine()) != null; rows++) {
                    if (rows >= 16384 || line.length() > 512)
                        throw new IllegalStateException("Oversized HolyC kernel type graph");
                    String[] f = line.split("\t", -1);
                    switch (f[0]) {
                        case "record" -> {
                            if (f.length != 6
                                    || types.putIfAbsent(f[1],
                                               new Type(f[1], n(f[2]), n(f[3]), f[5], new ArrayList<>()))
                                            != null)
                                throw new IllegalStateException("Invalid HolyC kernel type declaration");
                            counts.put(f[1], n(f[4]));
                            last = null;
                        }
                        case "member" -> {
                            if (f.length != 11 || !types.containsKey(f[1]) || n(f[4]) < 0 || n(f[4]) > 4)
                                throw new IllegalStateException("Invalid HolyC kernel member");
                            last = new Field(f[2], f[3], n(f[4]), n(f[5]), n(f[6]), n(f[7]), n(f[9]),
                                    new ArrayList<>());
                            last.dims().add(new Dim(n(f[10]), n(f[8])));
                            types.get(f[1]).fields().add(last);
                        }
                        case "dim" -> {
                            if (f.length != 5 || last == null || !last.name().equals(f[2])
                                    || !types.containsKey(f[1]) || types.get(f[1]).fields().isEmpty()
                                    || types.get(f[1]).fields().getLast() != last)
                                throw new IllegalStateException("Invalid HolyC kernel array dimension");
                            last.dims().add(new Dim(n(f[3]), n(f[4])));
                        }
                        case "callback" -> {
                            if (f.length < 5 || f.length > 21 || n(f[3]) != f.length - 5
                                    || !types.containsKey(f[1]))
                                throw new IllegalStateException("Invalid HolyC callback ABI");
                            var args = new ArrayList<AbiType>();
                            boolean supported = true;
                            for (int i = 5; i < f.length; i++) {
                                var fields = f[i].split(":");
                                if (fields.length != 4 || (n(fields[3]) & 31) != 0)
                                    supported = false;
                                else
                                    args.add(AbiType.parse(f[i]));
                            }
                            if (supported
                                    && callbacks.putIfAbsent(f[1] + "." + f[2],
                                               new Callback(AbiType.parse(f[4]), List.copyOf(args)))
                                            != null)
                                throw new IllegalStateException("Duplicate HolyC callback ABI");
                        }
                        case "literal", "literal-bytes" -> {
                            if (f.length != 3
                                    || !f[2].matches(
                                            "[+-]?(?:0[xX][A-Fa-f0-9]{1,16}|[0-9]{1,20})|\\(0[xX][A-Fa-f0-9]{1,16}\\(F64\\)\\)"))
                                throw new IllegalStateException("Invalid HolyC kernel literal");
                            boolean encoded = f[0].equals("literal-bytes");
                            String name = encoded
                                    ? new String(HexFormat.of().parseHex(f[1]), StandardCharsets.ISO_8859_1)
                                    : f[1];
                            String alphabet = encoded ? "A-Za-z_\u0080-\u00ff" : "A-Za-z_";
                            if (!name.matches("[" + alphabet + "][" + alphabet + "0-9]{0,143}")
                                    || literals.putIfAbsent(name, f[2]) != null)
                                throw new IllegalStateException("Invalid HolyC kernel literal name");
                        }
                        default -> throw new IllegalStateException("Unexpected HolyC kernel type row");
                    }
                }
            }
        } catch (IOException ex) {
            throw new IllegalStateException("Cannot load HolyC kernel type graph", ex);
        }
        for (var type : types.values())
            if (counts.get(type.name()) != type.fields().size())
                throw new IllegalStateException("Incomplete HCRT member list: " + type.name());
        if (!types.keySet().containsAll(Set.of("CTask", "CDC", "CDoc")))
            throw new IllegalStateException("Incomplete HolyC kernel type graph");
        return new Graph(types, literals, Map.copyOf(callbacks));
    }

    static long integerLiteral(String name) {
        String literal = Image.GRAPH.literals().get(name);
        if (literal == null || literal.startsWith("("))
            throw new IllegalArgumentException("Expected a HolyC integer define: " + name);
        boolean negative = literal.startsWith("-");
        String digits = (negative || literal.startsWith("+")) ? literal.substring(1) : literal;
        long value = digits.regionMatches(true, 0, "0x", 0, 2)
                ? Long.parseUnsignedLong(digits.substring(2), 16)
                : Long.parseUnsignedLong(digits);
        return negative ? -value : value;
    }

    private static long n(String text) {
        return Long.parseLong(text);
    }

    private static MethodHandle method(Class<?> guest, String name, Class<?> result, int arity)
            throws ReflectiveOperationException {
        var args = new Class<?>[arity];
        java.util.Arrays.fill(args, long.class);
        return MethodHandles.publicLookup().findStatic(guest, name, MethodType.methodType(result, args));
    }

    private static long str(DataHeap heap, String name) {
        byte[] bytes = (name + '\0').getBytes(StandardCharsets.ISO_8859_1);
        long address = DataHeap.calloc(bytes.length, 0);
        if (address == 0)
            throw new OutOfMemoryError("HolyC kernel symbol name");
        MemorySegment.copy(MemorySegment.ofArray(bytes), 0, heap.allocation(address), 0, bytes.length);
        return address;
    }

    private static long abiClass(Map<String, Long> types, MethodHandle scalar, AbiType type)
            throws Throwable {
        var handle = types.get(type.name());
        if (handle == null) {
            // The native ABI dump uses RT_PTR for many scalar pointees.
            // Recover their real base type from the canonical name.
            long raw = switch (type.name()) {
                case "I0" -> -2L;
                case "U0" -> -1L;
                case "I8", "I8i" -> 1L;
                case "U8", "U8i" -> 2L;
                case "I16", "I16i" -> 3L;
                case "U16", "U16i" -> 4L;
                case "I32", "I32i" -> 5L;
                case "U32", "U32i" -> 6L;
                case "I64", "I64i" -> 7L;
                case "U64", "U64i", "Bool" -> 8L;
                case "F64" -> 10L;
                default -> type.raw();
            };
            handle = (long) scalar.invokeExact(raw);
        }
        return handle;
    }

    static Map<String, Long> bind(Class<?> guest, DataHeap heap, long cc) throws Throwable {
        Class<?> typesUnit = Class.forName("HolyCKernelTypes", true, guest.getClassLoader());
        var declare = method(typesUnit, "JvmKernelDeclareType", long.class, 4);
        var scalar = method(typesUnit, "JvmKernelScalar", long.class, 1);
        var add = method(typesUnit, "JvmKernelAddMember", long.class, 9);
        var firstDim = method(typesUnit, "JvmKernelFirstDim", long.class, 1);
        var addDim = method(typesUnit, "JvmKernelAddDim", long.class, 3);
        var setBase = method(typesUnit, "JvmKernelSetBase", void.class, 2);
        var attach = Image.GRAPH.callbacks().isEmpty()
                ? null
                : method(typesUnit, "JvmKernelCallback", long.class, 3);
        var arg = attach == null ? null : method(typesUnit, "JvmKernelCallbackArg", void.class, 3);
        var ids = new LinkedHashMap<String, Long>();
        var graph = Image.GRAPH.types();
        for (var type : graph.values()) {
            if (PRIMITIVES.contains(type.name()))
                continue;
            long name = str(heap, type.name());
            try {
                long handle = (long) declare.invokeExact(cc, name, type.size(), type.raw());
                if (handle == 0)
                    throw new IllegalStateException("Could not declare HolyC kernel type");
                ids.put(type.name(), handle);
            } finally {
                DataHeap.free(name);
            }
        }
        for (var type : graph.values()) {
            Long owner = ids.get(type.name());
            if (owner == null)
                continue;
            var names = new java.util.HashSet<String>();
            for (var field : type.fields()) {
                // Native MemberFind returns the first matching padding name.
                if (!names.add(field.name())) {
                    if (!Set.of("pad", "reserved", "_anon_").contains(field.name()))
                        throw new IllegalStateException(
                                "Duplicate kernel field " + type.name() + "." + field.name());
                    continue;
                }
                // In the native table a callback field also carries a function
                // prototype. Preserve its pointer/layout; callable linking has
                // to import that prototype separately rather than guess it.
                long target = ids.getOrDefault(field.type(), 0L);
                if (target == 0 && field.raw() != 9)
                    target = (long) scalar.invokeExact(field.raw());
                if (target == 0) {
                    if (field.raw() == 9 && PRIMITIVES.contains(field.type())) {
                        target = (long) scalar.invokeExact(7L); // native register-view alias, layout only
                    } else {
                        continue; // a forward or non-scalar type not present in this image
                    }
                }
                var head = field.dims().get(0);
                long name = str(heap, field.name());
                long member;
                try {
                    member = (long) add.invokeExact(cc, (long) owner, target, name, field.stars(),
                            field.offset(), field.bytes(), head.total(), head.count());
                } catch (Throwable ex) {
                    throw new IllegalStateException(type.name() + "." + field.name(), ex);
                } finally {
                    DataHeap.free(name);
                }
                var callback = Image.GRAPH.callbacks().get(type.name() + "." + field.name());
                if (callback != null) {
                    long result = abiClass(ids, scalar, callback.result());
                    long[] arguments = new long[callback.args().size()];
                    boolean known = result != 0;
                    for (int i = 0; i < arguments.length; i++) {
                        arguments[i] = abiClass(ids, scalar, callback.args().get(i));
                        known &= arguments[i] != 0;
                    }
                    if (known) {
                        long fn = (long) attach.invokeExact(member, result, callback.result().stars());
                        for (int i = 0; i < arguments.length; i++)
                            arg.invokeExact(fn, arguments[i], callback.args().get(i).stars());
                    }
                }
                long dimension = (long) firstDim.invokeExact(member);
                for (var d : field.dims().subList(1, field.dims().size()))
                    dimension = (long) addDim.invokeExact(dimension, d.count(), d.total());
            }
        }
        for (var type : graph.values()) {
            Long owner = ids.get(type.name()), base = ids.get(type.base());
            if (owner != null && base != null)
                setBase.invokeExact((long) owner, (long) base);
        }
        bindLiterals(guest, heap, defineTable(heap, cc), literals());
        if (Boolean.getBoolean("hcrt.verifyKernelTypes"))
            verify(typesUnit, heap, ids);
        return ids;
    }

    static long defineTable(DataHeap heap, long cc) {
        return heap.load(cc + memberOffset("CCmpCtrl", "htc")
                        + memberOffset("CLexHashTableContext", "define_hash_table"),
                8);
    }

    static Map<String, String> literals() {
        return Image.GRAPH.literals();
    }

    static void bindLiterals(Class<?> guest, DataHeap heap, long table, Map<String, String> literals)
            throws Throwable {
        Class<?> typesUnit = Class.forName("HolyCKernelTypes", true, guest.getClassLoader());
        var literal = method(typesUnit, "JvmKernelBindLiteral", void.class, 3);
        for (var item : literals.entrySet()) {
            long name = str(heap, item.getKey()), value = 0;
            try {
                value = str(heap, item.getValue());
                literal.invokeExact(table, name, value);
            } finally {
                DataHeap.free(name);
                if (value != 0)
                    DataHeap.free(value);
            }
        }
    }

    private static void verify(Class<?> unit, DataHeap heap, Map<String, Long> ids) throws Throwable {
        var inspect = method(unit, "JvmKernelInspectMember", long.class, 3);
        int checked = 0;
        for (var typeName : List.of("CTask", "CDC", "CDoc")) {
            Type t = Image.GRAPH.types().get(typeName);
            long owner = ids.get(typeName);
            var seen = new java.util.HashSet<String>();
            for (var f : t.fields()) {
                if (!seen.add(f.name()))
                    continue;
                long name = str(heap, f.name());
                try {
                    long[] expected = {f.offset(), f.bytes(), f.stars(), f.dims().get(0).total()};
                    for (int i = 0; i < expected.length; i++)
                        if ((long) inspect.invokeExact(owner, name, (long) i) != expected[i])
                            throw new AssertionError("Native/JVM class member mismatch: " + typeName + "."
                                    + f.name() + " property " + i);
                    checked++;
                } finally {
                    DataHeap.free(name);
                }
            }
        }
        System.err.printf(
                "Kernel type graph: %d real layouts; %d native/JVM CTask, CDC and CDoc members matched.%n",
                ids.size(), checked);
    }
}
