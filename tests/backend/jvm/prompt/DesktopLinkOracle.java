package aiwnios.runtime;

/** Verify kernel-vs-application DataHeap domain isolation, Adam shared heap
 * grants, and low-budget constructor rollback without any separate GuestArena. */
public final class DesktopLinkOracle {
    private static void reject(Runnable operation) {
        try { operation.run(); }
        catch(IllegalArgumentException | IllegalStateException | IndexOutOfBoundsException expected) {return;}
        throw new AssertionError("Unexpected guest heap authority");
    }

    private static void domainIsolation() throws Exception {
        try(var heap=DataHeap.shared(1<<20)) {
            long kernel=heap.registerHeap(), producer=heap.registerHeap(), consumer=heap.registerHeap();
            try(var root=heap.enter(kernel)) {
                long adam=DataHeap.calloc(96,kernel), privateCell=DataHeap.calloc(8,kernel);
                long producerTask=DataHeap.calloc(96,producer), consumerTask=DataHeap.calloc(96,consumer);
                heap.store(adam+40,kernel,8);
                heap.store(producerTask+40,producer,8);
                heap.store(consumerTask+40,consumer,8);
                heap.store(privateCell,adam,8);
                try(var adamBind=heap.bindTask(adam,kernel);
                    var consBind=heap.bindTask(consumerTask,consumer);
                    var cell=heap.publishGlobal("adam_task",privateCell,8,heap::load)) {
                    long local, shared;
                    DataHeap.GuestBlocks prodBlocks, consBlocks;
                    try(var prodBind=heap.bindTask(producerTask,producer)) {
                    try(var scope=heap.enter(producer)) {
                        prodBlocks=new DataHeap.GuestBlocks();
                        try(var dom=prodBlocks.enter(producerTask)) {
                            local=prodBlocks.allocate(16,0);
                            shared=prodBlocks.allocate(16,adam);
                            if(!heap.chargedTo(heap.viewBase(local),producer) || !heap.chargedTo(heap.viewBase(shared),kernel))
                                throw new AssertionError("Wrong task or kernel charge");
                            if(!heap.isApplicationOwned(local) || !heap.isApplicationOwned(shared) ||
                               heap.isApplicationOwned(privateCell) || heap.isApplicationOwned(adam))
                                throw new AssertionError("Kernel/application ownership mismatch");
                            heap.store(local,11,8);
                            heap.store(shared+8,12,8);
                            // Foreign domain cannot see producer's local or ungranted shared block.
                            try(var siblingScope=heap.enter(consumer)) {
                                consBlocks=new DataHeap.GuestBlocks();
                                try(var consDom=consBlocks.enter(consumerTask)) {
                                    if(!heap.hiddenApplication(local) || !heap.hiddenApplication(shared))
                                        throw new AssertionError("Foreign application block not hidden");
                                    reject(()->heap.load(local,8));
                                    reject(()->heap.load(shared+8,8));
                                    reject(()->heap.store(shared+8,99,8));
                                    if(consBlocks.release(shared))
                                        throw new AssertionError("Ungranted release succeeded");
                                }
                            }
                            // Explicit grant of the kernel-heap block shares ONLY that block.
                            try(var grant=prodBlocks.share(shared,consBlocks,true)) {
                                try(var siblingScope=heap.enter(consumer);
                                    var consDom=consBlocks.enter(consumerTask)) {
                                    if(!heap.hiddenApplication(local) || heap.hiddenApplication(shared))
                                        throw new AssertionError("Grant visibility mismatch");
                                    reject(()->heap.load(local,8));
                                    if(heap.load(shared+8,8)!=12) throw new AssertionError("Lost granted allocation");
                                    heap.store(shared+8,33,8);
                                }
                                if(heap.load(shared+8,8)!=33) throw new AssertionError("Granted write not visible to producer");
                            }
                        }
                    }
                    // Grant closed: consumer can no longer read shared; re-grant across thread after producer retires.
                    try(var scope=heap.enter(producer); var dom=prodBlocks.enter(producerTask)) {
                        try(var grant=prodBlocks.share(shared,consBlocks,true)) {
                            var cross=new java.util.concurrent.FutureTask<Void>(()->{
                                try(var cScope=heap.enter(consumer); var cDom=consBlocks.enter(consumerTask)) {
                                    if(DataHeap.msize(shared)!=72 || heap.load(shared+8,8)!=33)
                                        throw new AssertionError("Shared alias or MSize lost");
                                    heap.store(shared+8,97,8);
                                    if(heap.load(shared+8,8)!=97 || !consBlocks.release(shared) || consBlocks.release(shared))
                                        throw new AssertionError("Shared release did not retire exactly once");
                                    reject(()->heap.load(shared+8,8));
                                }
                                return null;
                            });
                            Thread.ofPlatform().start(cross);
                            cross.get(10,java.util.concurrent.TimeUnit.SECONDS);
                        }
                    }
                    }
                    heap.retireHeap(producer);
                    if(heap.containsRange(local,1) || heap.containsRange(shared,1))
                        throw new AssertionError("Retirement or release left dangling allocation");
                }
            }
            heap.retireHeap(consumer);
            heap.retireHeap(kernel);
        }
        System.out.println("Kernel/application DataHeap domains: isolation, Adam shared grants, retirement and cross-thread release OK");
    }

    public static void main(String[] args) throws Exception {
        domainIsolation();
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
        System.out.println("Desktop constructor budget, partial rollback and stale alias: OK");
    }
}
