package aiwnios.runtime;

import air.runtime.NativeCalls;
import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Optional;
import java.util.OptionalLong;

/**
 * Java runtime symbol namespace. Publication resolves typed imports and
 * registers all exports together. Call tokens are managed registry entries,
 * never addresses; data symbols are explicitly owned memory segments.
 *
 * The namespace corresponds to a runtime's program/system-symbol table,
 * not a Java classloader or an interpreter for an external executable.
 */
public final class ProgramLinker implements AutoCloseable {
    public enum Collisions { REJECT, SHADOW }

    public sealed interface Requirement permits CallType, DataType {}

    public record CallType(String signature) implements Requirement {
        public CallType {
            parse(signature);
        }
    }

    public record DataType(long minimumBytes, boolean writable) implements Requirement {
        public DataType {
            if (minimumBytes < 1)
                throw new IllegalArgumentException("Expected a positive data extent");
        }
    }

    public sealed interface Export permits Code, Data {}

    public record Code(MethodHandle target, CallType type) implements Export {
        public Code {
            Objects.requireNonNull(type, "type");
            if (!parse(type.signature()).equals(Objects.requireNonNull(target, "target").type()))
                throw new IllegalArgumentException(
                        "Method handle does not match the declared AIR call signature");
        }

        public Code(MethodHandle target, String signature) {
            this(target, new CallType(signature));
        }

        /** HolyC's ignored word result for an ordinary fixed-arity Java void adapter. */
        public static Code guestVoid(MethodHandle target, String signature) {
            if (target.type().returnType() != void.class)
                throw new IllegalArgumentException("Expected a void Java method");
            return new Code(MethodHandles.filterReturnValue(target, MethodHandles.constant(long.class, 0L)),
                    signature);
        }
    }

    public record Data(MemorySegment segment) implements Export {
        public Data {
            verifyData(segment);
        }
    }

    public record Import(String name, Requirement type, boolean deferred) {
        public Import {
            verifyName(name);
            Objects.requireNonNull(type, "type");
        }
    }

    public record Definition(String name, Map<String, Export> exports, Map<String, Import> imports) {
        public Definition {
            verifyName(name);
            exports = ordered(exports);
            imports = ordered(imports);
            if (exports.isEmpty() && imports.isEmpty())
                throw new IllegalArgumentException("Empty module definition");
        }
    }

    private static final class Entry {
        final String name;
        final Export export;
        final NativeCalls.Registration registration;
        // The owner holds the adapted Java target, never obtained from a token.
        // Dispatch snapshots it under the namespace lock so retirement can
        // revoke the registration immediately without waiting for callers.
        final NativeCalls.ManagedTarget target;
        boolean retired;

        Entry(String name, Export export) {
            this.name = name;
            this.export = export;
            target = export instanceof Code code
                    ? new NativeCalls.ManagedTarget(code.target(), code.type().signature())
                    : null;
            registration = target == null ? null : target.register();
        }
    }

    private static final class Slot {
        final Import request;
        Entry bound;

        Slot(Import request, Entry bound) {
            this.request = request;
            this.bound = bound;
        }
    }

    private final Map<String, Publication> modules = new LinkedHashMap<>();
    // Entries are oldest to newest; a new lookup prefers the latest matching symbol.
    private final Map<String, List<Entry>> names = new LinkedHashMap<>();
    private final Map<Long, Entry> tokens = new LinkedHashMap<>();
    // Only imports of a changed name may need to relink.
    private final Map<String, List<Slot>> usersByName = new LinkedHashMap<>();
    private boolean closed;

    public final class Publication implements AutoCloseable {
        private final String name;
        private final Map<String, Entry> exports;
        private final Map<String, Slot> imports;
        private boolean retired;

        private Publication(String name, Map<String, Entry> exports, Map<String, Slot> imports) {
            this.name = name;
            this.exports = exports;
            this.imports = imports;
        }

        public String name() {
            return name;
        }

