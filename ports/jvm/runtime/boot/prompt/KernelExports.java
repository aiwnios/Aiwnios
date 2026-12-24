package aiwnios.runtime;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Modifier;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import aiwnios.runtime.LiveDataMemory.Checked.Shape;

/** The native boot hash table provides types, never targets. Only explicit
 * managed capabilities and reviewed, dedicated AIR modules can supply code.
 * In particular, never reflect over the entire boot image to find a name. */
final class KernelExports {
    record Type(String name, int depth, int raw, int flags, boolean zeroDefault, Long scalarDefault) {
        static Type parse(String value, boolean arg) {
            var f = value.split(":", -1);
            if (f.length != (arg ? 6 : 3))
                throw new IllegalStateException("Malformed HCRT type " + value);
            int depth = Integer.parseInt(f[1]), raw = Integer.parseInt(f[2]);
            int flags = arg ? Integer.parseInt(f[3]) : 0;
            Long scalar = arg && !f[5].equals("-") ? Long.parseLong(f[5]) : null;
            boolean zero = arg && f[4].equals("1");
            if (scalar != null
                    && (depth != 0 || raw < 1 || raw == 9 || raw > 10 || (flags & 1) == 0
                            || (scalar == 0) != zero))
                throw new IllegalStateException("Invalid HCRT scalar default " + value);
            return new Type(f[0], depth, raw, flags, zero, scalar);
        }

        Class<?> carrier() {
            if (depth > 0)
                return long.class;
            return switch (raw) {
                case -1, -2 -> void.class;
                case 10 -> double.class;
                default -> long.class;
            };
        }
    }

    record Prototype(String name, long hashFlags, int flags, boolean hasCode, Type result, List<Type> args) {
        boolean variadic() {
            return (flags & 0x4000) != 0;
        }

        MethodType descriptor() {
            return MethodType.methodType(result.carrier(), args.stream().map(Type::carrier).toList());
        }

        Map<Integer, Long> defaults() {
            var defaults = new LinkedHashMap<Integer, Long>();
            for (int i = 0; i < args.size(); i++) {
                var arg = args.get(i);
                if (!callback(arg) && (arg.flags() & (2 | 4 | 8 | 16)) != 0)
                    throw new IllegalStateException("HCRT export needs an explicit adapter: " + name);
                if (arg.scalarDefault() != null)
                    defaults.put(i, arg.scalarDefault());
                else if (arg.zeroDefault())
                    defaults.put(i, 0L);
                else if ((arg.flags() & 1) != 0)
                    throw new IllegalStateException(
                            "HCRT export has an unsupported pointer default: " + name);
            }
            return Map.copyOf(defaults);
        }

        Map<Integer, Long> kernelDefaults() {
            var defaults = new LinkedHashMap<Integer, Long>();
            for (int i = 0; i < args.size(); i++) {
                var arg = args.get(i);
                if (arg.scalarDefault() != null)
                    defaults.put(i, arg.scalarDefault());
                else if ((arg.flags() & 1) != 0)
                    defaults.put(i, 0L);
            }
            return Map.copyOf(defaults);
        }
    }

    record Target(Prototype signature, MethodHandle handle, boolean checksRecords) {
        Target(Prototype signature, MethodHandle handle) {
            this(signature, handle, false);
        }
    }

    private static final Map<String, Prototype> FUNCTIONS = load();

    /** Short printable string-literal defaults of HCRT pointer arguments.
     * Native addresses cannot cross the image boundary; the literal text can. */
    private static final Map<String, Map<Integer, String>> STRING_DEFAULTS = loadStringDefaults();

