package aiwnios.runtime;

import air.runtime.AirWordClass.*;
import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicReference;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

/** Exercise the serialized output optimization independently of any game. */
public final class SpriteResultOracle {
    private static void require(boolean valid) {
        if (!valid)
            throw new AssertionError();
    }

    private static final byte[] COLOR = {1, 7, 1, 13, 0};
    private static MethodHandle transform, interpolate;
    private static MemorySegment stale;

    private static final class Expected extends RuntimeException {}

    private static long interrupted(long input, long matrix) throws Throwable {
        DataHeap.Results.arm();
        long first = (long) interpolate.invokeExact(.25, input, input);
        stale = DataHeap.currentOwner().allocation(first);
        require(DataHeap.Results.owns(first));
        DataHeap.Results.arm();
        long second = (long) transform.invokeExact(first, matrix);
        require(DataHeap.Results.owns(second));
        throw new Expected();
    }

    private static void storage() throws Throwable {
        var lookup = MethodHandles.lookup();
        var edit = Class.forName("HcrtSpriteEdit");
        var abi = MethodType.methodType(long.class, long.class, long.class);
        transform =
                HcrtSprite.checkedEdit("SpriteTransform", lookup.findStatic(edit, "SpriteTransform", abi));
        interpolate = HcrtSprite.checkedEdit("SpriteInterpolate",
                lookup.findStatic(edit, "SpriteInterpolate", abi.insertParameterTypes(0, double.class)));
        var enter = lookup.findStatic(DataHeap.Results.class, "enter", MethodType.methodType(void.class));
        var exit = lookup.findStatic(DataHeap.Results.class, "exit",
                MethodType.methodType(long.class, Throwable.class, long.class));
        var failure = MethodHandles.foldArguments(
                MethodHandles.tryFinally(
                        lookup.findStatic(SpriteResultOracle.class, "interrupted", abi), exit),
                enter);
        try (var heap = DataHeap.shared(8192)) {
            long task = heap.registerHeap();
            try (var scope = heap.enter(task)) {
                long input = DataHeap.calloc(COLOR.length, 0), matrix = DataHeap.calloc(128, 0);
                heap.allocation(input).copyFrom(MemorySegment.ofArray(COLOR));
                long used = heap.control(task).get(JAVA_LONG, 32);
                DataHeap.Results.enter();
                try {
                    DataHeap.Results.arm();
                    long first = (long) interpolate.invokeExact(.75, input, input);
                    var cell = heap.allocation(first);
                    if (!DataHeap.Results.owns(first))
                        throw new AssertionError("Proved result is still shared");
                    require(Arrays.equals(cell.toArray(JAVA_BYTE), COLOR));
                    try {
                        DataHeap.free(first);
                        throw new AssertionError();
                    } catch (IllegalArgumentException expected) {
                    }
                    try {
                        DataHeap.Results.release(input);
                        throw new AssertionError();
                    } catch (IllegalArgumentException expected) {
                    }
                    long outstanding = heap.control(task).get(JAVA_LONG, 32);
                    try {
                        long ignored = (long) failure.invokeExact(input, matrix);
                        throw new AssertionError();
                    } catch (Expected expected) {
                    }
                    require(heap.control(task).get(JAVA_LONG, 32) == outstanding && !stale.scope().isAlive());
                    try {
                        stale.get(JAVA_BYTE, 0);
                        throw new AssertionError();
                    } catch (IllegalStateException expected) {
                    }
                    // The non-specialized call in the same scope must remain shared.
                    long shared = (long) transform.invokeExact(first, matrix);
                    require(!DataHeap.Results.owns(shared));
                    var error = new AtomicReference<Throwable>();
                    Thread.ofVirtual()
                            .start(() -> {
                                try (var other = heap.enter(task)) {
                                    require(heap.allocationTail(first) == null
                                            && !heap.containsRange(first, 1));
                                    try {
                                        cell.get(JAVA_BYTE, 0);
                                        throw new AssertionError();
                                    } catch (WrongThreadException expected) {
                                    }
                                    try {
                                        DataHeap.Results.release(first);
                                        throw new AssertionError();
                                    } catch (IllegalStateException expected) {
                                    }
                                    require(Arrays.equals(heap.allocation(shared).toArray(JAVA_BYTE),
                                            new byte[] {(byte) 129, 7, (byte) 129, 13, 0}));
                                    DataHeap.free(shared);
                                } catch (Throwable ex) {
                                    error.set(ex);
                                }
                            })
                            .join();
                    if (error.get() != null)
                        throw error.get();
                    DataHeap.Results.release(first);
                    require(!cell.scope().isAlive());
                    try {
                        DataHeap.Results.release(first);
                        throw new AssertionError();
                    } catch (IllegalArgumentException expected) {
                    }
                } finally {
                    DataHeap.Results.exit(null, 0);
                }
                require(heap.control(task).get(JAVA_LONG, 32) == used);
                DataHeap.free(input);
                DataHeap.free(matrix);
                require(heap.control(task).get(JAVA_LONG, 32) == 0);
            }
        }
    }

    private static void proof() {
        var effects = List.of("SpriteInterpolate", "SpriteTransform", "Free");
        var calls =
                List.of(new Call(1, List.of(0, 1, 1)), new Call(2, List.of(4, 1)), new Call(3, List.of(6)));
        var code = List.of(new Value(Op.FIMM, 0, 0, 0), new Value(Op.IMM, 0, 0, 1),
                new Value(Op.CALL, 0, 0, 0), new Value(Op.VSET, 2, 0, 0), new Value(Op.VGET, 0, 0, 0),
                new Value(Op.CALL, 0, 0, 1), new Value(Op.VGET, 0, 0, 0), new Value(Op.CALL, 0, 0, 2));
        var block = new Block(code, Exit.RET, 5, 0, 0);
        var fn = new Function("Borrow", 0, 2, List.of(block), calls);
        require(PromptHost.localResults(fn, effects).equals(Map.of(0, 2)));
        require(PromptHost.localResults(fn, List.of("SpriteInterpolate", "", "Free")).isEmpty());
        var alias = new ArrayList<>(calls);
        alias.set(1, new Call(2, List.of(4, 4)));
        require(PromptHost.localResults(new Function("Alias", 0, 2, List.of(block), alias), effects)
                        .isEmpty());
        for (var extra : List.of(new Value(Op.VSET, 2, 0, 1), new Value(Op.VGET, 0, 0, 0),
                     new Value(Op.STORE, 1, 4, 8), new Value(Op.CALL, 0, 0, 2),
                     new Value(Op.COPY, 6, 0, 0))) {
            var changed = new ArrayList<>(code);
            changed.add(extra);
            var modified =
                    new Function("Escape", 0, 2, List.of(new Block(changed, Exit.RET, 5, 0, 0)), calls);
            require(PromptHost.localResults(modified, effects).isEmpty());
        }
        var returned = new Function("Return", 0, 2, List.of(new Block(code, Exit.RET, 4, 0, 0)), calls);
        require(PromptHost.localResults(returned, effects).isEmpty());
        var other = new Block(List.of(new Value(Op.VGET, 0, 0, 0)), Exit.RET, 0, 0, 0);
        require(PromptHost.localResults(new Function("Branch", 0, 2, List.of(block, other), calls), effects)
                        .isEmpty());
    }

    public static void main(String[] args) throws Throwable {
        storage();
        proof();
        System.out.println(
                "Sprite results: exact bytes, alias/escape guard, nested exceptions, stale views, concurrent access and accounting OK");
    }
}
