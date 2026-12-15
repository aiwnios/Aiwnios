import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;

/** Linux x64 prototype. A native self-hosted compiler for trusted source. */
public final class HolyCCompiler implements AutoCloseable {
    private final Path work;
    private final MethodHandle compile;
    private final Thread owner = Thread.currentThread();
    private boolean closed;

    public HolyCCompiler(Path library, Path boot) throws IOException {
        compile = Linker.nativeLinker().downcallHandle(
                SymbolLookup.libraryLookup(library.toRealPath(), Arena.global())
                        .find("AiwnCompileJvmInProcess")
                        .orElseThrow(),
                FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, ADDRESS, ADDRESS, JAVA_INT));
        work = Files.createTempDirectory("holyc-jvm-embedded-");
        try {
            for (String file : new String[] {"Src", "Doc", "God", "HCRT2.BIN", "HCRT2.DBG.Z"})
                Files.createSymbolicLink(work.resolve(file), boot.resolve(file).toRealPath());
        } catch (IOException e) {
            close();
            throw e;
        }
    }

    public Class<?> compile(String source, String methods, String className) throws Throwable {
        return compile(source, methods, className, false);
    }

    public Class<?> compile(String source, String methods, String className, boolean unsafe)
            throws Throwable {
        if (closed || Thread.currentThread() != owner)
            throw new IllegalStateException("Use the native compiler on its original platform thread");
        if (owner.isVirtual() || !methods.matches("[A-Za-z_][A-Za-z_0-9]*(,[A-Za-z_][A-Za-z_0-9]*)*")
                || !className.matches("[A-Za-z_][A-Za-z_0-9]*"))
            throw new IllegalArgumentException("Expected a platform thread and simple identifiers");
        Files.writeString(work.resolve("Module.HC"),
                "#define TARGET_X86 1\n#include \"T:/Src/KernelA.HH\"\n" + source + "\n");
        Path output = work.resolve("Generated.class");
        Files.deleteIfExists(output);
        try (Arena strings = Arena.ofConfined()) {
            int status = (int) compile.invokeExact(strings.allocateFrom(work.toString()),
                    strings.allocateFrom(methods), strings.allocateFrom(className),
                    strings.allocateFrom(output.toString()), unsafe ? 1 : 0);
            if (status != 0)
                throw new IllegalArgumentException("Native HolyC compiler failed: " + status);
        }
        byte[] bytes = Files.readAllBytes(output);
        return new ClassLoader(HolyCCompiler.class.getClassLoader()) {
            Class<?> load() {
                return defineClass(className, bytes, 0, bytes.length);
            }
        }.load();
    }

    @Override
    public void close() throws IOException {
        if (!closed) {
            closed = true;
            try (var files = Files.walk(work)) {
                for (Path file : files.sorted(Comparator.reverseOrder()).toList())
                    Files.delete(file);
            }
        }
    }
}