    private static Map<String, Map<Integer, String>> loadStringDefaults() {
        var result = new java.util.HashMap<String, Map<Integer, String>>();
        try (var in = KernelExports.class.getResourceAsStream("/hcrt-string-defaults.tsv")) {
            if (in == null)
                return Map.of(); // compatible with older images
            try (var lines = new BufferedReader(new InputStreamReader(in, StandardCharsets.US_ASCII))) {
                if (!"AIWNIOS-HCRT-STRING-DEFAULTS-1".equals(lines.readLine()))
                    throw new IllegalStateException("Unexpected HCRT string default manifest");
                String line;
                while ((line = lines.readLine()) != null) {
                    var fields = line.split("\t", -1);
                    if (fields.length != 3 || !FUNCTIONS.containsKey(fields[0])
                            || !fields[1].matches("[0-9]+")
                            || fields[2].isEmpty() || fields[2].length() > 255
                            || !fields[2].chars().allMatch(c -> c >= 0x20 && c <= 0x7e))
                        throw new IllegalStateException("Malformed HCRT string default");
                    var fn = FUNCTIONS.get(fields[0]);
                    int index = Integer.parseInt(fields[1]);
                    if (index >= fn.args().size() || fn.args().get(index).depth() != 1
                            || fn.args().get(index).raw() != 2)
                        throw new IllegalStateException("Invalid HCRT string default target: " + line);
                    if (result.computeIfAbsent(fields[0], k -> new java.util.HashMap<>())
                            .putIfAbsent(index, fields[2]) != null)
                        throw new IllegalStateException("Duplicate HCRT string default: " + line);
                }
            }
        } catch (IOException e) {
            throw new IllegalStateException("Cannot read HCRT string defaults", e);
        }
        for (var entry : result.entrySet())
            entry.setValue(Map.copyOf(entry.getValue()));
        return Map.copyOf(result);
    }

    static String stringDefault(String name, int index) {
        var defaults = STRING_DEFAULTS.get(name);
        return defaults == null ? null : defaults.get(index);
    }

    private static Map<String, Prototype> load() {
        var functions = new LinkedHashMap<String, Prototype>();
        try (var in = KernelExports.class.getResourceAsStream("/hcrt-functions.tsv")) {
            if (in == null)
                throw new IllegalStateException("Missing HCRT function ABI");
            try (var lines = new BufferedReader(new InputStreamReader(in, StandardCharsets.US_ASCII))) {
                if (!"AIWNIOS-HCRT-FUNCTIONS-2".equals(lines.readLine()))
                    throw new IllegalStateException("Unexpected HCRT function ABI");
                String line;
                while ((line = lines.readLine()) != null) {
                    var fields = line.split("\t", -1);
                    if (fields.length < 6 || fields.length != Integer.parseInt(fields[3]) + 6
                            || functions.size() >= 16384 || line.length() > 4096)
                        throw new IllegalStateException("Invalid HCRT row");
                    var args = new ArrayList<Type>();
                    for (int i = 6; i < fields.length; i++)
                        args.add(Type.parse(fields[i], true));
                    var fn = new Prototype(fields[0], Long.parseLong(fields[1]), Integer.parseInt(fields[2]),
                            fields[4].equals("1"), Type.parse(fields[5], false), List.copyOf(args));
                    if (functions.putIfAbsent(fn.name(), fn) != null)
                        throw new IllegalStateException("Duplicate HCRT function " + fn.name());
                }
            }
        } catch (IOException e) {
            throw new IllegalStateException("Cannot read HCRT function ABI", e);
        }
        return Map.copyOf(functions);
    }

    static Prototype signature(String name) {
        return signature(name, false);
    }

    static Prototype signature(String name, boolean variadic) {
        var fn = FUNCTIONS.get(name);
        // HTF_PRIVATE, HTF_UNRESOLVED, Ff_DOT_DOT_DOT and Ff_INTERRUPT.
        if (fn == null || !fn.hasCode() || (fn.hashFlags() & 0x40800000) != 0 || (fn.flags() & 0x100) != 0
                || ((fn.flags() & 0x4000) != 0) != variadic || fn.args().size() > 16)
            throw new IllegalStateException("Not a callable HCRT symbol: " + name);
        return fn;
    }

    static Target target(String name, MethodHandle handle) {
        return target(name, handle, false);
    }

    private static Target target(String name, MethodHandle handle, boolean checksRecords) {
        var fn = signature(name);
        if (!fn.descriptor().equals(handle.type()))
            throw new IllegalStateException("HCRT descriptor mismatch for " + name + ": " + handle.type()
                    + ", expected " + fn.descriptor());
        if (handle.type().returnType() == void.class)
            handle = MethodHandles.filterReturnValue(handle, MethodHandles.constant(long.class, 0L));
        return new Target(fn, handle, checksRecords);
    }

    /** Load only entries explicitly emitted into the image manifest. Existing
     * checked host or HCRT bindings take precedence over automatic exports. */
    static List<Target> automatic(ClassLoader loader, java.util.Set<String> existing)
            throws ReflectiveOperationException {
        return automatic(loader, existing, null);
    }