        /** Its own export, regardless of which module most recently shadowed the name. */
        public long exportToken(String symbol) {
            synchronized (ProgramLinker.this) {
                live(this);
                Entry entry = exports.get(symbol);
                if (entry == null || entry.registration == null)
                    throw new IllegalArgumentException("No function export: " + symbol);
                return entry.registration.handle();
            }
        }

        /** Explicitly unresolved deferred imports have no call token. */
        public OptionalLong importToken(String alias) {
            synchronized (ProgramLinker.this) {
                Slot slot = slot(this, alias);
                if (!(slot.request.type() instanceof CallType))
                    throw new IllegalArgumentException("Not a function import: " + alias);
                return slot.bound == null ? OptionalLong.empty()
                                          : OptionalLong.of(slot.bound.registration.handle());
            }
        }

        public Optional<MemorySegment> importData(String alias) {
            synchronized (ProgramLinker.this) {
                Slot slot = slot(this, alias);
                if (!(slot.request.type() instanceof DataType type))
                    throw new IllegalArgumentException("Not a data import: " + alias);
                return data(slot.bound, type);
            }
        }

        /**
         * Resolve and acquire a linked function in one step, even while other
         * workers are publishing or retiring modules. The guest runs outside
         * the namespace lock and may recursively call or publish code.
         */
        public long invokeImport(String alias, long... rawArgs) {
            final NativeCalls.ManagedTarget call;
            synchronized (ProgramLinker.this) {
                Slot slot = slot(this, alias);
                if (!(slot.request.type() instanceof CallType))
                    throw new IllegalArgumentException("Not a function import: " + alias);
                if (slot.bound == null || slot.bound.retired)
                    throw new IllegalStateException("Unresolved function import: " + slot.request.name());
                call = slot.bound.target;
            }
            return call.invoke(rawArgs);
        }

        /**
         * Typed word-ABI view for class-data bindings in newly emitted guest code.
         * Delegate every invocation back to this slot: unloading/replacing the
         * provider must not leave a permanently captured executable handle.
         */
        public MethodHandle wordImport(String alias) {
            synchronized (ProgramLinker.this) {
                Slot s = slot(this, alias);
                if (!(s.request.type() instanceof CallType c))
                    throw new IllegalArgumentException("Not a function import: " + alias);
                MethodType exact = parse(c.signature());
                if (exact.returnType() != long.class
                        || exact.parameterList().stream().anyMatch(t -> t != long.class))
                    throw new IllegalArgumentException("Not a word function import: " + alias);
                try {
                    var dispatch =
                            MethodHandles.lookup()
                                    .findVirtual(Publication.class, "invokeImport",
                                            MethodType.methodType(long.class, String.class, long[].class))
                                    .asFixedArity()
                                    .bindTo(this);
                    return MethodHandles.insertArguments(dispatch, 0, alias)
                            .asCollector(long[].class, exact.parameterCount());
                } catch (ReflectiveOperationException impossible) {
                    throw new AssertionError(impossible);
                }
            }
        }

        @Override
        public void close() {
            synchronized (ProgramLinker.this) {
                if (!retired)
                    unpublish(this);
            }
        }
    }

    public Publication publish(Definition definition) {
        return publish(definition, Collisions.REJECT);
    }

