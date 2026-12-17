package aiwnios.runtime;

import java.util.Map;
import static aiwnios.runtime.LiveDataMemory.Checked;

/** Exercise the heap import lease independently of individual HolyC bodies. */
public final class HeapServiceOracle {
    private static void reject(Runnable action) {
        try {
            action.run();
        } catch (IllegalStateException | IllegalArgumentException | IndexOutOfBoundsException expected) {
            return;
        }
        throw new AssertionError("Unexpected heap import authority");
    }

    private static long register(DataHeap.GuestBlocks blocks, long selector) {
        long p = DataHeap.guestAlloc(16, selector);
        if (p == 0 || !blocks.add(p))
            throw new AssertionError("Could not register guest block");
        return p;
    }

    private static void siblingLease() {
        try (var data = DataHeap.shared(1024 * 1024); var app = data.enter(data.registerHeap())) {
            var blocks = new DataHeap.GuestBlocks();
            long record = DataHeap.guestAlloc(32, 0);
            if (!blocks.add(record))
                throw new AssertionError("Missing record");
            long child = register(blocks, 0), other = register(blocks, 0);
            var pair = new Checked.Shape(32);
            pair.fields.put(0L, new Checked.Shape(8));
            pair.fields.put(16L, new Checked.Shape(8));
            LiveDataMemory.store(record, record + 8, 8);
            LiveDataMemory.store(record + 16, child, 8);
            LiveDataMemory.store(record + 24, other, 8); // untyped sibling
            try (var call = new Checked.Scope(
                         new long[] {32}, new Object[] {record}, new Checked.Shape[] {pair})) {
                call.bindHeap(blocks.new Access(null, () -> true, true, true));
                Checked.load64(record); // interior alias, not a new block
                reject(() -> Checked.freeOwned(record + 8));
                Checked.load64(record + 24);
                reject(() -> Checked.sizeOwned(other));
                Checked.load64(record + 16);
                Checked.freeOwned(child);
                Checked.Memory.MemCpy(record + 16, record + 24, 8);
                Checked.load64(record + 16);
                reject(() -> Checked.freeOwned(other)); // modified via bulk copy
                Checked.freeOwned(record);
                reject(() -> Checked.load64(record + 16));
            }
            if (!blocks.release(other))
                throw new AssertionError("Scalar became an allocation grant");
        }
    }

    public static void main(String[] args) {
        siblingLease();
        reject(() -> Checked.freeOwned(0));
        reject(() -> Checked.sizeOwned(0));
        try (var data = DataHeap.shared(1024 * 1024)) {
            long durable = data.registerHeap();
            try (var app = data.enter(durable)) {
                var blocks = new DataHeap.GuestBlocks();
                long compiler = data.registerHeap(), other = data.registerHeap();
                long parent = register(blocks, 0), child = register(blocks, 0),
                     foreign = register(blocks, other);
                long privateWord = DataHeap.guestAlloc(16, 0), unrelated = register(blocks, 0);
                LiveDataMemory.store(parent, child, 8);
                var pair = new Checked.Shape(16);
                pair.fields.put(0L, new Checked.Shape(8));
                try (var parser = data.enter(compiler);
                        var call = new Checked.Scope(
                                new long[] {16}, new Object[] {parent}, new Checked.Shape[] {pair})) {
                    reject(() -> Checked.freeOwned(parent)); // no declared effects
                    boolean[] current = {true};
                    call.bindHeap(blocks.new Access(parser, () -> current[0], true, true));
                    if (Checked.sizeOwned(0) != 0 || Checked.sizeOwned(parent) != 72)
                        throw new AssertionError("Expected the allocator's rounded MSize");
                    Checked.freeOwned(0);
                    reject(() -> Checked.freeOwned(child)); // not yet borrowed by a read
                    reject(() -> Checked.sizeOwned(unrelated));
                    reject(() -> Checked.freeOwned(parent + 1));
                    current[0] = false;
                    reject(() -> Checked.freeOwned(parent));
                    current[0] = true;
                    long frame = Checked.allocateFrame(16, 0);
                    reject(() -> Checked.freeOwned(frame));
                    Checked.freeFrame(frame);
                    try (var nested = new Checked.Scope(new long[] {8}, new Object[] {parent})) {
                        reject(() -> Checked.sizeOwned(parent));
                    }
                    try (var wrong = data.enter(other)) {
                        reject(() -> blocks.new Access(parser, () -> true, true, true));
                        reject(() -> Checked.freeOwned(parent));
                    }
                    if (Checked.load64(parent) != child || Checked.sizeOwned(child) != 72)
                        throw new AssertionError("Typed link was not granted");
                    Checked.freeOwned(child);
                    reject(() -> Checked.freeOwned(child));
                    reject(() -> Checked.load64(child));
                    long replacement = register(blocks, durable);
                    if (replacement != child)
                        throw new AssertionError("Test requires recycled storage");
                    Checked.load64(parent); // must not renew a stale link
                    reject(() -> Checked.sizeOwned(child));
                    reject(() -> Checked.freeOwned(child));
                    if (!blocks.release(replacement))
                        throw new AssertionError("Recycled block was freed");
                }
                try (var call = new Checked.Scope(new long[] {1, 1, 1},
                             new Object[] {foreign, privateWord, parent + 1}, null,
                             Map.of("global", new Checked.Global(unrelated, 8)))) {
                    call.bindHeap(blocks.new Access(null, () -> true, true, true));
                    if (Checked.sizeOwned(foreign) != 72)
                        throw new AssertionError("Cross-heap MSize failed");
                    Checked.freeOwned(foreign);
                    reject(() -> Checked.sizeOwned(foreign));
                    reject(() -> Checked.freeOwned(privateWord)); // host-managed storage
                    reject(() -> Checked.freeOwned(parent + 1)); // typed argument, not an allocation base
                    reject(() -> Checked.freeOwned(unrelated)); // a global, not an input
                }
                try (var call = new Checked.Scope(new long[] {8}, new Object[] {parent})) {
                    call.bindHeap(blocks.new Access(null, () -> true, false, true));
                    reject(() -> Checked.freeOwned(parent));
                    Checked.sizeOwned(parent);
                }
                try (var call = new Checked.Scope(new long[] {8}, new Object[] {parent})) {
                    call.bindHeap(blocks.new Access(null, () -> true, true, false));
                    reject(() -> Checked.sizeOwned(parent));
                    Checked.freeOwned(parent);
                    reject(() -> Checked.load64(parent));
                    reject(() -> Checked.borrowResult(parent, parent, 8));
                }
                if (blocks.contains(parent) || !blocks.release(unrelated) || blocks.release(foreign))
                    throw new AssertionError("Heap operation affected an unrelated allocation");
                DataHeap.free(privateWord);
            }
        }
        System.out.println(
                "Checked heap: task, scope, capability, typed graph, base, slot reuse and lifetime passed.");
    }
}