    static List<Target> automatic(ClassLoader loader, java.util.Set<String> existing, GuestSymbols symbols)
            throws ReflectiveOperationException {
        var list = new ArrayList<Target>();
        var seen = new java.util.HashSet<String>();
        try (var in = KernelExports.class.getResourceAsStream("/hcrt-auto.tsv")) {
            if (in == null)
                return List.of(); // compatible with pre-automatic images
            try (var lines = new BufferedReader(new InputStreamReader(in, StandardCharsets.US_ASCII))) {
                if (!"AIWNIOS-HCRT-AUTO-1".equals(lines.readLine()))
                    throw new IllegalStateException("Unexpected automatic HCRT manifest");
                for (String line; (line = lines.readLine()) != null;) {
                    var fields = line.split("\t", -1);
                    if (line.length() > 4096 || fields.length != 4
                            || !fields[0].matches("[A-Za-z_][A-Za-z_0-9]*")
                            || !FUNCTIONS.containsKey(fields[0]) || !seen.add(fields[0]))
                        throw new IllegalStateException("Malformed automatic HCRT manifest");
                    String name = fields[0];
                    var memory = HcrtSymbols.MEMORY.get(name);
                    if (fields[2].equals("emitted") && fields[3].startsWith("heap:")) {
                        if (memory != null)
                            throw new IllegalStateException("Rebound memory import: " + name);
                        if (symbols != null && !existing.contains(name))
                            list.add(BoundedLinks.bind(loader, signature(name), fields[1], fields[3]));
                        continue;
                    }
                    if (!fields[2].equals("emitted")) {
                        if (!fields[1].equals("-")
                                || !List.of("not-emitted", "blocked-dependency", "compiler-rejected",
                                                "host-provided", "host-required", "virtual-or-out-of-scope")
                                        .contains(fields[2]))
                            throw new IllegalStateException("Invalid automatic HCRT state: " + name);
                        if (memory == null)
                            continue;
                        if (!fields[2].equals("host-provided"))
                            throw new IllegalStateException("Missing native memory import: " + name);
                    } else if (memory != null)
                        throw new IllegalStateException("Rebound memory import: " + name);
                    String owner = fields[1];
                    boolean variadic = FUNCTIONS.get(name).variadic();
                    var fn = signature(name, variadic);
                    if ((memory == null && !owner.equals("HcrtAuto_" + name))
                            || (!autoScalar(fn.result()) && fn.result().depth() != 1
                                    && fn.result().carrier() != void.class)
                            || (fn.flags() & 0x3f00) != 0
                            || variadic && (fn.args().size() > 14 || fn.result().depth() != 0))
                        throw new IllegalStateException("Invalid automatic HCRT binding: " + name);
                    var globals = symbols == null ? Map.<String, LiveDataMemory.Checked.Global>of()
                                                  : symbols.imports(name);
                    if (globals == null || symbols == null && fields[3].startsWith("data:"))
                        continue;
                    var plan = checkedPlan(fn, memory == null ? fields[3] : memory, globals);
                    if (existing.contains(name))
                        continue;
                    // A host primitive is admitted only by the sealed Cmp
                    // prototype. No method/owner comes from the environment TSV.
                    var klass = memory == null ? Class.forName(owner, false, loader)
                                               : LiveDataMemory.Checked.Memory.class;
                    var bodyType = variadic ? fn.descriptor().appendParameterTypes(long.class, long.class)
                                            : fn.descriptor();
                    var callType =
                            variadic ? fn.descriptor().appendParameterTypes(long[].class) : fn.descriptor();
                    var handle = MethodHandles.publicLookup().findStatic(klass, name, bodyType);
                    if (plan != null) {
                        var call = MethodHandles.lookup().findStatic(KernelExports.class, "checked",
                                MethodType.methodType(
                                        Object.class, MethodHandle.class, CheckedPlan.class, Object[].class));
                        handle = MethodHandles.insertArguments(call, 0, handle, plan)
                                         .asCollector(Object[].class, callType.parameterCount())
                                         .asType(callType);
                    }
                    if (variadic) {
                        if (handle.type().returnType() == void.class)
                            handle = MethodHandles.filterReturnValue(
                                    handle, MethodHandles.constant(long.class, 0L));
                        list.add(new Target(fn, handle));
                    } else
                        list.add(target(name, handle));
                }
                if (!seen.equals(FUNCTIONS.keySet()))
                    throw new IllegalStateException("Incomplete automatic HCRT manifest");
            }
        } catch (IOException e) {
            throw new IllegalStateException("Cannot read automatic HCRT manifest", e);
        }
        return List.copyOf(list);
    }

