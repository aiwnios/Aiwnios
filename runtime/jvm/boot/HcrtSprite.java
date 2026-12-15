package aiwnios.runtime;

import air.runtime.NativeMemory;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

/** Checked consumption of type-tagged HolyC sprite records. */
public final class HcrtSprite {
    private static final ValueLayout.OfInt INT=ValueLayout.JAVA_INT_UNALIGNED;
    private static final ValueLayout.OfByte BYTE=ValueLayout.JAVA_BYTE;
    private static final long MAX_BYTES=1L<<20;
    private HcrtSprite() {}

    private static final class Layout {
        static final MethodHandle BASE=method("SpriteElementBase"), MODE=method("SpriteMode"), ABI=method("SpriteAbi"),
                                  CAN_TRANSFORM=method("SpriteTransformable");
        static final long TYPE_MASK=get(ABI,0), WIDTH=get(ABI,1), HEIGHT=get(ABI,2),
                          COUNT=get(ABI,3), POINT_BYTES=get(ABI,4), HEADER=get(ABI,5),
                          VERTEX=get(ABI,7), TRIANGLE=get(ABI,8),
                          SHIFTED_VERTEX=get(ABI,9), SHIFTED_TRIANGLE=get(ABI,10),
                          X=get(ABI,11), Y=get(ABI,12), RADIUS=get(ABI,13), ANGLE=get(ABI,14),
                          STEPS=get(ABI,15), START_X=get(ABI,16), START_Y=get(ABI,17);
        static MethodHandle method(String name) {
            try {
                return MethodHandles.publicLookup().findStatic(Class.forName("HcrtSpriteLayout"),name,
                    MethodType.methodType(long.class,long.class));
            } catch(ReflectiveOperationException ex) { throw new ExceptionInInitializerError(ex); }
        }
        static long get(MethodHandle method,long i) {
            try { return (long)method.invokeExact(i); }
            catch(RuntimeException | Error ex) { throw ex; }
            catch(Throwable ex) { throw new IllegalStateException("HolyC sprite layout",ex); }
        }
    }

    private static IllegalArgumentException malformed(String error) {
        return new IllegalArgumentException("HolyC sprite: "+error);
    }

    private static DataHeap.View allocationTail(long pointer) {
        var bytes=DataHeap.currentOwner().viewTail(pointer);
        if(bytes==null) throw malformed("invalid guest memory");
        return bytes;
    }

    private static long textLength(DataHeap.View bytes,long start) {
        long end=bytes.indexOfNul(start,MAX_BYTES);
        if(end>=0) return end-start;
        throw malformed("unterminated text");
    }

    // GrPutS looks ahead for DolDoc offsets. Use the same padded temporary
    // as GrPrint rather than letting it read into the next sprite element.
    public static long putText(long dc,long x,long y,long text) throws Throwable {
        var bytes=allocationTail(text);
        return HcrtGraphics.grPrintText(dc,x,y,bytes.asSlice(0,textLength(bytes,0)).toArray(BYTE));
    }

    private static long type(DataHeap.View bytes,long offset) {
        if(offset<0 || offset>=bytes.byteSize() || offset>=MAX_BYTES) throw malformed("missing end marker");
        return Byte.toUnsignedInt(bytes.get(BYTE,offset))&Layout.TYPE_MASK;
    }

