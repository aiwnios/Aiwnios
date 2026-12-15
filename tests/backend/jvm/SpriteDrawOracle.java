package aiwnios.runtime;

import air.runtime.NativeCalls;
import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.concurrent.atomic.AtomicReference;
import static java.lang.foreign.ValueLayout.*;

/** A one-vertex mesh with repeated indices exercises callback pointer identity. */
public final class SpriteDrawOracle {
    private static long layout(int i) { return HcrtRaster.layout(i); }
    private static void require(boolean ok) { if(!ok) throw new AssertionError(); }
    private static final class Expected extends RuntimeException {}
    private static long heapId, mesh, point, packed;
    private static MethodHandle draw;
    private static MemorySegment stale;
    private static boolean nested;

    private static long translate(long dc,long x,long y,long z) {
        var cell=DataHeap.currentOwner().allocation(x);
        cell.set(JAVA_LONG,0,cell.get(JAVA_LONG,0)+5);
        return 0;
    }

    private static long lighting(long dc,long a,long b,long c,long color) throws Throwable {
        require(a==b && b==c && a!=point);
        var heap=DataHeap.currentOwner();
        var borrow=heap.allocation(a);
        require(borrow.get(JAVA_INT,0)==17);
        if(nested) throw new Expected();
        nested=true;
        try {
            draw.invokeExact(dc,2L,0L,0L,mesh,0L);
            throw new AssertionError();
        } catch(Expected expected) {}
        finally {nested=false;}
        require(borrow.scope().isAlive());
        var error=new AtomicReference<Throwable>();
        Thread.ofVirtual().start(()->{
            try(var scope=heap.enter(heapId)) {
                require(heap.allocation(a).get(JAVA_INT,0)==17);
                if(packed!=0) require(heap.allocationTail(packed)==null && !heap.containsRange(packed,1));
            } catch(Throwable ex) {error.set(ex);}
        }).join();
        if(error.get()!=null) throw error.get();
        stale=borrow;
        throw new Expected();
    }

    public static void main(String[] args) throws Throwable {
        var lookup=MethodHandles.lookup();
        var fn=lookup.findStatic(Class.forName("HcrtSpriteRaster"),"Sprite3",
            MethodType.methodType(void.class,long.class,long.class,long.class,long.class,long.class,long.class));
        draw=HcrtSprite.checked(fn);
        var transform=lookup.findStatic(SpriteDrawOracle.class,"translate",
            MethodType.methodType(long.class,long.class,long.class,long.class,long.class));
        var light=lookup.findStatic(SpriteDrawOracle.class,"lighting",
            MethodType.methodType(long.class,long.class,long.class,long.class,long.class,long.class));
        try(var heap=DataHeap.shared(8192);
            var tr=NativeCalls.registerManaged(transform,"JJJJ:J");
            var lt=NativeCalls.registerManaged(light,"JJJJJ:J")) {
            heapId=heap.registerHeap();
            try(var scope=heap.enter(heapId)) {
                long address=DataHeap.calloc(layout(0),0);
                var dc=heap.allocation(address);
                dc.set(JAVA_INT_UNALIGNED,layout(17),(int)layout(18));
                dc.set(JAVA_INT_UNALIGNED,layout(4),(int)layout(15));
                for(int i=1;i<=3;i++) dc.set(JAVA_INT_UNALIGNED,layout(i),8);
                dc.set(JAVA_LONG_UNALIGNED,layout(5),DataHeap.calloc(64,0));
                dc.set(JAVA_LONG_UNALIGNED,layout(9),DataHeap.calloc(128,0));
                dc.set(JAVA_LONG_UNALIGNED,layout(10),tr.handle());
                // In CDC, lighting immediately follows transform.
                dc.set(JAVA_LONG_UNALIGNED,layout(10)+8,lt.handle());
                mesh=DataHeap.calloc(9+layout(20)+layout(21)+1,0);
                var data=heap.allocation(mesh);
                data.set(JAVA_BYTE,0,(byte)24); // SPT_MESH
                data.set(JAVA_INT_UNALIGNED,1,1);
                data.set(JAVA_INT_UNALIGNED,5,1);
                data.set(JAVA_INT_UNALIGNED,9,10);
                point=mesh+9;
                long before=heap.control(heapId).get(JAVA_LONG,32);
                try {draw.invokeExact(address,2L,0L,0L,mesh,0L);throw new AssertionError();}
                catch(Expected expected) {}
                require(stale!=null && data.get(JAVA_INT_UNALIGNED,9)==10);
                long held=heap.control(heapId).get(JAVA_LONG,32)-before;
                if(held!=0) throw new AssertionError("Leaked "+held+" bytes after nested lighting exception");
                require(!stale.scope().isAlive());
                try {stale.get(JAVA_BYTE,0);throw new AssertionError();}
                catch(IllegalStateException expected) {}

                // Lighting may retain a checked vertex view during the draw,
                // but never gets the packed result. Throw during a nested
                // draw and verify that both independent lifetimes unwind.
                DataHeap.Results.enter();
                MemorySegment serialized;
                try {
                    DataHeap.Results.arm();
                    packed=HcrtSprite.result(data.byteSize());
                    serialized=heap.allocation(packed);
                    serialized.copyFrom(data);
                    try {draw.invokeExact(address,2L,0L,0L,packed,0L);throw new AssertionError();}
                    catch(Expected expected) {}
                    require(!stale.scope().isAlive() && serialized.get(JAVA_INT_UNALIGNED,9)==10);
                } finally {
                    packed=0;
                    DataHeap.Results.exit(null,0);
                }
                require(!serialized.scope().isAlive() && heap.control(heapId).get(JAVA_LONG,32)==before);

                // Public Gr3Mesh must not use Sprite3's in-place specialization.
                var publicMesh=HcrtRaster.checked("Gr3Mesh",lookup.findStatic(
                    Class.forName("HcrtRasterMesh"),"Gr3Mesh",MethodType.methodType(
                        long.class,long.class,long.class,long.class,long.class,long.class)));
                long drawn=(long)publicMesh.invokeExact(address,1L,point,0L,0L);
                require(drawn==0 && data.get(JAVA_INT_UNALIGNED,9)==10);

                // Four existing blocks have 8 bytes of extra alignment each.
                // Leave room for the point copy, not the coordinate borrow.
                long reserve=DataHeap.malloc(8192-1096-before-4*8-64-180,0);
                require(reserve!=0);
                long full=heap.control(heapId).get(JAVA_LONG,32);
                try {draw.invokeExact(address,2L,0L,0L,mesh,0L);throw new AssertionError();}
                catch(OutOfMemoryError expected) {}
                require(heap.control(heapId).get(JAVA_LONG,32)==full);
                DataHeap.free(reserve);
                require(heap.control(heapId).get(JAVA_LONG,32)==before);
            }
        }
        System.out.println("Sprite draw: preserved input, shared aliases, nested exceptions, stale view and heap budget OK");
    }
}
