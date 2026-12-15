# JVM Aiwnios data heap prototype

This Aiwnios host component implements ordinary **data** allocations for
trusted generated JVM bytecode. AIR still owns bytecode generation and managed
call dispatch. The heap does not turn an arbitrary pointer into an allocation
or provide a native allocator for classfiles.

A JVM host creates a budgeted `aiwnios.runtime.DataHeap`, registers a heap
handle, and enters a scope assigning that handle as the current default.
`__MAlloc` and `__CAlloc` can be bound to `DataHeap.malloc` and
`DataHeap.calloc` with AIR's managed signature `JJ:J`. Bind `MSize` and
`Free` with `J:J`; the zero carrier from JVM `Free` is ignored. Zero handles
select the scoped default, corresponding to native `Fs->heap`; an explicit
nonzero selector can be a registered heap or an explicitly bound guest task in
the same active context. Calls from another thread or outside a live scope fail
instead of guessing at native state.

For the task route, the host uses `heap.bindTask(guestAddress, heapHandle)`,
which requires the base of a live allocation owned by this DataHeap. The
allocation must contain at least the 48-byte prefix of the guest `CTask`.
The original guest initialization must set its `data_heap` field before the
first allocation through that task. The host checks that this field equals
the registered heap handle, rejects a conflicting heap signature, and never
reads an unknown address. Binding neither overwrites that field nor sets the
default scope. Close the binding before reassigning the task's heap. Freeing
the task also removes the route; blocks previously allocated by the task
still belong to its data heap. Closing the DataHeap revokes every binding.

The guest `CTask` from `Src/KernelA.HH` has the signature at +8, `code_heap`
at +32, and `data_heap` at +40. This is separate from the native x86-64 Linux
C struct in `c/aiwn_mem.h`, whose `heap` is at +2304. No native CTask object,
code heap, executable memory, or substitute TaskInit is supplied.

The modeled 64-bit non-bounds-check layout has a 56-byte `CMemUnused`
header immediately before the returned base, including its registered heap
pointer at -40, caller locations at -32/-24, arena index 0 at -16, and total
block size at -8. The handle exposes the data-heap signature and live-use
counter at the applicable `CHeapCtrl` offsets. This is a layout subset, not
a fully initialized native CHeapCtrl. Requests of up to 968 bytes round their
header-inclusive size to a power of two; larger requests keep their exact
size. For example, an ordinary 3,126-byte request has `MSize=3126`. CAlloc's
requested bytes are zero. FFM also clears new storage for MAlloc and any
padding; native allocation does not promise these contents. Zero size
returns null, `Free(NULL)` is a no-op, `MSize(NULL)` is zero, and exhausting
the explicit byte budget returns null for allocation. The budget counts
control blocks, headers, alignment and live payload, not the JVM's own
bookkeeping overhead.

Only live base addresses owned by the active context are accepted by
`MSize` and `Free`; invalid or interior addresses are never dereferenced
by these routines. Scope closure restores the previous default; context
closure releases remaining allocations. Code heaps, foreign or native task-pointer
arguments, aligned aliases, native free/used queues, page statistics,
bounds-check-mode layout and thread migration are out of scope. An address
may be reused by an allocator after free. The registry does not make AIR's
raw loads and stores safe: generated code can still misuse stale addresses
or access memory outside a live block. Do not mix these pointers with
native Aiwnios allocators or run untrusted code.

The focused Linux x86-64 oracle compiles the actual `c/mem.c` and compares its
outputs with functions exported through the self-hosted HolyC tool. It
requires a JDK 22+ and an AIR tree with managed calls:

```sh
python3 tests/backend/jvm/test_data_heap.py ./aiwnios /path/to/boot /path/to/build
```

This checks 3,300 native-vs-JVM rows for size rounding, payload zeros, scoped
default, explicit heap and task routing, native header coordinates, cleanup
and invalid-pointer handling. A self-hosted HolyC fixture also verifies the
guest's `data_heap` offset and adjacent field canaries. The 3,126-byte fixture is a focused allocation
test, not evidence that the actual HCRT initializer ran.