    /** Check the payload against the same tag the caller uses for dispatch. */
    private static long size(DataHeap.View bytes,long offset,long type) {
        long base=Layout.get(Layout.BASE,type);
        if(base<=0 || base>bytes.byteSize()-offset) throw malformed("truncated or unknown element "+type);
        if(type==0) return base;
        long mode=Layout.get(Layout.MODE,type);
        if(mode==0) throw malformed("renderer does not yet support element "+type);
        long len=base;
        if(mode==2) {
            long width=bytes.get(INT,offset+Layout.WIDTH), height=bytes.get(INT,offset+Layout.HEIGHT);
            if(width<1 || height<1 || width>8192 || height>8192)
                throw malformed("invalid bitmap size");
            len+=((width+7)&~7L)*height;
        } else if(mode==3) {
            long count=bytes.get(INT,offset+Layout.COUNT);
            if(count<1 || count>8192) throw malformed("invalid point list");
            len+=count*Layout.POINT_BYTES;
        }
        else if(mode==4 || mode==5) {
            long vertices=bytes.get(INT,offset+(mode==4?Layout.VERTEX:Layout.SHIFTED_VERTEX));
            long triangles=bytes.get(INT,offset+(mode==4?Layout.TRIANGLE:Layout.SHIFTED_TRIANGLE));
            if(vertices<0 || vertices>8192 || triangles<0 || triangles>8192)
                throw malformed("invalid mesh counts");
            long vlen=vertices*HcrtRaster.layout(20), tlen=triangles*HcrtRaster.layout(21);
            len+=vlen+tlen;
            if(len>bytes.byteSize()-offset || offset+len>MAX_BYTES) throw malformed("truncated mesh");
            HcrtRaster.vertices(vertices,bytes,offset+base);
            HcrtRaster.indices(vertices,triangles,bytes,offset+base+vlen);
        } else if(mode==6 || mode==7) {
            HcrtRaster.bounded(bytes.get(INT,offset+Layout.X));
            HcrtRaster.bounded(bytes.get(INT,offset+Layout.Y));
            if(mode==6) HcrtRaster.bounded(bytes.get(INT,offset+Layout.RADIUS));
            else {
                HcrtRaster.bounded(bytes.get(INT,offset+Layout.WIDTH));
                HcrtRaster.bounded(bytes.get(INT,offset+Layout.HEIGHT));
                HcrtRaster.angle(Double.longBitsToDouble(bytes.get(ValueLayout.JAVA_LONG_UNALIGNED,offset+Layout.ANGLE)));
            }
        } else if(mode==8) {
            long steps=bytes.get(INT,offset+Layout.STEPS);
            if(steps<0 || steps>8192) throw malformed("invalid packed point count");
            HcrtRaster.bounded(bytes.get(INT,offset+Layout.START_X));
            HcrtRaster.bounded(bytes.get(INT,offset+Layout.START_Y));
            len+=(3*steps+7)>>3;
        } else if(mode==9 || mode==10) {
            HcrtRaster.bounded(bytes.get(INT,offset+Layout.X));
            HcrtRaster.bounded(bytes.get(INT,offset+Layout.Y));
            if(mode==9) len+=textLength(bytes,offset+base)+1;
        }
        if(len>bytes.byteSize()-offset || offset+len>MAX_BYTES) throw malformed("truncated variable element");
        return len;
    }

    public static long elementSize(long node) {
        // CSprite prefixes list pointers before the serialized slot. No
        // read is made from the synthetic header outside that allocation.
        long payload=Math.addExact(node,Layout.HEADER);
        var bytes=allocationTail(payload);
        return size(bytes,0,type(bytes,0));
    }

    public static long typeMask(long data) {
        var bytes=allocationTail(data);
        long mask=0;
        for(long offset=0;;) {
            long type=type(bytes,offset);
            long count=size(bytes,offset,type);
            if(type==0) return mask;
            mask|=1L<<type;
            offset+=count;
        }
    }

    private static long validated(long data) {
        typeMask(data);
        return data;
    }

    private static final class Renderer {
        static final MethodHandle PLOT=bind();
        private static MethodHandle bind() {
            try {
                return checked(MethodHandles.publicLookup().findStatic(Class.forName("HcrtSpriteRaster"),
                    "Sprite3",MethodType.methodType(void.class,long.class,long.class,long.class,
                                                  long.class,long.class,long.class)));
            } catch(ReflectiveOperationException ex) { throw new ExceptionInInitializerError(ex); }
        }
    }

    /** DocRecalc uses the same checked draw scope and callbacks as prompt code. */
    public static void plot(long dc,long x,long y,long z,long sprite,long one) throws Throwable {
        Renderer.PLOT.invokeExact(dc,x,y,z,sprite,one);
    }

    public static void fail(long reason,long noLog) {
        GuestExceptions.raise(reason,noLog);
    }

    private static long spriteSize(MethodHandle generated,long sprite) throws Throwable {
        return (long)generated.invokeExact(validated(sprite));
    }

    // Only the generated SpriteTransform queue uses these frames. Its serialized
    // output remains an ordinary, shareable heap allocation. Keep a separate set
    // per invocation: on failure the queue itself may not be traversable.
    private static final ThreadLocal<QueueScope> queues=new ThreadLocal<>();
    private static final class QueueScope implements AutoCloseable {
        final DataHeap owner=DataHeap.currentOwner();
        final QueueScope previous=queues.get();
        final java.util.HashSet<Long> live=new java.util.HashSet<>();