    private static boolean callback(Type arg) {
        return arg.flags() == 8 && arg.depth() == 1 && arg.raw() == 7;
    }

    static boolean takesCallback(String name) {
        var fn = FUNCTIONS.get(name);
        return fn != null && fn.args().stream().anyMatch(KernelExports::callback);
    }

    private record
            CheckedPlan(long[] widths, Shape[] types, Map<String, LiveDataMemory.Checked.Global> globals,
                    long resultWidth, boolean variadic, boolean hasVectors, Map<Integer, String> callbacks,
                    boolean owned, boolean canFree, boolean canSize) {}

    private static Object checked(MethodHandle target, CheckedPlan plan, Object[] args) throws Throwable {
        try (var pending = plan.owned() ? PromptHost.beginOwnedResult() : null;
                var scope = new LiveDataMemory.Checked.Scope(
                        plan.widths(), args, plan.types(), plan.globals(), pending)) {
            if (plan.canFree() || plan.canSize())
                scope.bindHeap(PromptHost.heapAccess(plan.canFree(), plan.canSize()));
            if (plan.variadic()) {
                // fixed arguments are already typed and checked. Only this
                // adapter supplies the count and scoped argv, never the caller.
                int fixed = plan.widths().length;
                long[] words = (long[]) args[fixed];
                args = java.util.Arrays.copyOf(args, fixed + 2);
                args[fixed] = (long) words.length;
                args[fixed + 1] = scope.pack(words);
            }
            for (var entry : plan.callbacks().entrySet()) {
                long token = (long) args[entry.getKey()];
                String key = entry.getValue();
                scope.bindCallback(token, key, PromptHost.imageCallback(token, key));
            }
            Object value = target.invokeWithArguments(args);
            if (plan.owned()) {
                scope.ownedResult((long) value, plan.resultWidth());
                return value;
            }
            if (plan.resultWidth() == 0)
                return value;
            long p = (long) value;
            return LiveDataMemory.Checked.borrowResult(p, p, plan.resultWidth());
        } catch (IndexOutOfBoundsException | IllegalStateException | IllegalArgumentException bad) {
            if (plan.owned())
                throw new PromptHost.SourceFailure("Guest allocation: " + bad.getMessage());
            if (plan.canFree() || plan.canSize())
                throw new PromptHost.SourceFailure("Guest heap: " + bad.getMessage());
            if (!plan.callbacks().isEmpty())
                throw new PromptHost.SourceFailure("Guest callback: " + bad.getMessage());
            if (plan.hasVectors())
                throw new PromptHost.SourceFailure("Guest varargs: " + bad.getMessage());
            if (!plan.globals().isEmpty())
                throw new PromptHost.SourceFailure("Guest data: " + bad.getMessage());
            if (plan.types() == null)
                throw bad;
            throw new PromptHost.SourceFailure("Guest graph: " + bad.getMessage());
        } catch (StackOverflowError recursion) {
            if (plan.types() == null)
                throw recursion;
            throw new PromptHost.SourceFailure("Guest graph nesting limit");
        }
    }

    // Recompute the checked operand shape from the image ABI. The generator
    // cannot widen the authorized range by changing a policy string.
    private static long pointee(Type type) {
        return switch (type.raw()) {
            case 1, 2 -> 1;
            case 3, 4 -> 2;
            case 5, 6 -> 4;
            case 7, 8, 10 -> 8;
            case 9 -> KernelTypes.checkedLayout(type.name()).width;
            default -> throw new IllegalStateException("Unsupported pointer layout: " + type.name());
        };
    }

