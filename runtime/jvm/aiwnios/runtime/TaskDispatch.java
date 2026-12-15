package aiwnios.runtime;

import air.runtime.TaskContext;

import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodType;
import java.util.Objects;

/**
 * Run one cooperative task entry selected by the guest scheduler.
 * The guest owns queue selection and lifetime; this adapter binds only the
 * selected task's data heap and AIR segment slots for the duration of a call.
 * It does not create or restore a native stack or provide resumable Yield.
 */
public final class TaskDispatch {
    private static final MethodType ENTRY = MethodType.methodType(void.class, long.class);

    private TaskDispatch() {}

    public static void run(DataHeap owner, long fsOffset, long task, long gsOffset, long cpu,
                           MethodHandle entry, long argument) throws Throwable {
        if (!ENTRY.equals(Objects.requireNonNull(entry, "entry").type()))
            throw new IllegalArgumentException("Expected a (long)void guest task entry");
        if (DataHeap.currentOwner() != owner)
            throw new IllegalStateException("Guest task must share the active owner's data heap");
        // Validate that task is live and initialized before publishing it as Fs.
        try (var heap = owner.enterTask(task);
             var tls = TaskContext.enter(fsOffset, task, gsOffset, cpu)) {
            entry.invokeExact(argument);
        }
    }
}