        QueueScope() { queues.set(this); }
        @Override public void close() {
            try {
                for(long node:live) DataHeap.leaveFrame(node);
            } finally {
                if(previous==null) queues.remove(); else queues.set(previous);
            }
        }
    }

    private static QueueScope queueScope() {
        var scope=queues.get();
        if(scope==null || scope.owner!=DataHeap.currentOwner())
            throw new IllegalStateException("No active sprite queue in this heap");
        return scope;
    }

    public static long queueNode(long bytes) {
        var scope=queueScope();
        if(bytes<=0) throw malformed("invalid queue allocation");
        long node=DataHeap.enterFrame(Math.toIntExact(bytes));
        if(node==0) throw new OutOfMemoryError("HolyC sprite queue");
        try {
            scope.live.add(node);
            return node;
        } catch(Throwable failure) {
            DataHeap.leaveFrame(node);
            throw failure;
        }
    }

    public static void freeQueueNode(long node) {
        if(!queueScope().live.remove(node)) throw malformed("not a node of this sprite queue");
        DataHeap.leaveFrame(node);
    }

    /** Only the three serialized output sites, never the borrowed vertex buffer. */
    public static long result(long bytes) { return DataHeap.Results.allocate(bytes); }

    private static long transform(MethodHandle generated,long sprite,long matrix) throws Throwable {
        var bytes=allocationTail(sprite);
        for(long offset=0;;) {
            long type=type(bytes,offset);
            long count=size(bytes,offset,type);
            if(type==0) break;
            if(Layout.get(Layout.CAN_TRANSFORM,type)==0)
                throw malformed("matrix transform does not yet support element "+type);
            offset+=count;
        }
        if(!DataHeap.currentOwner().containsRange(matrix,128)) throw malformed("truncated transform matrix");
        long result;
        try(var ignored=new QueueScope()) {
            result=(long)generated.invokeExact(sprite,matrix);
        }
        try { return validated(result); }
        catch(RuntimeException invalid) {
            if(!DataHeap.Results.owns(result)) DataHeap.free(result);
            throw invalid;
        }
    }

    private static long interpolate(MethodHandle generated,double factor,long first,long second) throws Throwable {
        // GrSpritePlot.HC truncates GR_SCALE * t to an I64. A rounded
        // triangle-wave seam can be just below zero but still has weight 0.
        // Validate that same 32.32 weight; never clamp extrapolating inputs.
        final long scale=1L<<32;
        long weight=(long)(factor*scale);
        if(!Double.isFinite(factor) || weight<0 || weight>scale)
            throw malformed("interpolation outside [0,1]");
        var a=allocationTail(first);
        var b=allocationTail(second);
        for(long offset=0;;) {
            long type=type(a,offset), other=type(b,offset);
            long na=size(a,offset,type), nb=size(b,offset,other);
            if(type!=other || na!=nb) throw malformed("incompatible interpolation operands");
            if(type==0) break;
            long mode=Layout.get(Layout.MODE,type);
            if(mode==4 || mode==5) {
                long n=offset+(mode==4?Layout.VERTEX:Layout.SHIFTED_VERTEX);
                if(a.get(INT,n)!=b.get(INT,n)) throw malformed("incompatible mesh vertex layout");
            }
            offset+=na;
        }
        return (long)generated.invokeExact(factor,first,second);
    }

    public static MethodHandle checkedEdit(String name,MethodHandle method) throws ReflectiveOperationException {
        var wrapper=switch(name) {
            case "SpriteSize" -> "spriteSize";
            case "SpriteTransform" -> "transform";
            case "SpriteInterpolate" -> "interpolate";
            default -> throw new IllegalArgumentException("Unreviewed HolyC sprite operation "+name);
        };
        return MethodHandles.lookup().findStatic(HcrtSprite.class,wrapper,
            method.type().insertParameterTypes(0,MethodHandle.class)).bindTo(method);
    }

    public static long copy(long dst,long src,long size) {
        // Both guest allocation ranges, including any borrowed frame, are
        // checked before this operation copies a packed record or payload.
        if(size<1 || size>MAX_BYTES) throw malformed("invalid copy size");
        int count=Math.toIntExact(size);
        boolean fromFrame=NativeMemory.frameBytesRemaining(src)>=size;
        boolean toFrame=NativeMemory.frameBytesRemaining(dst)>=size;
        if(!fromFrame && !toFrame) {
            if(!DataHeap.currentOwner().copyPayload(dst,src,size)) throw malformed("invalid guest memory");
            return dst;
        }
        var source=fromFrame
            ? DataHeap.currentOwner().view(MemorySegment.ofArray(NativeMemory.readFrame(src,count)))
            : allocationTail(src).asSlice(0,size);
        if(toFrame) NativeMemory.writeFrame(dst,source.toArray(BYTE),count);
        else DataHeap.View.copy(source,0,allocationTail(dst),0,size);
        return dst;
    }