    /**
     * Publish only after all required imports and all export ABIs can be
     * satisfied. A failed operation does not change symbol or import state.
     */
    public synchronized Publication publish(Definition definition, Collisions collisions) {
        requireOpen();
        Objects.requireNonNull(definition, "definition");
        Objects.requireNonNull(collisions, "collision policy");
        if (modules.containsKey(definition.name()))
            throw new IllegalArgumentException("Module already published: " + definition.name());
        final Map<String, Entry> prepared = new LinkedHashMap<>();
        Publication module = null;
        boolean installed = false;
        try {
            for (var symbol : definition.exports().entrySet()) {
                if (collisions == Collisions.REJECT && names.containsKey(symbol.getKey()))
                    throw new IllegalArgumentException("Export already published: " + symbol.getKey());
                if (symbol.getValue() instanceof Data data)
                    verifyData(data.segment());
                prepared.put(symbol.getKey(), new Entry(symbol.getKey(), symbol.getValue()));
            }
            final Map<String, Slot> slots = new LinkedHashMap<>();
            for (var imported : definition.imports().entrySet()) {
                Import want = imported.getValue();
                Entry match = prepared.get(want.name());
                if (match == null || !matches(match.export, want.type()))
                    match = find(want.name(), want.type());
                if (match == null && !want.deferred())
                    throw new IllegalArgumentException(
                            "Unresolved or incompatible required import: " + want.name());
                slots.put(imported.getKey(), new Slot(want, match));
            }

            module = new Publication(definition.name(), prepared, slots);
            for (Entry entry : prepared.values()) {
                names.computeIfAbsent(entry.name, key -> new ArrayList<>()).add(entry);
                if (entry.registration != null)
                    tokens.put(entry.registration.handle(), entry);
            }
            modules.put(definition.name(), module);
            for (Slot slot : slots.values())
                usersByName.computeIfAbsent(slot.request.name(), key -> new ArrayList<>()).add(slot);
            installed = true;
            for (String symbol : prepared.keySet())
                resolvePending(symbol);
            return module;
        } finally {
            if (!installed) {
                if (module != null) {
                    removeImports(module);
                    modules.remove(definition.name(), module);
                }
                for (Entry entry : prepared.values()) {
                    unlink(entry);
                    retire(entry);
                }
            }
        }
    }

    /** Look up the latest function matching this name and exact JVM AIR ABI. */
    public synchronized OptionalLong lookupToken(String name, CallType type) {
        requireOpen();
        verifyName(name);
        Entry entry = find(name, Objects.requireNonNull(type, "type"));
        return entry == null ? OptionalLong.empty() : OptionalLong.of(entry.registration.handle());
    }

    public synchronized Optional<MemorySegment> lookupData(String name, DataType type) {
        requireOpen();
        verifyName(name);
        return data(find(name, Objects.requireNonNull(type, "type")), type);
    }

    static final class InvalidCall extends IllegalArgumentException {
        @java.io.Serial private static final long serialVersionUID = 1L;

        InvalidCall() {
            super("No published function for the token and call signature");
        }
    }

    /** Invoke a token only if it is published in this namespace with this ABI. */
    public long invoke(long token, CallType type, long... rawArgs) {
        final NativeCalls.ManagedTarget call;
        synchronized (this) {
            requireOpen();
            Entry entry = tokens.get(token);
            if (entry == null || !((Code) entry.export).type().equals(type))
                throw new InvalidCall();
            call = entry.target;
        }
        return call.invoke(rawArgs);
    }

    /**
     * Capture a managed one-word entry for a later task. Do not acquire
     * it until dispatch: unload invalidates pending work, whereas a call
     * already acquired keeps its Java target alive until it returns.
     */
    synchronized java.util.function.LongUnaryOperator deferWord(long token) {
        requireOpen();
        Entry expected = tokens.get(token);
        if (expected == null || !((Code) expected.export).type().signature().equals("J:J"))
            throw new InvalidCall();
        return argument -> {
            final NativeCalls.ManagedTarget call;
            synchronized (this) {
                if (closed || tokens.get(token) != expected)
                    throw new InvalidCall();
                call = expected.target;
            }
            return call.invoke(new long[] {argument});
        };
    }

    private void live(Publication publication) {
        requireOpen();
        if (publication.retired)
            throw new IllegalStateException("Module is retired: " + publication.name);
    }

    private Slot slot(Publication publication, String alias) {
        live(publication);
        Slot slot = publication.imports.get(alias);
        if (slot == null)
            throw new IllegalArgumentException("Import alias not declared: " + alias);
        return slot;
    }

    private Entry find(String name, Requirement type) {
        List<Entry> candidates = names.get(name);
        if (candidates != null)
            for (int i = candidates.size() - 1; i >= 0; i--)
                if (matches(candidates.get(i).export, type))
                    return candidates.get(i);
        return null;
    }

    private static boolean matches(Export export, Requirement want) {
        if (export instanceof Code code)
            return code.type().equals(want);
        if (!(want instanceof DataType type))
            return false;
        MemorySegment data = ((Data) export).segment();
        return data.scope().isAlive() && data.byteSize() >= type.minimumBytes()
                && (!type.writable() || !data.isReadOnly());
    }

