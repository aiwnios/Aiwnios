package aiwnios.runtime;

import java.lang.invoke.MethodHandle;
import java.util.HashMap;
import java.util.Set;

import static aiwnios.runtime.LiveDataMemory.Checked;

/** Exercise automatic closures independently of existing desktop adapters. */
public final class CheckedExportOracle {
    private interface Run { void invoke() throws Throwable; }
    private static void reject(Run run) throws Throwable {
        try {
            run.invoke();
        } catch (IndexOutOfBoundsException | IllegalStateException expected) {
            return;
        }
        throw new AssertionError("Out-of-scope HCRT access succeeded");
    }
    private static void fault(Run run) throws Throwable {
        try {
            run.invoke();
        } catch(PromptHost.SourceFailure expected) {
            if(expected.getMessage().startsWith("Guest graph:")) return;
            throw expected;
        }
        throw new AssertionError("Invalid graph did not produce a guest fault");
    }

    private static void graph(HashMap<String,MethodHandle> methods) throws Throwable {
        var count=methods.get("FileCnt");
        var insert=methods.get("FifoI64Ins");
        var cursor=methods.get("LinkedLstCnt");
        var shape=KernelTypes.checkedLayout("CDirEntry");
        long next=KernelTypes.memberOffset("CDirEntry","next");
        long scalar=KernelTypes.memberOffset("CDirEntry","user_data");
        try(var heap=DataHeap.shared(4L<<20); var task=heap.enter(heap.registerHeap())) {
            long a=DataHeap.calloc(shape.width,0),b=DataHeap.calloc(shape.width,0);
            long extra=DataHeap.calloc(shape.width,0),foreign=DataHeap.calloc(shape.width,heap.registerHeap());
            LiveDataMemory.store(a+next,b,8);
            LiveDataMemory.store(a+scalar,extra,8);
            if((long)count.invokeExact(a)!=2 || (long)count.invokeExact(0L)!=0)
                throw new AssertionError("Native directory links not followed");
            try(var call=new Checked.Scope(new long[]{shape.width},new Object[]{a},new Checked.Shape[]{shape})) {
                reject(()->Checked.load64(b));
                Checked.loadF64(a+next);
                reject(()->Checked.load64(b)); // not an integer pointer load
                Checked.load64(a+scalar);
                reject(()->Checked.load64(extra)); // live scalar, no provenance
                Checked.load64(a+next);
                Checked.load64(b);
                Checked.store64(a+next,extra);
                Checked.load64(a+next);
                reject(()->Checked.load64(extra)); // written pointer slot
                DataHeap.free(b);
                long replacement=DataHeap.calloc(shape.width,0);
                reject(()->Checked.load64(b));
                DataHeap.free(replacement);
            }
            LiveDataMemory.store(a+next,foreign,8);
            fault(()->count.invokeWithArguments(a));
            LiveDataMemory.store(a+next,extra+1,8);
            fault(()->count.invokeWithArguments(a)); // truncated target
            LiveDataMemory.store(a+next,extra,8);
            DataHeap.free(extra);
            fault(()->count.invokeWithArguments(a)); // stale link
            fault(()->insert.invokeWithArguments(0L,51L));
            long f=DataHeap.calloc(KernelTypes.recordBytes("CFifoI64"),0);
            LiveDataMemory.store(f+KernelTypes.memberOffset("CFifoI64","buf"),foreign,8);
            LiveDataMemory.store(f+KernelTypes.memberOffset("CFifoI64","mask"),3,8);
            fault(()->insert.invokeWithArguments(f,51L));
            if(LiveDataMemory.load(foreign,8)!=0 ||
               LiveDataMemory.load(f+KernelTypes.memberOffset("CFifoI64","in_ptr"),8)!=0)
                throw new AssertionError("Foreign store mutated the queue or target");
            LiveDataMemory.store(a+next,a,8);
            fault(()->cursor.invokeWithArguments(a)); // cyclic list
            LiveDataMemory.store(a+next,0,8);
            if((long)cursor.invokeExact(a)!=1 || (long)count.invokeExact(a)!=1)
                throw new AssertionError("Graph failure leaked a call scope");
            DataHeap.free(f); DataHeap.free(a); DataHeap.free(foreign);
        }
        System.out.println("Graph: typed links, write barrier, scalar, foreign, truncated, null, retired and cyclic links passed.");
    }
    public static void main(String[] args) throws Throwable {
        var loader=CheckedExportOracle.class.getClassLoader();
        var methods=new HashMap<String, MethodHandle>();
        for(var target:KernelExports.automatic(loader,Set.of()))
            methods.put(target.signature().name(),target.handle());
        for(var target:KernelExports.automatic(loader,Set.of("D3DistSqr")))
            if(target.signature().name().equals("D3DistSqr"))
                throw new AssertionError("A checked platform binding was replaced");
        // The portable tS wrapper must call this task's monotonic clock, not
        // a native time pointer or a hard-coded stub returning a constant.
        try(var heap=new DataHeap(4L<<20); var task=heap.enter(heap.registerHeap());
            var env=new GuestEnvironment(heap,System.in,System.out,16)) {
            env.io().mount('T',java.nio.file.Path.of(".").toRealPath(),false);
            try(var platform=env.enter(env.io().newTask(heap,'T'))) {
                double before=GuestHostIO.ticksMicros()/1_000_000.;
                double t=(double)methods.get("tS").invokeExact();
                double after=GuestHostIO.ticksMicros()/1_000_000.;
                if(!(before<=t && t<=after)) throw new AssertionError("Wrong imported guest clock");
            }
        }
        graph(methods);
        var distance=methods.get("D3DistSqr");
        var swap=methods.get("SwapI64");
        var count=methods.get("StrOcc");
        try(var heap=DataHeap.shared(64L*1024);var task=heap.enter(heap.registerHeap())) {
            long a=DataHeap.calloc(24,0),b=DataHeap.calloc(24,0);
            LiveDataMemory.storeF64(a,3.);
            LiveDataMemory.storeF64(a+8,4.);
            if((double)distance.invokeExact(a,b)!=25.)
                throw new AssertionError("Wrong result from a checked frame");
            reject(()->distance.invokeWithArguments(a,b+1));
            reject(()->distance.invokeWithArguments(a,Long.MAX_VALUE));
            // An unconditionally dereferenced null fails *inside* the generated
            // method. Repetition exceeds this heap's budget if a frame leaks.
            for(int i=0;i<1024;i++) reject(()->distance.invokeWithArguments(0L,b));
            if((double)distance.invokeExact(a,b)!=25. || (long)count.invokeExact(0L,5L)!=0L)
                throw new AssertionError("Failed to restore the previous invocation");
            LiveDataMemory.store(a,51,8);
            reject(()->swap.invokeWithArguments(a,b+17));
            if(LiveDataMemory.load(a,8)!=51 || (long)swap.invokeExact(a,a)!=0 ||
               LiveDataMemory.load(a,8)!=51 || (long)swap.invokeExact(a,b)!=0 ||
               LiveDataMemory.load(b,8)!=51)
                throw new AssertionError("Bad aliasing, preflight or U0 convention");
            reject(()->Checked.load64(b));
            try(var outer=new Checked.Scope(new long[]{1},new Object[]{b+1})) {
                reject(()->Checked.loadU8(b));
                reject(()->Checked.loadU8(a)); // live, but not a declared operand
                reject(()->Checked.store64(b+17,42));
                try(var inner=new Checked.Scope(new long[]{1},new Object[]{a})) {
                    reject(()->Checked.load64(b+1));
                    Checked.store16(a+1,-1);
                    if(Checked.loadI16(a+1)!=-1 || Checked.loadU16(a+1)!=65535)
                        throw new AssertionError("Unaligned signed/unsigned halfword mismatch");
                }
                Checked.loadU8(b+1);
                DataHeap.free(b);
                long replacement=DataHeap.calloc(24,0);
                reject(()->Checked.loadU8(b+1));
                DataHeap.free(replacement);
            }
            reject(()->Checked.load64(a));
            DataHeap.free(a);
        }
        System.out.println("Checked HCRT: aliases, isolated operands, retired views, 1024 exceptional frames and recovery passed.");
    }
}