    static String verify() {
        try {
            var lookup=MethodHandles.publicLookup();
            var g=Class.forName("HcrtCompiledGraphics");
            var storage=Class.forName("HcrtGameStorage");
            var raster=Class.forName("HcrtSpriteRaster");
            var create=lookup.findStatic(g,"DCNew",MethodType.methodType(long.class,long.class,long.class,long.class,long.class));
            var drop=lookup.findStatic(g,"DCDel",MethodType.methodType(void.class,long.class));
            var fill=lookup.findStatic(g,"DCFill",MethodType.methodType(void.class,long.class,long.class));
            var symmetry=lookup.findStatic(storage,"DCSymmetrySet",
                MethodType.methodType(long.class,long.class,long.class,long.class,long.class,long.class));
            var plot=checked(lookup.findStatic(raster,"Sprite3B",
                MethodType.methodType(void.class,long.class,long.class,long.class,long.class,long.class)));
            long dc=(long)create.invokeExact(64L,64L,0L,0L);
            try {
                fill.invokeExact(dc,0L);
                long sym=(long)symmetry.invokeExact(dc,29L,0L,29L,1L);
                if(sym!=1) throw new AssertionError("Native sprite fixture symmetry failed");
                var state=allocationTail(dc);
                long flagOffset=HcrtRaster.layout(4);
                state.set(INT,flagOffset,state.get(INT,flagOffset)|(int)HcrtRaster.layout(19));
                record Sprite(String name,long x,long y) {}
                for(var sample : new Sprite[]{new Sprite("talons-bitmap-7.bin",16,34),
                        new Sprite("talons-bitmap-8.bin",31,9),new Sprite("sprite-curves.bin",0,0)}) {
                    try(var input=HcrtSprite.class.getResourceAsStream("/"+sample.name())) {
                        if(input==null) throw new IllegalStateException("Absent sprite fixture "+sample.name());
                        byte[] bytes=input.readAllBytes();
                        long pointer=DataHeap.calloc(bytes.length,0);
                        if(pointer==0) throw new OutOfMemoryError("HolyC sprite fixture");
                        try {
                            DataHeap.View.copy(MemorySegment.ofArray(bytes),0,allocationTail(pointer),0,bytes.length);
                            plot.invokeExact(dc,sample.x(),sample.y(),0L,pointer);
                            try {
                                plot.invokeExact(dc,0L,0L,0L,pointer+bytes.length);
                                throw new AssertionError("Expired sprite start after binary payload accepted");
                            } catch(IllegalArgumentException rejected) {}
                        } finally { DataHeap.free(pointer); }
                    }
                }
                var body=allocationTail(state.get(ValueLayout.JAVA_LONG_UNALIGNED,HcrtRaster.layout(5))).asSlice(0,4096);
                var sha=java.security.MessageDigest.getInstance("SHA-256");
                return "boot-graphics-sprite "+java.util.HexFormat.of().formatHex(sha.digest(body.toArray(BYTE)));
            } finally { drop.invokeExact(dc); }
        } catch(RuntimeException | Error failure) { throw failure; }
        catch(Throwable failure) { throw new IllegalStateException("Verify original HolyC sprites",failure); }
    }

    // The internal point buffer belongs to this Sprite3 invocation, but
    // lighting callbacks can borrow it on another thread. Keep it shared.
    // On a thrown callback, release only live blocks from this invocation.
    private static final ThreadLocal<DrawScope> draws=new ThreadLocal<>();
    static final class DrawScope implements AutoCloseable {
        final DataHeap owner=DataHeap.currentOwner();
        final DrawScope previous=draws.get();
        final java.util.HashMap<Long,MemorySegment> live=new java.util.HashMap<>();

        DrawScope() { draws.set(this); }
        @Override public void close() {
            try {
                synchronized(owner) {
                    for(var block:live.values())
                        if(block.scope().isAlive()) DataHeap.free(block.address());
                }
            } finally {
                if(previous==null) draws.remove(); else draws.set(previous);
            }
        }
    }