    private static CheckedPlan checkedPlan(
            Prototype fn, String closure, Map<String, LiveDataMemory.Checked.Global> globals) {
        long[] widths = new long[fn.args().size()];
        Shape[] types = new Shape[widths.length];
        var callbacks = new LinkedHashMap<Integer, String>();
        boolean hasPointers = false, graph = false, cursor = false;
        for (int i = 0; i < widths.length; i++) {
            Type arg = fn.args().get(i);
            if (callback(arg)) {
                callbacks.put(i, "");
                continue;
            }
            if ((arg.flags() & 30) != 0)
                throw new IllegalStateException("Unsupported argument: " + fn.name());
            if (autoScalar(arg))
                continue;
            if (arg.depth() == 2 && widths.length == 1 && arg.raw() >= 1 && arg.raw() <= 10) {
                // AIR proved a read-only word fed back to this cursor.
                var slot = new Shape(8);
                slot.fields.put(0L, slot);
                types[i] = slot;
                widths[i] = 8;
                cursor = graph = hasPointers = true;
                continue;
            }
            if (arg.depth() != 1)
                throw new IllegalStateException("Unsupported pointer: " + fn.name());
            widths[i] = pointee(arg);
            if (arg.raw() == 9 && KernelTypes.hasDataLinks(arg.name())) {
                types[i] = KernelTypes.checkedLayout(arg.name());
                graph = true;
            }
            hasPointers = true;
        }
        fn.defaults();
        String prefix = cursor ? "cursor:" : graph ? "graph:" : "checked:";
        long resultWidth = fn.result().depth() == 1 ? pointee(fn.result()) : 0;
        if (resultWidth > 65536)
            throw new IllegalStateException("Oversized guest result");
        if (cursor && resultWidth != 0)
            throw new IllegalStateException("Cursor result cannot escape");
        // A non-variadic entry point can have a variadic callee. Its checked
        // scope starts empty and grants only the compiler's outgoing vectors.
        boolean hasVectors = fn.variadic();
        for (String name : closure.substring(closure.lastIndexOf(';') + 1).split(",")) {
            var dependency = FUNCTIONS.get(name);
            if (dependency != null && dependency.variadic())
                hasVectors = true;
        }
        boolean checked =
                hasPointers || !callbacks.isEmpty() || !globals.isEmpty() || resultWidth != 0 || hasVectors;
        if (!globals.isEmpty())
            prefix = "data:" + prefix;
        String policy = checked ? prefix
                        + java.util.Arrays.stream(widths)
                                  .mapToObj(Long::toString)
                                  .collect(java.util.stream.Collectors.joining(","))
                        + ";"
                                : "";
        if (fn.variadic())
            policy += "argv;";
        boolean owned = resultWidth != 0 && !hasPointers && globals.isEmpty() && callbacks.isEmpty()
                && !hasVectors && closure.equals(policy + "owned:" + resultWidth + ";" + fn.name());
        if (resultWidth != 0)
            policy += (owned ? "owned:" : "borrow:") + resultWidth + ";";
        if (!callbacks.isEmpty()) {
            policy += "callback:";
            for (var entry : callbacks.entrySet()) {
                policy += entry.getKey() + "=";
                int end = closure.indexOf(
                        entry.getKey().equals(callbacks.lastEntry().getKey()) ? ';' : ',', policy.length());
                if (end < 0)
                    throw new IllegalStateException("Missing callback ABI: " + fn.name());
                String key = closure.substring(policy.length(), end);
                if (!key.matches(
                            "callback_(?:v|[1-8]|10)(?:(?:_p?(?:[1-8]|10)){0,16}|(?:_(?:[1-8]|10)){0,14}_va)"))
                    throw new IllegalStateException("Invalid callback ABI: " + fn.name());
                entry.setValue(key);
                policy += key + closure.charAt(end);
            }
        }
        boolean canFree = false, canSize = false;
        if (closure.startsWith(policy + "heap:")) {
            int end = closure.indexOf(';', policy.length());
            if (!hasPointers || owned || end < 0)
                throw new IllegalStateException("Invalid heap policy: " + fn.name());
            String effects = closure.substring(policy.length() + 5, end);
            switch (effects) {
                case "Free" -> canFree = true;
                case "MSize" -> canSize = true;
                case "Free,MSize" -> {
                    if (cursor)
                        throw new IllegalStateException("Multiple cursor imports: " + fn.name());
                    canFree = canSize = true;
                }
                default -> throw new IllegalStateException("Unknown heap import: " + fn.name());
            }
            policy += "heap:" + effects + ";";
        }
        if (!closure.startsWith(policy)
                || !closure.substring(policy.length()).matches("(?:[A-Za-z_][A-Za-z_0-9]*,)*" + fn.name()))
            throw new IllegalStateException("Incorrect automatic policy: " + fn.name());
        return checked ? new CheckedPlan(widths, graph ? types : null, globals, resultWidth, fn.variadic(),
                                 hasVectors, Map.copyOf(callbacks), owned, canFree, canSize)
                       : null;
    }