    private static Optional<MemorySegment> data(Entry entry, DataType type) {
        if (entry == null)
            return Optional.empty();
        MemorySegment segment = ((Data) entry.export).segment();
        verifyData(segment);
        if (!segment.isAccessibleBy(Thread.currentThread()))
            throw new IllegalStateException("Data export is confined to its owner thread");
        return Optional.of(type.writable() ? segment : segment.asReadOnly());
    }

    private void resolvePending(String name) {
        List<Slot> interested = usersByName.get(name);
        if (interested == null)
            return;
        for (Slot slot : interested) {
            // One-time binding, mimicking patched native import slots. On
            // unload, a slot may relink to an older compatible provider.
            if (slot.bound == null || slot.bound.retired)
                slot.bound = find(name, slot.request.type());
        }
    }

    private void removeImports(Publication module) {
        for (Slot slot : module.imports.values()) {
            String name = slot.request.name();
            List<Slot> interested = usersByName.get(name);
            if (interested != null && interested.remove(slot) && interested.isEmpty())
                usersByName.remove(name);
        }
    }

    private void unlink(Entry entry) {
        List<Entry> group = names.get(entry.name);
        if (group != null && group.remove(entry) && group.isEmpty())
            names.remove(entry.name);
        if (entry.registration != null)
            tokens.remove(entry.registration.handle(), entry);
    }

    private static void retire(Entry entry) {
        entry.retired = true;
        if (entry.registration != null)
            entry.registration.close();
    }

    private void unpublish(Publication module) {
        module.retired = true;
        modules.remove(module.name, module);
        removeImports(module);
        for (Entry entry : module.exports.values()) {
            unlink(entry);
            retire(entry);
        }
        for (String symbol : module.exports.keySet())
            resolvePending(symbol);
    }

    @Override
    public synchronized void close() {
        if (closed)
            return;
        closed = true;
        for (Publication module : modules.values()) {
            module.retired = true;
            module.exports.values().forEach(ProgramLinker::retire);
        }
        modules.clear();
        names.clear();
        tokens.clear();
        usersByName.clear();
    }

    private void requireOpen() {
        if (closed)
            throw new IllegalStateException("Program linker is closed");
    }

    private static void verifyData(MemorySegment segment) {
        Objects.requireNonNull(segment, "segment");
        if (!segment.scope().isAlive() || !segment.isNative() || segment.address() == 0
                || segment.byteSize() < 1)
            throw new IllegalArgumentException("Data export needs a live, non-empty native guest segment");
    }

    private static void verifyName(String name) {
        Objects.requireNonNull(name, "name");
        if (name.isEmpty() || name.length() > 255 || name.chars().anyMatch(Character::isISOControl))
            throw new IllegalArgumentException("Invalid guest symbol/module name");
    }

    private static <T> Map<String, T> ordered(Map<String, T> map) {
        var copy = new LinkedHashMap<String, T>();
        for (var item : map.entrySet()) {
            verifyName(item.getKey());
            copy.put(item.getKey(), Objects.requireNonNull(item.getValue()));
        }
        return java.util.Collections.unmodifiableMap(copy);
    }

    private static MethodType parse(String sig) {
        Objects.requireNonNull(sig, "signature");
        int args = sig.length() - 2;
        if (args < 0 || args > 64 || sig.charAt(args) != ':')
            throw new IllegalArgumentException("Invalid AIR call signature: " + sig);
        Class<?>[] params = new Class<?>[args];
        for (int i = 0; i < args; i++)
            params[i] = carrier(sig.charAt(i));
        return MethodType.methodType(carrier(sig.charAt(args + 1)), params);
    }

    private static Class<?> carrier(char c) {
        return switch (c) {
            case 'J' -> long.class;
            case 'F' -> float.class;
            case 'D' -> double.class;
            default -> throw new IllegalArgumentException("Expected an AIR J, F, or D carrier");
        };
    }
}
