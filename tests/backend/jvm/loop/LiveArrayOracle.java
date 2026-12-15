package aiwnios.runtime;

import java.nio.file.Files;
import java.nio.file.Path;
import java.lang.foreign.ValueLayout;

/** Actual data memory belongs to the calling guest, not the compiler heap. */
public final class LiveArrayOracle {
    private static void rejected(Runnable operation) {
        try { operation.run(); }
        catch(IndexOutOfBoundsException | ArithmeticException expected) {return;}
        throw new AssertionError("Invalid live guest byte span was accepted");
    }

    private static void checkedBulk(long array,long bytes) {
        LiveDataMemory.MemSet(array,0x53,32);
        rejected(()->LiveDataMemory.MemSet(array+30,0,3));
        rejected(()->LiveDataMemory.MemSet(array,0,-1));
        rejected(()->LiveDataMemory.Bts(array,256));
        rejected(()->LiveDataMemory.Btc(array,-1));
        rejected(()->LiveDataMemory.Btr(array+2,-17));
        rejected(()->LiveDataMemory.Bt(array,Long.MAX_VALUE));
        rejected(()->LiveDataMemory.LBEqu(array,Long.MIN_VALUE,1));
        rejected(()->LiveDataMemory.MemSetU16(array+29,42,2));
        rejected(()->LiveDataMemory.MemSetU32(array+29,42,1));
        rejected(()->LiveDataMemory.MemSetU64(array,42,Long.MAX_VALUE));
        rejected(()->LiveDataMemory.MemCpy(array,bytes,5));
        rejected(()->LiveDataMemory.MemCpy(array+30,bytes,4));
        rejected(()->LiveDataMemory.MemCmp(array,bytes,5));
        rejected(()->LiveDataMemory.MemCmp(bytes,array,5));
        if(LiveDataMemory.MemCmp(0,0,0)!=0 || LiveDataMemory.MemCpy(0,0,0)!=0 ||
           LiveDataMemory.MemSet(0,42,0)!=0) throw new AssertionError("Wrong empty-span result");
        for(int i=0;i<32;i++)
            if(LiveDataMemory.load(array+i,1)!=0x53)
                throw new AssertionError("Rejected bulk operation partially mutated storage");
        try(var other=new DataHeap(65536); var scope=other.enter(other.registerHeap())) {
            long foreign=DataHeap.calloc(32,0);
            rejected(()->LiveDataMemory.MemCpy(foreign,array,1));
            rejected(()->LiveDataMemory.MemCpy(array,foreign,1));
            rejected(()->LiveDataMemory.MemSet(array,1,1));
        }
        DataHeap.free(bytes);
        rejected(()->LiveDataMemory.MemSet(bytes,1,1));
    }

    private static void checkedQueue(long nodes) {
        long head=nodes, entry=nodes+16;
        LiveDataMemory.QueInit(head);
        LiveDataMemory.QueInit(entry);
        LiveDataMemory.store(head,entry+1,8);
        rejected(()->LiveDataMemory.QueIns(entry,head));
        if(LiveDataMemory.load(entry,8)!=entry || LiveDataMemory.load(entry+8,8)!=entry)
            throw new AssertionError("Invalid next link partially inserted an entry");
        LiveDataMemory.QueInit(head);
        LiveDataMemory.store(entry,head,8);
        LiveDataMemory.store(entry+8,0,8);
        rejected(()->LiveDataMemory.QueRem(entry));
        if(LiveDataMemory.load(head+8,8)!=head)
            throw new AssertionError("Invalid last link partially removed an entry");
        LiveDataMemory.store(head,entry,8);
        LiveDataMemory.store(entry,entry,8);
        LiveDataMemory.store(entry+8,head,8);
        try { LiveDataMemory.QueCnt(head); }
        catch(IllegalArgumentException expected) {return;}
        throw new AssertionError("Queue cycle missing its sentinel was accepted");
    }

    public static void main(String[] args) throws Throwable {
        var module=LoopHost.compile(Files.readAllBytes(Path.of(args[0])));
        try(var heap=new DataHeap(65536); var scope=heap.enter(heap.registerHeap())) {
            long array=DataHeap.calloc(32,0);
            long bytes=DataHeap.calloc(4,0);
            long[] start={12,-7,63,-128};
            for(int i=0;i<4;i++) heap.allocation(array).setAtIndex(ValueLayout.JAVA_LONG,i,start[i]);
            for(int i=0;i<4;i++) {
                long n=module.invoke("BumpCell",array,i,3*i-7);
                long sum=module.invoke("SumCells",array,4);
                long v=module.invoke("WriteByte",bytes,i,130+i*145);
                System.out.printf("array %d %d %d %d%n",i,n,sum,v);
            }
            for(long x:new long[]{-7,1,7,21}) {
                System.out.printf("local-array %d %d %d%n",x,
                    module.invoke("LocalPair",x), module.invoke("SumRecursive",x));
            }
            for(int i=0;i<2048;i++) {
                try {module.invoke("LocalDiv",0); throw new AssertionError("Division by zero did not trap");}
                catch(ArithmeticException expected) {}
            }
            if(module.invoke("LocalDiv",2)!=9)
                throw new AssertionError("Exceptional exits did not leave the frame usable");
            if(module.invoke("SumCells",array+8,3)!=-75)
                throw new AssertionError("Wrong result for interior pointer");
            for(long p:new long[]{0,array+31,array+32}) {
                try { module.invoke("BumpCell",p,0,1); }
                catch(IndexOutOfBoundsException expected) { continue; }
                throw new AssertionError("Out-of-range pointer was accepted");
            }
            checkedBulk(array,bytes);
            checkedQueue(array);
        }
    }
}