    private static boolean autoScalar(Type type) {
        return type.depth() == 0 && type.raw() >= 1 && type.raw() <= 10 && type.raw() != 9;
    }

    private static long record(long size, long address) {
        if (!DataHeap.currentOwner().containsRange(address, size))
            throw new IndexOutOfBoundsException("HCRT record outside owned guest storage");
        return address;
    }

    private static long optionalRecord(long size, long address) {
        return address == 0 ? 0 : record(size, address);
    }

    private static MethodHandle storage(Prototype fn, MethodHandle handle)
            throws ReflectiveOperationException {
        return handle;
    }

    private static IndexOutOfBoundsException invalidVector() {
        return new IndexOutOfBoundsException("HCRT record outside live guest storage");
    }

    private static void vectorRange(long bytes, long a) {
        if (!DataHeap.containsRangeActive(a, bytes))
            throw invalidVector();
    }

    private static void vectorRange(long bytes, long a, long b) {
        if (!DataHeap.containsPairActive(a, b, bytes))
            throw invalidVector();
    }

    private static void vectorRange(long bytes, long a, long b, long c) {
        if (!DataHeap.containsTripleActive(a, b, c, bytes))
            throw invalidVector();
    }

    private static MethodHandle vector(Prototype fn, MethodHandle handle)
            throws ReflectiveOperationException {
        return handle;
    }

    static List<Target> desktop(ClassLoader loader, Class<?> raster) throws Throwable {
        var targets = new TreeMap<String, Target>();
        var lookup = MethodHandles.publicLookup();
        var check = lookup.findStatic(Class.forName("aiwnios.runtime.HcrtMatrix", false, loader), "checked",
                MethodType.methodType(MethodHandle.class, String.class, MethodHandle.class));
        for (String owner : List.of("HcrtMatrixRotation", "HcrtMatrixProduct", "HcrtGameMath",
                     "HcrtGameStorage", "HcrtVectorMath")) {
            for (var m : Class.forName(owner, false, loader).getDeclaredMethods()) {
                var name = m.getName();
                if (!Modifier.isPublic(m.getModifiers()) || !Modifier.isStatic(m.getModifiers())
                        || name.equals("MatrixDCBytes"))
                    continue;
                var h = lookup.unreflect(m);
                boolean checksRecords = owner.equals("HcrtVectorMath");
                if (owner.startsWith("HcrtMatrix"))
                    h = (MethodHandle) check.invokeExact(name, h);
                else if (owner.equals("HcrtGameStorage"))
                    h = storage(signature(name), h);
                else if (checksRecords)
                    h = vector(signature(name), h);
                else {
                    var fn = signature(name);
                    if (fn.result().depth() != 0 || fn.args().stream().anyMatch(a -> a.depth() != 0))
                        throw new IllegalStateException("Non-scalar method in the HCRT math module: " + name);
                }
                if (targets.putIfAbsent(name, target(name, h, checksRecords)) != null)
                    throw new IllegalStateException("Duplicate HCRT export: " + name);
            }
        }
        for (String name : List.of("RandI16", "RandU32", "RandI64", "RandU64", "Rand"))
            targets.put(name, target(name, lookup.findStatic(raster, name, signature(name).descriptor())));
        return List.copyOf(targets.values());
    }

