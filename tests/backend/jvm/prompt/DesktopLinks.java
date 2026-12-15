package aiwnios.runtime;

import air.runtime.TaskContext;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.lang.classfile.ClassFile;
import java.lang.classfile.instruction.InvokeDynamicInstruction;
import java.lang.classfile.instruction.InvokeInstruction;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.reflect.Modifier;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.HexFormat;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;

/**
 * Link existing AIR desktop modules to the live compiler. These are trusted
 * image modules (also used by boot), NOT a loader for arbitrary class files.
 * The build joins declarations to real methods by source unit, full type
 * shape, descriptor and direct effects. The guards constrain live callers,
 * who unlike boot can pass arbitrary integers as pointers.
 */
final class DesktopLinks {
    private static final String VERSION="AIWNIOS-DESKTOP-LINKS-1";
    private static final String WIN="HcrtCompiledGraphics", MOUSE="HcrtCompiledMouse", DOC="HcrtCompiledDolDoc";
    private enum Effect {
        POINTER_INPUT, SLEEP, PIXEL, WINDOW, WINDOW_LOCKED, TASK_UPDATE, SCROLL,
        DOC_CREATE, DOC_DESTROY, DOC_READ
    }
    private record Rule(String owner,String source,String shape,Effect effect,Set<String> imports) {
        Rule(String owner,String source,String shape,Effect effect,String... imports) {
            this(owner,source,shape,effect,Set.of(imports));
        }
    }

    // Only reviewed dependency shapes. No list of target method names.
    private static final List<Rule> RULES=List.of(
        new Rule(MOUSE,"Mouse.HC","U0(I64i,I64i,I64i,I64i,I64i)",Effect.POINTER_INPUT,
                 "HcrtMouse.mouse","HcrtTaskRuntime.text","MsHardSet","MsUpdate"),
        new Rule(MOUSE,"Mouse.HC","U0(I64i,I64i,I64i,I64i,I64i)",Effect.POINTER_INPUT,
                 "HcrtKeyboard.counts","HcrtMouse.grid","HcrtMouse.hardware","MsHardSetPost","MsHardSetPre"),
        new Rule(WIN,"KMisc.HC","U0(I64i)",Effect.SLEEP,"GuestScheduler.yieldTask","air/runtime/TaskContext.load"),
        new Rule(WIN,"GrAsm.HC","U64i(CTask*,I64i,I64i)",Effect.PIXEL,"HcrtGraphics.graphics"),
        new Rule(WIN,"Display.HC","U64i(I64i,I64i,CTask*,I64i)",Effect.WINDOW,
                 "TaskValidate","air/runtime/TaskContext.load"),
        new Rule(WIN,"Display.HC","U0(CTask*)",Effect.WINDOW_LOCKED,
                 "BreakLock","HcrtTaskRuntime.breakUnlock","air/runtime/TaskContext.load"),
        new Rule(WIN,"KTask.HC","U0(CTask*,U64i)",Effect.TASK_UPDATE,
                 "BreakLock","HcrtGraphics.pause","HcrtKernel.ctrls","HcrtKernel.semas",
                 "HcrtTaskRuntime.breakUnlock","WinDerivedValsUpdate",
                 "air/runtime/NativeCalls.invokeManaged","air/runtime/TaskContext.load"),
        new Rule(WIN,"Win.HC","U0(CTask*,CD3I64*)",Effect.SCROLL),
        new Rule(DOC,"DocNew.HC","CDoc*(U8i*,CTask*)",Effect.DOC_CREATE,
                 "DataHeap.objectPart","DocRst","HcrtDolDoc.blkdev",
                 "HcrtDolDoc.leftClick","HcrtDolDoc.stringCopy","air/runtime/TaskContext.load"),
        new Rule(DOC,"DocNew.HC","U0(CDoc*)",Effect.DOC_DESTROY,
                 "DocLock","DocRst","DocUnlock","HcrtDolDoc.free"),
        new Rule(DOC,"DocRecalcLib.HC","I64i(CDoc*,I64i,I64i)",Effect.DOC_READ,
                 "HcrtCompiledGraphics.SqrI64")
    );

