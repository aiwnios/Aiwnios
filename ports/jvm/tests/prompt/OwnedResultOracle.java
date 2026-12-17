package aiwnios.runtime;

import java.util.Map;
import static aiwnios.runtime.LiveDataMemory.Checked;

/** Exercise the allocation lease separately from the end-to-end Cmp fixtures. */
public final class OwnedResultOracle {
    private static void reject(Runnable action) {
        try {
            action.run();
        } catch (IllegalStateException | IllegalArgumentException | IndexOutOfBoundsException expected) {
            return;
        }
        throw new AssertionError("Unexpected owned-result authority");
    }

    private static Checked.Scope checked(DataHeap.GuestBlocks.Pending pending) {
        return new Checked.Scope(new long[0], new Object[0], null, Map.of(), pending);
    }

    public static void main(String[] args) {
        try (var data = DataHeap.shared(128 * 1024); var app = data.enter(data.registerHeap())) {
            var blocks = new DataHeap.GuestBlocks();
            long compiler = data.registerHeap(), outsider = data.registerHeap();
            long survivor;
            try (var parser = data.enter(compiler); var pending = blocks.new Pending(parser);
                    var call = checked(pending)) {
                reject(() -> Checked.allocateResult(8, outsider));
                survivor = Checked.allocateResult(16, 0);
                if (survivor == 0 || blocks.contains(survivor))
                    throw new AssertionError("Premature transfer");
                Checked.store64(survivor + 8, 42);
                reject(() -> Checked.allocateResult(8, 0));
                reject(() -> Checked.borrowResult(survivor, survivor, 8));
                reject(() -> Checked.load64(survivor + 9));
                reject(() -> call.ownedResult(survivor + 8, 8));
                reject(() -> call.ownedResult(survivor, 17));
                reject(() -> call.ownedResult(0, 8));
                try (var inner = new Checked.Scope(new long[0], new Object[0])) {
                    reject(() -> call.ownedResult(survivor, 8));
                    reject(() -> Checked.load64(survivor));
                    reject(() -> Checked.allocateResult(8, 0));
                }
                try (var foreign = data.enter(outsider)) {
                    reject(() -> blocks.new Pending(parser));
                    reject(() -> Checked.load64(survivor));
                    reject(() -> call.ownedResult(survivor, 8));
                }
                try (var other = DataHeap.shared(64 * 1024); var scope = other.enter(other.registerHeap())) {
                    reject(() -> blocks.new Pending(parser));
                    reject(() -> call.ownedResult(survivor, 8));
                }
                if (call.ownedResult(survivor, 8) != survivor)
                    throw new AssertionError("Lost allocation");
                reject(() -> call.ownedResult(survivor, 8));
            }
            data.retireHeap(compiler);
            if (!blocks.contains(survivor) || LiveDataMemory.load(survivor + 8, 8) != 42)
                throw new AssertionError("Compiler teardown retired the result");

            long other = DataHeap.guestAlloc(16, 0);
            try (var pending = blocks.new Pending(null); var call = checked(pending)) {
                reject(() -> call.ownedResult(other, 8));
                reject(() -> call.ownedResult(survivor, 8));
                long frame = Checked.allocateFrame(16, 0);
                reject(() -> call.ownedResult(frame, 8));
                reject(() -> blocks.add(frame));
                Checked.freeFrame(frame);
                reject(() -> call.ownedResult(frame, 8));
                if (Checked.allocateResult(Long.MAX_VALUE, 0) != 0 || call.ownedResult(0, 8) != 0)
                    throw new AssertionError("Null allocation should transfer no ownership");
            }
            // Pin a second slot to make reuse deterministic. Neither a stale
            // pending lease nor a stale entry in the Free ledger may retire it.
            long replacement;
            try (var pending = blocks.new Pending(null); var call = checked(pending)) {
                long expired = Checked.allocateResult(16, 0);
                DataHeap.free(expired);
                replacement = DataHeap.guestAlloc(16, 0);
                if (replacement != expired)
                    throw new AssertionError("Test requires recycled storage");
                reject(() -> Checked.load64(expired));
                reject(() -> call.ownedResult(expired, 8));
            }
            if (data.payloadSize(replacement) != 16 || blocks.release(replacement))
                throw new AssertionError("Rollback released a recycled slot");
            DataHeap.free(replacement);
            DataHeap.free(survivor);
            long next = DataHeap.guestAlloc(16, 0);
            if (next != survivor || blocks.release(next) || data.payloadSize(next) != 16)
                throw new AssertionError("Stale Free affected a later allocation");
            DataHeap.free(next);
            DataHeap.free(other);
            // Exhaust this heap many times over if fault unwind leaks.
            for (int i = 0; i < 1024; i++) {
                try (var pending = blocks.new Pending(null); var call = checked(pending)) {
                    long p = Checked.allocateResult(4096, 0);
                    if (p == 0)
                        throw new AssertionError("Leaked guest allocation");
                    Checked.store64(p + 4090, 123);
                    throw new AssertionError("Overflow write accepted");
                } catch (IndexOutOfBoundsException expected) {
                }
            }
            try (var pending = blocks.new Pending(null); var call = checked(pending)) {
                long p = Checked.allocateResult(8, 0);
                if (p == 0 || call.ownedResult(p, 8) != p || !blocks.release(p) || blocks.release(p))
                    throw new AssertionError("Incorrect Free or failed recovery");
            }
        }
        System.out.println(
                "Owned results: exact origin, heap, scope, bounds, stale slot, frames, Free and 1024 fault unwinds passed.");
    }
}
