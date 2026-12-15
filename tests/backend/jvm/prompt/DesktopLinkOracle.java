package aiwnios.runtime;

/** Low-budget constructor must abort before generated code dereferences null,
 * release previous parts and leave the caller's heap and aliases coherent. */
public final class DesktopLinkOracle {
    public static void main(String[] args) {
        try(var heap=new DataHeap(1500);var scope=heap.enter(heap.registerHeap())) {
            synchronized(heap) {
                long first=0;
                DataHeap.View alias=null;
                try(var parts=new DataHeap.Construction(2)) {
                    first=DataHeap.objectPart(128,0);
                    alias=heap.viewBase(first);
                    DataHeap.objectPart(128,0);
                    throw new AssertionError("Unexpected allocation past guest budget");
                } catch(IllegalStateException expected) {
                    if(!expected.getMessage().contains("Insufficient guest heap")) throw expected;
                }
                if(first==0 || alias==null || heap.containsRange(first,1))
                    throw new AssertionError("Partially allocated object leaked");
                try(var parts=new DataHeap.Construction(1)) {
                    long next=DataHeap.objectPart(128,0);
                    parts.commit();
                    if(!heap.containsRange(next,128)) throw new AssertionError("Lost committed allocation");
                    try {
                        alias.get(java.lang.foreign.ValueLayout.JAVA_BYTE,0);
                        throw new AssertionError("Stale alias read a recycled object");
                    } catch(IllegalStateException expected) {
                        if(!expected.getMessage().contains("Expired")) throw expected;
                    }
                    DataHeap.free(next);
                }
            }
        }
        System.out.println("Desktop constructor budget, partial rollback, stale alias, commit: OK");
    }
}
