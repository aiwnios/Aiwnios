package aiwnios.runtime;

import java.lang.invoke.MethodHandle;
import java.util.HashMap;
import java.util.Set;

import static aiwnios.runtime.LiveDataMemory.Checked;

public final class BorrowOracle {
    private interface Run {
        void invoke() throws Throwable;
    }

    private static void reject(Run run) throws Throwable {
        try {
            run.invoke();
        } catch (IndexOutOfBoundsException | IllegalStateException expected) {
            return;
        }
        throw new AssertionError("Invalid pointer result was accepted");
    }

    public static void main(String[] args) throws Throwable {
        var methods = new HashMap<String, MethodHandle>();
        for (var target : KernelExports.automatic(BorrowOracle.class.getClassLoader(), Set.of()))
            methods.put(target.signature().name(), target.handle());
        var select = methods.get("PTSelect");
        var nested = methods.get("PTIndirect");
        var nullable = methods.get("PTNullable");
        var vector = methods.get("D3Equ");
        if (methods.containsKey("PTLocal") || methods.containsKey("PTRaw"))
            throw new AssertionError("Local or numerical pointer exported");
        try (var heap = DataHeap.shared(4L << 20); var task = heap.enter(heap.registerHeap())) {
            long x = DataHeap.calloc(24, 0), y = DataHeap.calloc(24, 0);
            long a = Math.min(x, y), b = Math.max(x, y);
            if (a == 0 || b - a < 24 || (b - a) % 8 != 0)
                throw new AssertionError("Unexpected test storage");
            if ((long) select.invokeExact(a, b, 1L) != a + 8 || (long) select.invokeExact(a, a, 2L) != a + 16
                    || (long) nullable.invokeExact(0L) != 0 || (long) select.invokeExact(a, b, -1L) != 0)
                throw new AssertionError("Incorrect alias or NULL result");
            // D3Equ spills its typed pointer parameter into a private
            // word, then reloads it. The returned object is not the frame.
            if ((long) vector.invokeExact(a, 3., 4., 5.) != a || LiveDataMemory.loadF64(a) != 3.
                    || LiveDataMemory.loadF64(a + 16) != 5.)
                throw new AssertionError("Wrong typed record spill");
            reject(() -> vector.invokeWithArguments(a + 1, 3., 4., 5.));
            // Both are valid arguments, but the operation may only borrow
            // from its first argument. Verify the internal call too.
            reject(() -> select.invokeWithArguments(a, b, (b - a) / 8));
            reject(() -> nested.invokeWithArguments(a, b, (b - a) / 8));
            reject(() -> select.invokeWithArguments(0L, b, b / 8));
            reject(() -> select.invokeWithArguments(a, b, 3L));
            reject(() -> select.invokeWithArguments(a + 1, b, 2L)); // only seven bytes left
            reject(() -> nullable.invokeWithArguments(1L));
            try (var call = new Checked.Scope(new long[] {8, 8}, new Object[] {a, b})) {
                if (Checked.borrowResult(a + 16, a, 8) != a + 16)
                    throw new AssertionError("Lost interior view");
                reject(() -> Checked.borrowResult(b, a, 8));
                reject(() -> Checked.borrowResult(a, a + 1, 8));
                reject(() -> Checked.borrowResult(a + 17, a, 8));
                long frame = Checked.allocateFrame(24, 0);
                long slot = (frame + 15) & ~15L;
                reject(() -> Checked.borrowResult(slot, slot, 8));
                Checked.freeFrame(frame);
                DataHeap.free(a);
                long replacement = DataHeap.calloc(24, 0);
                reject(() -> Checked.borrowResult(a, a, 8));
                DataHeap.free(replacement);
            }
            if ((long) nullable.invokeExact(b) != b)
                throw new AssertionError("Lost outer scope");
            DataHeap.free(b);
        }
        System.out.println(
                "Checked pointer results: aliases, NULL, wrong parent, bounds, stale slot, frames, internal calls and recovery passed.");
    }
}