    static List<Target> raster(ClassLoader loader) throws ReflectiveOperationException {
        var lookup = MethodHandles.publicLookup();
        var guard = lookup.findStatic(Class.forName("aiwnios.runtime.HcrtRaster", false, loader), "checked",
                MethodType.methodType(MethodHandle.class, String.class, MethodHandle.class));
        var methods = Map.of("HcrtRasterClip", List.of("GrClamp"), "HcrtRasterDCClip", List.of("DCClipLine"),
                "HcrtRasterTriangle", List.of("GrFillTri0"), "HcrtRasterMesh",
                List.of("GrFillPoly3", "Gr3Mesh"), "HcrtRasterRectangle", List.of("GrRect3"),
                "HcrtCompiledGraphics", List.of("GrRect", "DCTransform", "ScanMsg"), "HcrtCompiledTask",
                List.of("Seed"), "HcrtGameInput", List.of("GetKey"), "HcrtRaster3D",
                List.of("Line", "GrLine3", "GrLineFat3", "GrPlot3", "GrPlot3B", "GrBlot", "GrBlot3",
                        "GrFillCircle", "GrFillSemiCircle", "GrPlot", "GrPeek", "GrHLine", "GrVLine"));
        var result = new TreeMap<String, Target>();
        // The entire input module has a checked ABI.
        var groups = new TreeMap<>(methods);
        groups.put("HcrtGameMessages", List.of("GetMsg", "FlushMsgs"));
        groups.put("HcrtKeyScan", List.of("ScanChar"));
        for (var group : groups.entrySet()) {
            var owner = Class.forName(group.getKey(), false, loader);
            for (String name : group.getValue()) {
                var method = lookup.findStatic(owner, name, signature(name).descriptor());
                try {
                    result.put(name, target(name, (MethodHandle) guard.invokeExact(name, method)));
                } catch (ReflectiveOperationException ex) {
                    throw ex;
                } catch (RuntimeException | Error ex) {
                    throw ex;
                } catch (Throwable ex) {
                    throw new IllegalStateException("Could not validate raster binding " + name, ex);
                }
            }
        }
        // The build selects original public HCRT bodies. Discover their
        // descriptors here; never publish an unreviewed pointer signature.
        for (String owner : List.of("HcrtDrawing", "HcrtPolar")) {
            for (var method : Class.forName(owner, false, loader).getDeclaredMethods()) {
                var name = method.getName();
                if (!Modifier.isPublic(method.getModifiers()) || !Modifier.isStatic(method.getModifiers())
                        || !FUNCTIONS.containsKey(name) || name.startsWith("Sprite")
                        || (!name.startsWith("Gr") && !name.startsWith("DC") && owner.equals("HcrtDrawing"))
                        || name.startsWith("GrRayLen") || name.equals("GrFloodFillRay"))
                    continue;
                try {
                    var h = lookup.unreflect(method);
                    result.put(name, target(name, (MethodHandle) guard.invokeExact(name, h)));
                } catch (ReflectiveOperationException ex) {
                    throw ex;
                } catch (RuntimeException | Error ex) {
                    throw ex;
                } catch (Throwable ex) {
                    throw new IllegalStateException("Could not validate drawing binding " + name, ex);
                }
            }
        }
        var host = Class.forName("aiwnios.runtime.HcrtRaster", false, loader);
        result.put("Arg", target("Arg", lookup.findStatic(host, "argument", signature("Arg").descriptor())));
        for (var method : Class.forName("HcrtGameModal", false, loader).getDeclaredMethods()) {
            String name = method.getName();
            if (Modifier.isStatic(method.getModifiers()) && Modifier.isPublic(method.getModifiers())
                    && FUNCTIONS.containsKey(name))
                result.put(name, target(name, lookup.unreflect(method)));
        }
        var graphics = Class.forName("aiwnios.runtime.HcrtGraphics", false, loader);
        for (var service :
                Map.of("PopUp1", "popupOne", "PopUp2", "popupTwo", "PrintI", "printInteger", "PrintF",
                           "printFloat")
                        .entrySet()) {
            String name = service.getKey();
            result.put(name,
                    target(name,
                            lookup.findStatic(graphics, service.getValue(), signature(name).descriptor())));
        }
        return List.copyOf(result.values());
    }

