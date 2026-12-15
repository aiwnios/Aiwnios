package aiwnios.runtime;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;

/** Checked bindings for memory operations issued by live-compiled code.
 * Only payloads in the calling guest's current heap context are eligible. */
public final class LiveDataMemory {
    private LiveDataMemory() {}
    private static MemorySegment range(long addr,int width) {
        var tail=DataHeap.currentOwner().allocationTail(addr);
        if(tail==null || tail.byteSize()<width)
            throw new IndexOutOfBoundsException("Live HolyC access is outside a guest allocation");
        return tail;
    }
    public static long enterFrame(int bytes) {
        if(bytes<1 || bytes>65536) throw new IllegalArgumentException("Invalid live guest frame extent");
        long address=DataHeap.calloc(bytes,0);
        if(address==0) throw new OutOfMemoryError("HolyC local frame");
        return address;
    }
    public static void leaveFrame(long address) { DataHeap.free(address); }
    public static double loadF64(long addr) {
        return range(addr,Double.BYTES).get(ValueLayout.JAVA_DOUBLE_UNALIGNED,0);
    }
    public static void storeF64(long addr,double value) {
        range(addr,Double.BYTES).set(ValueLayout.JAVA_DOUBLE_UNALIGNED,0,value);
    }
    public static long load(long addr,int mode) {
        return switch(mode) {
        case 1 -> Byte.toUnsignedLong(range(addr,1).get(ValueLayout.JAVA_BYTE,0));
        case 2 -> Short.toUnsignedLong(range(addr,2).get(ValueLayout.JAVA_SHORT_UNALIGNED,0));
        case 4 -> Integer.toUnsignedLong(range(addr,4).get(ValueLayout.JAVA_INT_UNALIGNED,0));
        case 8 -> range(addr,8).get(ValueLayout.JAVA_LONG_UNALIGNED,0);
        case 0x11 -> range(addr,1).get(ValueLayout.JAVA_BYTE,0);
        case 0x12 -> range(addr,2).get(ValueLayout.JAVA_SHORT_UNALIGNED,0);
        case 0x14 -> range(addr,4).get(ValueLayout.JAVA_INT_UNALIGNED,0);
        default -> throw new IllegalArgumentException("Unsupported HolyC load width");
        };
    }
    public static void store(long addr,long bits,int width) {
        switch(width) {
        case 1 -> range(addr,1).set(ValueLayout.JAVA_BYTE,0,(byte)bits);
        case 2 -> range(addr,2).set(ValueLayout.JAVA_SHORT_UNALIGNED,0,(short)bits);
        case 4 -> range(addr,4).set(ValueLayout.JAVA_INT_UNALIGNED,0,(int)bits);
        case 8 -> range(addr,8).set(ValueLayout.JAVA_LONG_UNALIGNED,0,bits);
        default -> throw new IllegalArgumentException("Unsupported HolyC store width");
        }
    }
}