    private static DrawScope drawScope() {
        var scope=draws.get();
        if(scope==null || scope.owner!=DataHeap.currentOwner())
            throw new IllegalStateException("No active sprite draw in this heap");
        return scope;
    }

    public static long drawAlloc(long bytes) {
        var scope=drawScope();
        if(bytes==0) return 0;
        long p=DataHeap.malloc(bytes,0);
        if(p==0) throw new OutOfMemoryError("HolyC sprite vertices");
        try {
            scope.live.put(p,scope.owner.allocation(p));
            return p;
        } catch(Throwable failure) {
            DataHeap.free(p);
            throw failure;
        }
    }

    public static void drawFree(long p) {
        if(p==0) return;
        var scope=drawScope();
        synchronized(scope.owner) {
            var block=scope.live.remove(p);
            if(block==null || !block.scope().isAlive()) throw malformed("not a live sprite vertex buffer");
            DataHeap.free(p);
        }
    }

    private static void rotate(MethodHandle generated,boolean matrix,long address,long x,long y,long z,long sprite,long arg)
            throws Throwable {
        long dc=HcrtRaster.spriteContext(address);
        var state=allocationTail(dc);
        var word=ValueLayout.JAVA_LONG_UNALIGNED;
        var flags=ValueLayout.JAVA_INT_UNALIGNED;
        long r=HcrtRaster.layout(9), f=HcrtRaster.layout(4);
        int mask=(int)HcrtRaster.layout(15);
        long old=state.get(word,r);
        int transform=state.get(flags,f)&mask;
        if(matrix) {
            if(!DataHeap.currentOwner().containsRange(arg,128)) throw malformed("truncated transform matrix");
        } else HcrtRaster.angle(Double.longBitsToDouble(arg));
        try(var scope=new DrawScope()) {
            try {
                generated.invokeExact(dc,HcrtRaster.bounded(x),HcrtRaster.bounded(y),HcrtRaster.depth(z),validated(sprite),arg);
            } finally {
                // A failed callback must not leave the temporary matrix installed.
                state.set(word,r,old);
                state.set(flags,f,(state.get(flags,f)&~mask)|transform);
            }
        }
    }

    public static MethodHandle checkedRotation(String name,MethodHandle target) throws ReflectiveOperationException {
        var lookup=MethodHandles.lookup();
        boolean matrix=name.equals("Sprite3Mat4x4B");
        if(!matrix) {
            if(!name.matches("Sprite3[XYZ]B")) throw malformed("unknown rotation");
            target=MethodHandles.filterArguments(target,5,lookup.findStatic(Double.class,"longBitsToDouble",
                MethodType.methodType(double.class,long.class)));
        }
        var scope=MethodHandles.insertArguments(lookup.findStatic(HcrtSprite.class,"rotate",
            target.type().insertParameterTypes(0,MethodHandle.class,boolean.class)),0,target,matrix);
        if(matrix) return scope;
        return MethodHandles.filterArguments(scope,5,lookup.findStatic(Double.class,"doubleToRawLongBits",
            MethodType.methodType(long.class,double.class)));
    }

    private static void draw(MethodHandle generated,long dc,long x,long y,long z,long sprite,long one)
            throws Throwable {
        try(var ignored=new DrawScope()) {
            generated.invokeExact(dc,x,y,z,sprite,one);
        }
    }

    public static MethodHandle checked(MethodHandle target) throws ReflectiveOperationException {
        var lookup=MethodHandles.lookup();
        var wellFormed=lookup.findStatic(HcrtSprite.class,"validated",MethodType.methodType(long.class,long.class));
        var dc=lookup.findStatic(HcrtRaster.class,"spriteContext",MethodType.methodType(long.class,long.class));
        var coord=lookup.findStatic(HcrtRaster.class,"bounded",MethodType.methodType(long.class,long.class));
        boolean translated=target.type().parameterCount()==5;
        if(translated) target=MethodHandles.dropArguments(target,5,long.class);
        var scoped=lookup.findStatic(HcrtSprite.class,"draw",
            target.type().insertParameterTypes(0,MethodHandle.class)).bindTo(target);
        if(translated) scoped=MethodHandles.insertArguments(scoped,5,0L);
        var depth=lookup.findStatic(HcrtRaster.class,"depth",MethodType.methodType(long.class,long.class));
        return MethodHandles.filterArguments(scoped,0,dc,coord,coord,depth,wellFormed);
    }
}