    static List<Target> sprites(ClassLoader loader) throws ReflectiveOperationException {
        var lookup = MethodHandles.publicLookup();
        var owner = Class.forName("HcrtSpriteRaster", false, loader);
        var guard = lookup.findStatic(Class.forName("aiwnios.runtime.HcrtSprite", false, loader), "checked",
                MethodType.methodType(MethodHandle.class, MethodHandle.class));
        var result = new ArrayList<Target>();
        for (String name : List.of("Sprite3", "Sprite3B")) {
            var method = lookup.findStatic(owner, name, signature(name).descriptor());
            try {
                result.add(target(name, (MethodHandle) guard.invokeExact(method)));
            } catch (ReflectiveOperationException ex) {
                throw ex;
            } catch (RuntimeException | Error ex) {
                throw ex;
            } catch (Throwable ex) {
                throw new IllegalStateException("Could not validate sprite binding " + name, ex);
            }
        }
        var rotation = lookup.findStatic(Class.forName("aiwnios.runtime.HcrtSprite", false, loader),
                "checkedRotation",
                MethodType.methodType(MethodHandle.class, String.class, MethodHandle.class));
        for (var method : Class.forName("HcrtDrawing", false, loader).getDeclaredMethods()) {
            String name = method.getName();
            if (!name.startsWith("Sprite3") || !FUNCTIONS.containsKey(name))
                continue;
            try {
                result.add(target(name, (MethodHandle) rotation.invokeExact(name, lookup.unreflect(method))));
            } catch (ReflectiveOperationException ex) {
                throw ex;
            } catch (RuntimeException | Error ex) {
                throw ex;
            } catch (Throwable ex) {
                throw new IllegalStateException("Could not validate sprite rotation " + name, ex);
            }
        }
        var edit = Class.forName("HcrtSpriteEdit", false, loader);
        var editGuard = lookup.findStatic(Class.forName("aiwnios.runtime.HcrtSprite", false, loader),
                "checkedEdit", MethodType.methodType(MethodHandle.class, String.class, MethodHandle.class));
        for (String name : List.of("SpriteSize", "SpriteTransform", "SpriteInterpolate")) {
            var method = lookup.findStatic(edit, name, signature(name).descriptor());
            try {
                result.add(target(name, (MethodHandle) editGuard.invokeExact(name, method)));
            } catch (ReflectiveOperationException ex) {
                throw ex;
            } catch (RuntimeException | Error ex) {
                throw ex;
            } catch (Throwable ex) {
                throw new IllegalStateException("Could not validate sprite edit binding " + name, ex);
            }
        }
        return List.copyOf(result);
    }

    private static long wordTruth(long value) {
        return value == 0 ? 0 : 1;
    }

    public static double arg(double x, double y) {
        return Math.atan2(y, x);
    }

    public static double log2(double x) {
        return Math.log(x) / Math.log(2.0);
    }

    public static double pow10(double x) {
        return Math.pow(10.0, x);
    }

    public static double round(double x) {
        if (!Double.isFinite(x) || x == 0.0)
            return x;
        return x > 0.0 ? Math.floor(x + 0.5) : Math.ceil(x - 0.5);
    }

    public static long bsf(long x) {
        return x == 0 ? -1L : Long.numberOfTrailingZeros(x);
    }

    public static long bsr(long x) {
        return x == 0 ? -1L : 63L - Long.numberOfLeadingZeros(x);
    }

    static List<Target> scalars() throws ReflectiveOperationException {
        var result = new ArrayList<Target>();
        var lookup = MethodHandles.publicLookup();
        var self = MethodHandles.lookup();
        for (String name : List.of("Sin", "Cos", "Tan", "ASin", "ACos", "ATan", "Exp", "Log10", "Ln", "Floor",
                     "Ceil", "MinI64", "MaxI64")) {
            String method = switch (name) {
                case "Ln" -> "log";
                case "MinI64" -> "min";
                case "MaxI64" -> "max";
                default -> name.toLowerCase(Locale.ROOT);
            };
            result.add(target(name, lookup.findStatic(Math.class, method, signature(name).descriptor())));
        }
        for (String name : List.of("Arg", "Log2", "Pow10", "Round", "Bsf", "Bsr")) {
            result.add(target(name,
                    self.findStatic(KernelExports.class, name.toLowerCase(Locale.ROOT),
                            signature(name).descriptor())));
        }
        result.add(target("BCnt",
                lookup.findStatic(Long.class, "bitCount", MethodType.methodType(int.class, long.class))
                        .asType(signature("BCnt").descriptor())));
        result.add(target("ToBool",
                self.findStatic(KernelExports.class, "wordTruth", signature("ToBool").descriptor())));
        for (String name : List.of("ToF64", "ToI64")) {
            var type = signature(name).descriptor();
            result.add(target(name,
                    MethodHandles.explicitCastArguments(MethodHandles.identity(type.returnType()), type)));
        }
        return List.copyOf(result);
    }
}
