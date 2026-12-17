package aiwnios.runtime;

import java.lang.invoke.*;

/** Dynamic host/global/function-token dispatcher for projected HcrtKernel_*
 * modules. Every call and global resolves against the active PromptHost
 * session and checked DataHeap domain. */
public final class KernelHost {
    private static final MethodHandle GLOBAL, FN_TOKEN, CALL;
    static {
        try {
            var lookup = MethodHandles.lookup();
            GLOBAL = lookup.findStatic(
                    PromptHost.class, "kernelGlobal", MethodType.methodType(long.class, String.class));
            FN_TOKEN = lookup.findStatic(
                    PromptHost.class, "kernelFunctionToken", MethodType.methodType(long.class, String.class));
            CALL = lookup.findStatic(PromptHost.class, "kernelCall",
                    MethodType.methodType(Object.class, String.class, MethodType.class, Object[].class));
        } catch (ReflectiveOperationException e) {
            throw new ExceptionInInitializerError(e);
        }
    }

    private KernelHost() {
    }

    public static CallSite bootstrap(MethodHandles.Lookup caller, String name, MethodType type) {
        if (name.startsWith("global_") && type.parameterCount() == 0 && type.returnType() == long.class)
            return new ConstantCallSite(GLOBAL.bindTo(name.substring(7)));
        if (name.startsWith("fn_") && type.parameterCount() == 0 && type.returnType() == long.class)
            return new ConstantCallSite(FN_TOKEN.bindTo(name.substring(3)));
        var bound = CALL.bindTo(name)
                            .bindTo(type)
                            .asCollector(Object[].class, type.parameterCount())
                            .asType(type);
        return new ConstantCallSite(bound);
    }
}
