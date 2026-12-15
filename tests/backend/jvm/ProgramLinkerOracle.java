package aiwnios.runtime;

import air.runtime.NativeCalls;
import java.lang.foreign.Arena;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

import static aiwnios.runtime.ProgramLinker.*;

public final class ProgramLinkerOracle {
    private static final CallType WORD=new CallType("J:J"), DOUBLE=new CallType("D:D");
    private static final DataType WRITABLE_WORD=new DataType(8,true);
    private static final CountDownLatch ENTERED=new CountDownLatch(1);
    private static final CountDownLatch FINISH=new CountDownLatch(1);
    private static long seen;

    public static long twice(long x) { return 2*x; }
    public static long thrice(long x) { return 3*x; }
    public static double half(double x) { return x/2; }
    public static void record(long x) { seen=x; }
    public static long active(long x) throws InterruptedException {
        ENTERED.countDown();
        if(!FINISH.await(10,TimeUnit.SECONDS)) throw new IllegalStateException("Timed out waiting for unlink");
        return x+9;
    }
    private static MethodHandle handle(String name,Class<?> result,Class<?> arg) throws Exception {
        return MethodHandles.lookup().findStatic(ProgramLinkerOracle.class,name,MethodType.methodType(result,arg));
    }
    private static Import required(String name,Requirement type) { return new Import(name,type,false); }
    private static Import deferred(String name,Requirement type) { return new Import(name,type,true); }
    private static Definition code(String module,String name,Code code) {
        return new Definition(module,Map.of(name,code),Map.of());
    }
    private static void same(long got,long want) {
        if(got!=want) throw new AssertionError(got+" != "+want);
    }
    private static void reject(Class<? extends RuntimeException> ex,Runnable action) {
        try {
            action.run();
            throw new AssertionError("Operation unexpectedly succeeded: "+ex);
        } catch(RuntimeException failure) {
            if(!ex.isInstance(failure)) throw failure;
        }
    }