    private static String type(KernelExports.Type t) {
        if((t.flags()&~1)!=0 || t.depth()<0 || t.depth()>1)
            throw new IllegalStateException("Unsupported member qualifiers");
        int raw=switch(t.name()) {
            case "I64i" -> 7; case "U64i" -> 8; case "U0" -> -1; case "U8i" -> 2;
            default -> 9;
        };
        if(t.raw()!=raw) throw new IllegalStateException("Unexpected HCRT type representation: "+t);
        return t.name()+"*".repeat(t.depth());
    }

    private static String shape(KernelExports.Prototype fn) {
        return type(fn.result())+"("+String.join(",",fn.args().stream().map(DesktopLinks::type).toList())+")";
    }

    private static String digest(byte[] bytes) throws Exception {
        return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(bytes));
    }

    private static Set<String> imports(String owner,java.lang.classfile.MethodModel method) {
        var imports=new HashSet<String>();
        for(var item:method.code().orElseThrow()) {
            if(item instanceof InvokeDynamicInstruction) return Set.of("unsupported");
            if(!(item instanceof InvokeInstruction call)) continue;
            if(call.opcode()!=java.lang.classfile.Opcode.INVOKESTATIC) return Set.of("unsupported");
            var klass=call.owner().asInternalName();
            var name=call.name().stringValue();
            if(klass.equals("air/runtime/NativeMemory") && Set.of("allocateFrame","freeFrame","load64",
                "loadU16","loadU32","loadI32","loadF64","store32","store64","bitOp").contains(name)) continue;
            if(klass.equals("java/lang/Double") && Set.of("doubleToRawLongBits","longBitsToDouble").contains(name)) continue;
            if(klass.equals("java/lang/Long") && name.equals("compareUnsigned")) continue;
            if(klass.equals(owner)) imports.add(name);
            else imports.add((klass.startsWith("aiwnios/runtime/")?klass.substring(16):klass)+"."+name);
        }
        return imports;
    }

    /** Invoked once by the image build, after Cmp/AIR and the desktop modules. */
    public static void main(String[] args) throws Exception {
        var root=Path.of(args[0]);
        var sources=new HashMap<String,String>();
        for(var line:Files.readAllLines(Path.of(args[1]))) {
            var f=line.split("\t",-1);
            if(f.length!=3 || sources.putIfAbsent(f[0],f[1])!=null)
                throw new IllegalStateException("Duplicate or corrupt HCRT origin");
        }
        var hosts=new HashSet<String>();
        for(var line:Files.readAllLines(Path.of(args[2]))) hosts.add(line.split("\t",-1)[0]);
        var links=new TreeMap<String,String>();
        for(var owner:RULES.stream().map(Rule::owner).distinct().toList()) {
            var file=root.resolve(owner+".class");
            if(!Files.exists(file)) continue; // headless / subset images
            var image=Files.readAllBytes(file);
            var fingerprint=digest(image);
            var klass=ClassFile.of().parse(image);
            if(!klass.thisClass().asInternalName().equals(owner)) throw new IllegalStateException("Unexpected AIR owner");
            for(var method:klass.methods()) {
                var name=method.methodName().stringValue();
                var source=sources.get(name);
                int flags=method.flags().flagsMask();
                if(source==null || hosts.contains(name) || !Modifier.isPublic(flags) || !Modifier.isStatic(flags) ||
                    method.code().isEmpty()) continue;
                if(RULES.stream().noneMatch(r->r.owner().equals(owner) && r.source().equals(source))) continue;
                var descriptor=method.methodType().stringValue();
                KernelExports.Prototype fn;
                String shape;
                try {
                    fn=KernelExports.signature(name);
                    fn.defaults();
                    shape=shape(fn);
                } catch(IllegalStateException unsupported) {continue;}
                if(!descriptor.equals(fn.descriptor().descriptorString())) continue;
                var edges=imports(owner,method);
                for(int idx=0;idx<RULES.size();idx++) {
                    var rule=RULES.get(idx);
                    if(rule.owner().equals(owner) && rule.source().equals(source) &&
                       rule.shape().equals(shape) && rule.imports().equals(edges)) {
                        var row=String.join("\t",name,owner,descriptor,source,rule.effect().name(),Integer.toString(idx),fingerprint);
                        if(links.putIfAbsent(name,row)!=null) throw new IllegalStateException("Ambiguous HCRT provider "+name);
                    }
                }
            }
        }
        var lines=new ArrayList<String>();
        lines.add(VERSION);
        lines.addAll(links.values());
        Files.write(root.resolve("hcrt-links.tsv"),lines,StandardCharsets.US_ASCII);
        System.out.println("Desktop AIR links: "+links.size());
    }

    static List<KernelExports.Target> bind(ClassLoader loader,Set<String> existing,MethodHandle checkpoint,
                                           MethodHandle graphics) throws Throwable {
        try(var in=DesktopLinks.class.getResourceAsStream("/hcrt-links.tsv")) {
            if(in==null) return List.of(); // Old or standalone prompt.
            var lines=new BufferedReader(new InputStreamReader(in,StandardCharsets.US_ASCII));
            if(!VERSION.equals(lines.readLine())) throw new IllegalStateException("Bad desktop manifest");
            var names=new HashSet<String>();
            var modules=new HashMap<String,String>();
            var result=new ArrayList<KernelExports.Target>();
            var guard=new DesktopLinks(graphics);
            var invoke=MethodHandles.lookup().findVirtual(DesktopLinks.class,"invoke",
                MethodType.methodType(long.class,Effect.class,MethodHandle.class,long[].class)).bindTo(guard);
            String row;
            while((row=lines.readLine())!=null) {
                var f=row.split("\t",-1);
                if(f.length!=7 || !names.add(f[0])) throw new IllegalStateException("Invalid desktop row");
                var fn=KernelExports.signature(f[0]);
                var rule=RULES.get(Integer.parseInt(f[5]));
                if(!rule.owner().equals(f[1]) || !fn.descriptor().descriptorString().equals(f[2]) ||
                   !rule.source().equals(f[3]) || !rule.effect().name().equals(f[4]) || !rule.shape().equals(shape(fn)))
                    throw new IllegalStateException("Desktop ABI changed: "+f[0]);
                if(!modules.containsKey(f[1])) {
                    try(var bytes=loader.getResourceAsStream(f[1]+".class")) {
                        if(bytes==null) throw new IllegalStateException("Missing desktop owner");
                        modules.put(f[1],digest(bytes.readAllBytes()));
                    }
                }
                if(!modules.get(f[1]).equals(f[6])) throw new IllegalStateException("Stale desktop module");
                if(existing.contains(f[0])) continue; // Prefer established platform adapters.
                fn.defaults();
                var module=Class.forName(rule.owner(),false,loader);
                var target=MethodHandles.publicLookup().findStatic(module,fn.name(),fn.descriptor());
                if(rule.effect()==Effect.SLEEP) target=MethodHandles.filterReturnValue(target,checkpoint);
                if(fn.descriptor().returnType()==void.class)
                    target=MethodHandles.filterReturnValue(target,MethodHandles.constant(long.class,0L));
                var spread=target.asSpreader(long[].class,fn.args().size());
                var bound=MethodHandles.insertArguments(invoke,0,rule.effect(),spread)
                    .asCollector(long[].class,fn.args().size()).asType(fn.descriptor());
                result.add(KernelExports.target(fn.name(),bound));
            }
            return List.copyOf(result);
        }
    }

    private final MethodHandle graphics;
    private final Map<Long,OwnedDoc> documents=new HashMap<>();
    private DesktopLinks(MethodHandle graphics) {this.graphics=graphics;}
    private static void require(boolean valid) {
        if(!valid) throw new IllegalArgumentException("Invalid desktop object, coordinate or task");
    }
    private static void self(long address,long fs) {require(address==0 || address==fs);}
    private static long field(String name) {return KernelTypes.memberOffset("CDoc",name);}
    private static final ValueLayout.OfLong LONG=ValueLayout.JAVA_LONG_UNALIGNED;
    private record OwnedDoc(long task,DataHeap.View doc,DataHeap.View find,DataHeap.View buffer,
                            long findAddress,long bufferAddress,int signature) {
        static OwnedDoc track(DataHeap heap,long fs,long address) {
            var doc=heap.viewBase(address);
            require(doc.byteSize()==KernelTypes.recordBytes("CDoc"));
            long find=doc.get(LONG,field("find_replace")),buffer=doc.get(LONG,field("dollar_buf"));
            return new OwnedDoc(fs,doc,heap.viewBase(find),heap.viewBase(buffer),find,buffer,
                doc.get(ValueLayout.JAVA_INT_UNALIGNED,field("doc_signature")));
        }
        // Views retain allocation identity, not merely an address that can be recycled.
        void check(long fs,long address) {
            require(fs==task && signature!=0 && doc.get(ValueLayout.JAVA_INT_UNALIGNED,field("doc_signature"))==signature);
            require(doc.get(LONG,field("find_replace"))==findAddress && doc.get(LONG,field("dollar_buf"))==bufferAddress);
            find.get(ValueLayout.JAVA_BYTE,0);
            buffer.get(ValueLayout.JAVA_BYTE,0);
            require(doc.get(LONG,field("mem_task"))==task && doc.get(LONG,field("win_task"))==task);
            require(doc.get(LONG,field("locked_flags"))==0 && doc.get(LONG,field("owning_task"))==0);
            // Destruction walks these three intrusive lists. Only empty rings
            // are supported until the editor also tracks its owned nodes.
            for(String head:List.of("head","undo_head","bin_head")) {
                long offset=field(head);
                if(doc.get(LONG,offset)!=address+offset || doc.get(LONG,offset+8)!=address+offset)
                    throw new PromptHost.SourceFailure("Desktop: only linked empty documents are supported");
            }
        }
    }
    private long invoke(Effect effect,MethodHandle call,long[] args) throws Throwable {
        try {
            return checked(effect,call,args);
        } catch(PromptHost.SourceFailure failure) {
            throw failure;
        } catch(IllegalArgumentException | IllegalStateException | IndexOutOfBoundsException rejected) {
            throw new PromptHost.SourceFailure("Desktop "+effect+": "+rejected.getMessage());
        }
    }

    private long checked(Effect effect,MethodHandle call,long[] args) throws Throwable {
        long gr=(long)graphics.invokeExact(); // Requires the live desktop scope.
        long fs=TaskContext.load(0,0xf0);
        require(gr!=0 && fs!=0);
        var heap=DataHeap.currentOwner();
        switch(effect) {
            case SLEEP,POINTER_INPUT -> {}
            case WINDOW -> self(args[2],fs);
            case TASK_UPDATE,WINDOW_LOCKED -> {
                self(args[0],fs);
                long flags=LiveDataMemory.load(fs+KernelTypes.taskFlagsOffset("task_flags"),4);
                boolean locked=(flags&(1L<<KernelTypes.integerLiteral("TASKf_TASK_LOCK")))!=0;
                require(locked==(effect==Effect.WINDOW_LOCKED));
            }
            case PIXEL -> {
                require(args[0]==fs);
                long cols=KernelTypes.integerLiteral("TEXT_COLS"),rows=KernelTypes.integerLiteral("TEXT_ROWS");
                require(cols==80 && args[1]>=0 && args[2]>=0 && (args[1]>>3)<cols && (args[2]>>3)<rows);
                long cells=LiveDataMemory.load(gr+KernelTypes.memberOffset("CGrGlbls","win_z_buf"),8);
                require(heap.containsRange(cells,Math.multiplyExact(rows,cols*Short.BYTES)));
            }
            case SCROLL -> {
                synchronized(heap) {
                    require(args[0]==fs && heap.containsRange(args[1],KernelTypes.recordBytes("CD3I64")));
                    return (long)call.invokeExact(args);
                }
            }
            case DOC_CREATE -> {
                self(args[1],fs);
                synchronized(heap) {
                    require(documents.size()<128);
                    if(args[0]!=0)
                        require(PromptHost.desktopString(args[0]).length<=KernelTypes.recordBytes("CEdFileName")-
                            KernelTypes.memberOffset("CEdFileName","name"));
                    try(var parts=new DataHeap.Construction(3)) {
                        long address=(long)call.invokeExact(args);
                        var doc=OwnedDoc.track(heap,fs,address);
                        doc.check(fs,address);
                        parts.commit();
                        documents.put(address,doc);
                        return address;
                    }
                }
            }
            case DOC_DESTROY,DOC_READ -> {
                synchronized(heap) {
                    if(effect==Effect.DOC_DESTROY && args[0]==0) return 0L;
                    var doc=documents.get(args[0]);
                    require(doc!=null);
                    doc.check(fs,args[0]);
                    long result=(long)call.invokeExact(args);
                    if(effect==Effect.DOC_DESTROY) documents.remove(args[0]);
                    return result;
                }
            }
        }
        return (long)call.invokeExact(args);
    }
}