## Empty task heap controls

`HeapBootstrap` models the two x86-64 Linux `HeapCtrlInit(NULL, task, flag)`
calls made by HolyC `TaskInit`. Construct it with the base of a live task
allocation owned by the supplied `DataHeap`. Bind its instance method
`heapCtrlInit(long, long, long): long` as a managed Java import with signature
`JJJ:J`. The shim accepts only that task, a null first argument, and flags 0
or 1. It does not write fields into the caller's task.

The data descriptor is a newly registered `DataHeap` handle. The code
descriptor is only a correctly tagged empty control structure, backed
by non-executable Java-owned storage. It is not accepted by the data
allocator and does not support JIT code or executable allocation. Both
controls use the native 1,096-byte layout, empty self-linked queues, and
one stable Java-owned sentinel. Closing `HeapBootstrap` closes the code
descriptor; the data descriptor is valid until its `DataHeap` closes.
Keep the task live while guest code can read its owner pointer.

Compare the exact descriptor fields with the real C initializer and run the
two managed calls through generated AIR bytecode:

```sh
python3 tests/backend/jvm/test_heap_bootstrap.py /path/to/airc /path/to/native-build \
  --air-runtime /path/to/AIR --jdk /path/to/jdk-27
```

This tests the heap initializer import, not the complete HolyC
`TaskInit` or full HCRT startup.


## Managed StrNew

Bind the HolyC symbol `StrNew` to
`aiwnios/runtime/GuestStrings.strNew:(JJ)J`. Enter a
`GuestStrings.enter(heap)` scope inside the active `DataHeap` scope.
The shim reads only a live allocation payload in that data heap or an
explicitly registered, bounded Java-owned native segment. For example,
register the `MemorySegment` returned by `Arena.allocateFrom("/Home")`
with `scope.registerSource(segment)` and pass its address to guest code.
Keep the segment owner live while it is in use. The registration does
not adopt or free it.

Interior pointers can be used, but the terminating NUL must fit in the
remaining registered extent. The shim rejects stale and unregistered
pointers; it does not search allocator headers or size-class padding.
It copies bytes through the NUL, without decoding the bytes or invoking
native `StrNew`. A null source allocates a one-byte empty string. The
destination follows the usual `DataHeap` default, explicit heap, or
registered task route. Allocation failure returns zero.

Compare the managed import with the actual HolyC `StrNew` using:

```sh
python3 tests/backend/jvm/test_guest_strings.py /path/to/aiwnios /path/to/boot \
  --jdk /path/to/jdk-27
```


A generated class with embedded AIR literals can supply strings after
`scope.registerModule(TheGeneratedClass.class)` explicitly adds that
class as a source. The scope retains the exact class identity while
registered. The AIR `ModuleBlobs` runtime checks the blob extent before
reading any bytes, and never accepts a pointer from another class's
storage merely because it has the same binary name. Close the registration
to revoke it. To test both region kinds, add
`--air-runtime /path/to/companion/AIR --blob-emitter /path/to/air_emit_jvm_blobs`
to the command.

## Opt-in shared heap for Java-thread task dispatch

`DataHeap.shared(maxBytes)` permits explicit heap scopes on multiple Java
threads, including virtual threads. Allocator metadata operations are
serialized and each Java thread has its own active heap scope. The creator
can close the heap only after all scopes have exited. The default constructor
still confines the heap to its creating thread.

This does not make AIR raw-pointer loads/stores atomic or give a parked
task's addresses a lifetime guarantee. The scheduler must coordinate guest
reads, writes and release of any memory that a guest still uses.

After task exit, the host may retire a heap with `retireHeap(handle)`. This
requires no active scope or task binding against that heap and refuses to
reclaim a block that still backs a registered task. It releases the heap's
control block and allocations, including stack backing, without touching
the parent heap. The scheduler must already have removed the task from all
guest queues and stopped anyone holding escaped addresses.