    private static void symbols() throws Exception {
        var two=new Code(handle("twice",long.class,long.class),WORD);
        var three=new Code(handle("thrice",long.class,long.class),WORD);
        var half=new Code(handle("half",double.class,double.class),DOUBLE);
        var recorder=Code.guestVoid(handle("record",void.class,long.class),"J:J");
        try(var link=new ProgramLinker(); var memory=Arena.ofShared();
            var client=link.publish(new Definition("consumer",Map.of(),
                Map.of("pending",deferred("Compute",WORD),"clock",deferred("TickData",WRITABLE_WORD))))) {
            if(!client.importToken("pending").isEmpty() || !client.importData("clock").isEmpty())
                throw new AssertionError("Installed a nonexistent symbol");
            reject(IllegalStateException.class,()->client.invokeImport("pending",8));

            reject(IllegalArgumentException.class,()->link.publish(
                new Definition("failed",Map.of("PrivateHalf",half,"Compute",two),
                    Map.of("requires",required("NoSuchExport",WORD)))));
            if(link.lookupToken("PrivateHalf",DOUBLE).isPresent() ||
               link.lookupToken("Compute",WORD).isPresent() || client.importToken("pending").isPresent())
                throw new AssertionError("Failed publication leaked a symbol or patched an import");

            var m=memory.allocate(8,8);
            try(var readOnly=link.publish(new Definition("readonly",
                    Map.of("TickData",new Data(m.asReadOnly())),Map.of()))) {
                if(client.importData("clock").isPresent())
                    throw new AssertionError("Writable import accepted a readonly provider");
                same(link.lookupData("TickData",new DataType(8,false)).orElseThrow().address(),m.address());
                reject(IllegalArgumentException.class,()->link.publish(
                    new Definition("wrongData",Map.of("NeverInstalled",three),
                        Map.of("d",required("TickData",WRITABLE_WORD)))));
                if(link.lookupToken("NeverInstalled",WORD).isPresent())
                    throw new AssertionError("Incompatible data import leaked an export");
            }

            try(var first=link.publish(new Definition("first",
                Map.of("Compute",two,"TickData",new Data(m),"Record",recorder),Map.of()))) {
                long t=client.importToken("pending").orElseThrow();
                same(t,first.exportToken("Compute"));
                same(client.invokeImport("pending",8),16);
                client.importData("clock").orElseThrow().set(ValueLayout.JAVA_LONG,0,1234);
                same(m.get(ValueLayout.JAVA_LONG,0),1234);
                var read=link.lookupData("TickData",new DataType(8,false)).orElseThrow();
                if(!read.isReadOnly()) throw new AssertionError("Reader received a writable view");
                same(read.get(ValueLayout.JAVA_LONG,0),1234);
                same(link.invoke(first.exportToken("Record"),WORD,77),0);
                same(seen,77);
                reject(IllegalArgumentException.class,()->link.invoke(t,DOUBLE,7));
                try(var independent=new ProgramLinker()) {
                    reject(IllegalArgumentException.class,()->independent.invoke(t,WORD,7));
                }

                reject(IllegalArgumentException.class,()->link.publish(code("duplicate","Compute",three)));
                try(var second=link.publish(code("second","Compute",three),Collisions.SHADOW);
                    var recent=link.publish(new Definition("newClient",Map.of(),
                        Map.of("c",required("Compute",WORD))))) {
                    same(t,client.importToken("pending").orElseThrow());
                    same(client.invokeImport("pending",8),16);
                    same(recent.invokeImport("c",8),24);
                    same(link.lookupToken("Compute",WORD).orElseThrow(),second.exportToken("Compute"));
                    first.close();
                    same(client.invokeImport("pending",8),24);
                    reject(IllegalArgumentException.class,()->link.invoke(t,WORD,8));
                    reject(IllegalArgumentException.class,()->NativeCalls.invokeManaged(t,new long[]{8},"J:J"));
                    if(client.importData("clock").isPresent()) throw new AssertionError("Dangling data slot");
                }
            }

            try(var wrong=link.publish(code("doubleOnly","Compute",half))) {
                if(client.importToken("pending").isPresent())
                    throw new AssertionError("Deferred import bound to wrong ABI");
                long t=link.lookupToken("Compute",DOUBLE).orElseThrow();
                same(link.invoke(t,DOUBLE,Double.doubleToRawLongBits(3.75)),Double.doubleToRawLongBits(1.875));
            }

            try(var self=link.publish(new Definition("self",
                    Map.of("Compute",two),Map.of("alias",required("Compute",WORD))))) {
                same(self.invokeImport("alias",7),14);
                same(client.invokeImport("pending",7),14);
            }
            if(client.importToken("pending").isPresent())
                throw new AssertionError("Retired provider was still published");
        }
    }

    private static void inFlight() throws Exception {
        try(var link=new ProgramLinker();
            var mod=link.publish(code("inFlight","InFlight",new Code(handle("active",long.class,long.class),WORD)))) {
            long token=mod.exportToken("InFlight");
            var result=new AtomicReference<Long>();
            var error=new AtomicReference<Throwable>();
            Thread task=Thread.ofVirtual().start(()->{
                try { result.set(link.invoke(token,WORD,10)); }
                catch(Throwable t) { error.set(t); }
            });
            try {
                if(!ENTERED.await(10,TimeUnit.SECONDS)) throw new AssertionError("Call did not enter");
                mod.close();
                reject(IllegalArgumentException.class,()->link.invoke(token,WORD,10));
            } finally {
                FINISH.countDown();
                task.join();
            }
            if(error.get()!=null) throw new AssertionError("Retiring broke an acquired call",error.get());
            same(result.get(),19);
            reject(IllegalArgumentException.class,()->NativeCalls.invokeManaged(token,new long[]{10},"J:J"));
        }
    }

    public static void main(String[] args) throws Exception {
        symbols();
        inFlight();
        System.out.println("JVM program linker: transactional publish, late typed imports, shadowing, and live-call retirement passed.");
    }
}
