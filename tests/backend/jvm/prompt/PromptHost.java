package aiwnios.runtime;

import air.runtime.AirWordClass;
import air.runtime.ModuleBlobs;
import air.runtime.TaskContext;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicLong;

import static aiwnios.runtime.HolyCLexHost.method;

/** Terminal entry to the original HolyC ExeCmdLine loop. */
public final class PromptHost {
    private static final long FS=0xf0;
    private static final long COMPILER=0x72656c69706d6f43L; // HolyC 'Compiler', low byte first
    private static final AtomicLong NEXT=new AtomicLong();
    private static final ThreadLocal<Session> ACTIVE=new ThreadLocal<>();
    private static final ValueLayout.OfLong LONG=ValueLayout.JAVA_LONG_UNALIGNED;

    public record Result(long returned,long answer,long type,boolean newAnswer,double seconds) {}

    public record SessionResult(int commands,int errors,Result last,int definitions) {}

    private record Definition(AirWordClass.Function prototype,MethodHandle handle) {}
    private record Global(String name,long address,AirWordClass.Type type) {}

    /** Only explicit source diagnostics take the guest compiler recovery path. */
    private static final class SourceFailure extends IllegalArgumentException {
        SourceFailure(String message) { super(message); }
    }

    private static final class Session {
        final DataHeap heap;
        final GuestTerminal terminal;
        final Class<?> guest,lexer;
        final ProgramLinker program;
        final ProgramLinker.Publication platform;
        final long bitmap,durableHeap;
        final MethodHandle prompt,stop,node,opcode,control,detail,count,valid,answer;
        final LinkedHashMap<String,Definition> definitions=new LinkedHashMap<>();
        final LinkedHashMap<String,Global> globals=new LinkedHashMap<>();
        Global pendingGlobal;
        long cc,token;
        int reads,compiled,errors,sourceBytes,sourceFiles;
        final boolean continuous;
        boolean eof,guestFailure;
        String diagnostic;
        Result last;
        DataHeap.Scope compilerScope;
        long compilerHeap;
        ProgramLinker.Publication pending;

        Session(DataHeap heap,Class<?> guest,Class<?> lexer,ProgramLinker program,
                ProgramLinker.Publication platform,long bitmap,long durableHeap,boolean continuous,
                GuestTerminal terminal) throws ReflectiveOperationException {
            this.heap=heap; this.guest=guest; this.lexer=lexer; this.program=program; this.platform=platform; this.bitmap=bitmap;
            this.continuous=continuous;
            this.terminal=terminal;
            this.durableHeap=durableHeap;
            prompt=method(guest,"CmdLinePmt",long.class,0);
            stop=method(guest,"PromptStop",void.class,1);
            node=method(guest,"ExpressionNode",long.class,3);
            opcode=method(guest,"ExpressionOpcode",long.class,1);
            control=method(guest,"LoopOpcode",long.class,1);
            detail=method(guest,"LoopData",long.class,3);
            count=method(guest,"ExpressionCount",long.class,1);
            valid=method(guest,"FoldArenaOK",long.class,2);
            answer=method(guest,"PromptAnswer",long.class,1);
        }

        Result answer(long returned) throws Throwable {
            return new Result(returned,(long)answer.invokeExact(1L),
                (long)answer.invokeExact(2L),(long)answer.invokeExact(4L)!=0,
                Double.longBitsToDouble((long)answer.invokeExact(3L)));
        }

        void release() {
            if(pending!=null) pending.close();
            pending=null;
            token=0;
        }
    }

    private static Session current() {
        Session s=ACTIVE.get();
        if(s==null) throw new IllegalStateException("No active HolyC command context");
        return s;
    }

    public static long bitmap() { return current().bitmap; }

    /** The input buffer and semicolon/lookahead convention are the original CmdLinePmt. */
    public static long nextPrompt() throws Throwable {
        Session s=current();
        if(s.reads++==0 || s.continuous) {
            LoopHost.resetTokenBudget();
            long input=(long)s.prompt.invokeExact();
            if(!s.eof) return input;
            DataHeap.free(input);
        }
        // The guest lexer needs an owned NUL buffer even when the host is at EOF.
        s.stop.invokeExact(s.cc);
        return DataHeap.calloc(1,0);
    }

    public static long getStr(long message,long dft,long flags) throws Throwable {
        var s=current();
        if(!s.continuous) return s.platform.invokeImport("input",message);
        long line=s.terminal==null ? GuestHostIO.readTerminalLine(message) : s.terminal.read(message,dft,flags);
        if(line!=0) return line;
        s.eof=true;
        return DataHeap.calloc(1,0); // Keep the original CmdLinePmt's NUL string contract.
    }

    /** Optional working-directory decoration is absent in this bounded frontend. */
    public static long noDirectory(long task,long memTask) { return 0; }

    /** Format only the actual CmdLinePmt result/status messages. */
    public static void print(long format,long[] args) throws Throwable {
        Session s=current();
        String spec=text(s,format);
        String rendered=switch(spec) {
            case ">" -> { requireArgs(args,0); yield spec; }
            case "%s" -> { requireArgs(args,1); yield text(s,args[0]); }
            case "%8.6fs\n" -> {
                requireArgs(args,1);
                yield String.format(Locale.ROOT,spec,Double.longBitsToDouble(args[0]));
            }
            case "%8.6fs ansf=%15.7g\n" -> {
                requireArgs(args,2);
                yield String.format(Locale.ROOT,spec,Double.longBitsToDouble(args[0]),
                    Double.longBitsToDouble(args[1]));
            }
            case "%8.6fs ans=0x%08X=%d\n" -> {
                requireArgs(args,3);
                yield String.format(Locale.ROOT,spec,Double.longBitsToDouble(args[0]),args[1],args[2]);
            }
            default -> throw new UnsupportedOperationException("Unbound HolyC prompt format: "+spec);
        };
        output(s,rendered);
    }

    public static void readInclude(long cc,long filename,long parent) throws Throwable {
        Session s=current();
        if(s.cc!=cc) throw new IllegalStateException("File inclusion from another compiler context");
        if(++s.sourceFiles>64) throw new SourceFailure("HolyC include file budget exhausted");
        String name=text(s,filename);
        String current=parent==0?null:text(s,parent);
        GuestHostIO.SourceFile file;
        try {
            file=GuestHostIO.readSource(name,current,(4<<20)-s.sourceBytes);
        } catch(java.io.IOException | IllegalArgumentException rejected) {
            throw new SourceFailure(rejected.getMessage());
        }
        byte[] source=file.content();
        long bytes=DataHeap.calloc(source.length+1L,0);
        if(bytes==0) throw new OutOfMemoryError("HolyC include buffer");
        long includeName=0;
        try {
            MemorySegment.copy(MemorySegment.ofArray(source),0,s.heap.allocation(bytes),0,source.length);
            includeName=allocateString(s,file.name());
            method(s.lexer,"LexIncludeStr",void.class,4).invokeExact(cc,includeName,bytes,1L);
            s.sourceBytes+=source.length;
        } catch(Throwable failure) {
            DataHeap.free(bytes);
            throw failure;
        } finally { if(includeName!=0) DataHeap.free(includeName); }
        // Ownership of the file buffer transferred to the original LexFilePop.
    }

    private static long allocateString(Session s,String value) {
        byte[] data=(value+'\0').getBytes(StandardCharsets.UTF_8);
        long address=DataHeap.calloc(data.length,0);
        if(address==0) throw new OutOfMemoryError("HolyC source name");
        MemorySegment.copy(MemorySegment.ofArray(data),0,s.heap.allocation(address),0,data.length);
        return address;
    }

    public static long sourceLink(long file,long line) {
        Session s=current();
        return allocateString(s,"FL:"+(file==0?"<prompt>":text(s,file))+","+line);
    }

    private static void requireArgs(long[] args,int count) {
        if(args.length!=count) throw new IllegalStateException("Unexpected HolyC prompt varargs");
    }

    private static void output(Session s,String rendered) throws Throwable {
        byte[] text=(rendered+'\0').getBytes(StandardCharsets.UTF_8);
        long copy=DataHeap.calloc(text.length,0);
        try {
            MemorySegment.copy(MemorySegment.ofArray(text),0,s.heap.allocation(copy),0,text.length);
            if(s.terminal==null) s.platform.invokeImport("output",copy);
            else s.terminal.write(copy);
        } finally { DataHeap.free(copy); }
    }

    private static String text(Session s,long address) {
        byte[] chars=cString(s,address);
        return new String(chars,0,chars.length-1,StandardCharsets.UTF_8);
    }

    private static byte[] cString(Session s,long address) {
        var tail=s.heap.allocationTail(address);
        if(tail==null) {
            for(Class<?> owner:new Class<?>[]{s.guest,s.lexer}) {
                byte[] blob=ModuleBlobs.readCString(owner,address);
                if(blob!=null) return blob;
            }
            throw new IllegalArgumentException("Unregistered prompt string");
        }
        long n=0;
        while(n<tail.byteSize() && tail.get(ValueLayout.JAVA_BYTE,n)!=0) n++;
        if(n==tail.byteSize()) throw new IllegalArgumentException("Unterminated prompt string");
        return tail.asSlice(0,n+1).toArray(ValueLayout.JAVA_BYTE);
    }

    public static long compare(long a,long b) {
        Session s=current();
        return java.util.Arrays.compareUnsigned(cString(s,a),cString(s,b));
    }

    public static double seconds() { return current().platform.invokeImport("clock")/1_000_000.0; }

    public static long copyString(long dst,long src) {
        Session s=current();
        var source=s.heap.allocationTail(src);
        var target=s.heap.allocationTail(dst);
        if(source==null || target==null) throw new IllegalArgumentException("Unregistered prompt string");
        long size=0;
        while(size<source.byteSize() && source.get(ValueLayout.JAVA_BYTE,size)!=0) size++;
        if(size>=source.byteSize()) throw new IllegalArgumentException("Unterminated prompt string");
        MemorySegment.copy(source,0,target,0,size+1);
        return dst;
    }

    public static void parserError(long cc,long message) {
        Session s=ACTIVE.get();
        if(s==null) {
            // The one-file image shares parser bytecode with embedded modules,
            // which report ordinary compile errors rather than terminal exceptions.
            LoopHost.LexExcept(cc,message);
            return;
        }
        if(cc!=s.cc) throw new IllegalStateException("Compiler diagnostic from another task");
        throw new SourceFailure(message==0 ? "HolyC parser rejected source" : text(s,message).strip());
    }

    public static void compilerThrow(long reason,long noLog) {
        if(reason!=COMPILER) throw new IllegalStateException("Unbound HolyC exception "+reason);
        throw new SourceFailure("HolyC parser rejected source");
    }

    public static long functionSlot(long nameAddress) {
        Session s=current();
        String name=text(s,nameAddress);
        if(!s.continuous) throw new SourceFailure("Definitions require a continuous terminal");
        if(s.definitions.containsKey(name) || s.globals.containsKey(name))
            throw new SourceFailure("Prompt symbol already defined");
        if(s.definitions.size()>=24) throw new SourceFailure("Too many functions in the terminal scope");
        return s.definitions.size()+1L;
    }

    private static void bindSymbol(Session s,MethodHandle bind,String label,long slot,long argc,long shape) throws Throwable {
        byte[] utf8=(label+'\0').getBytes(StandardCharsets.UTF_8);
        long name=DataHeap.calloc(utf8.length,0);
        try {
            MemorySegment.copy(MemorySegment.ofArray(utf8),0,s.heap.allocation(name),0,utf8.length);
            bind.invokeExact(s.cc,name,slot,argc,shape);
        } finally { DataHeap.free(name); }
    }

    private static void bindDefinitions(Session s) throws Throwable {
        var bind=method(s.guest,"PromptBindSymbol",void.class,5);
        long slot=1;
        for(var definition:s.definitions.values()) {
            var f=definition.prototype();
            long mask=f.result()==AirWordClass.Type.F64 ? 1L<<16 : 0;
            for(int i=0;i<f.argc();i++) if(f.arguments().get(i)==AirWordClass.Type.F64) mask|=1L<<i;
            bindSymbol(s,bind,f.name(),slot++,f.argc(),mask);
        }
        for(var global:s.globals.values())
            bindSymbol(s,bind,global.name(),global.address(),-1,global.type()==AirWordClass.Type.F64 ? 1 : 0);
    }

    public static long allocateGlobal(long nameAddress,long f64) {
        Session s=current();
        if(!s.continuous) throw new SourceFailure("Definitions require a continuous terminal");
        if(s.pendingGlobal!=null) throw new IllegalStateException("Another prompt global is being initialized");
        String name=text(s,nameAddress);
        if(s.definitions.containsKey(name) || s.globals.containsKey(name))
            throw new SourceFailure("Prompt symbol already defined");
        if(s.globals.size()>=256) throw new SourceFailure("Too many globals in the terminal scope");
        long address=DataHeap.calloc(8,s.durableHeap);
        s.pendingGlobal=new Global(name,address,f64!=0 ? AirWordClass.Type.F64 : AirWordClass.Type.I64);
        return address;
    }

    public static void installGlobal(long cc,long initialized) throws Throwable {
        Session s=current();
        if(s.cc!=cc || s.pendingGlobal==null) throw new IllegalStateException("Missing prompt global initializer");
        var global=s.pendingGlobal;
        if(initialized!=0) {
            long count=(long)s.count.invokeExact(cc);
            if((long)s.valid.invokeExact(cc,count)==0) throw new IllegalStateException("Invalid global initializer CIR");
            AirWordClass.Function body;
            try {
                body=CirLoopLowering.lower("$PromptInitializer",0,List.of(),List.of(),global.type(),
                    cc,count,s.opcode,s.node,s.control,s.detail,0);
            } catch(UnsupportedOperationException rejected) {
                throw new SourceFailure(rejected.getMessage());
            }
            var initializer=emit(s,body);
            long bits=global.type()==AirWordClass.Type.F64
                ? Double.doubleToRawLongBits((double)initializer.invokeExact())
                : (long)initializer.invokeExact();
            s.heap.allocation(global.address()).set(LONG,0,bits);
        }
        s.globals.put(global.name(),global);
        s.pendingGlobal=null;
    }

    /** Package prior declarations as existing typed AIR imports. This class
     * only defines the command or the new function, not copies of old bodies. */
    private static MethodHandle emit(Session s,AirWordClass.Function body) throws Throwable {
        var input=new ArrayList<AirWordClass.Function>();
        var imports=new ArrayList<Integer>();
        var handles=new ArrayList<MethodHandle>();
        for(var definition:s.definitions.values()) {
            imports.add(input.size());
            input.add(definition.prototype());
            handles.add(definition.handle());
        }
        input.add(body);
        var generated=LoopHost.emit("LivePrompt"+NEXT.getAndIncrement(),input,imports,handles);
        var parameters=new Class<?>[body.argc()];
        for(int i=0;i<parameters.length;i++)
            parameters[i]=body.arguments().get(i)==AirWordClass.Type.F64 ? double.class : long.class;
        return java.lang.invoke.MethodHandles.publicLookup().findStatic(generated.type(),body.name(),
            java.lang.invoke.MethodType.methodType(body.result()==AirWordClass.Type.F64 ? double.class : long.class,parameters));
    }

    public static void installFunction(long cc,long nameAddress) throws Throwable {
        Session s=current();
        if(s.cc!=cc) throw new IllegalStateException("Definition from another compiler context");
        functionSlot(nameAddress);
        String name=text(s,nameAddress);
        var signature=method(s.guest,"LoopSignature",long.class,2);
        var variable=method(s.guest,"LoopVariable",long.class,2);
        int nargs=Math.toIntExact((long)signature.invokeExact(cc,0L));
        long nvars=(long)signature.invokeExact(cc,1L);
        if(nvars<nargs || nvars>64) throw new SourceFailure("Invalid prompt function locals");
        var locals=new ArrayList<Long>();
        var types=new ArrayList<AirWordClass.Type>();
        long floatTag=(long)signature.invokeExact(cc,3L);
        for(long i=0;i<nvars;i++) {
            long id=(long)variable.invokeExact(cc,i);
            locals.add(id);
            types.add((-id & 15)==floatTag ? AirWordClass.Type.F64 : AirWordClass.Type.I64);
        }
        var result=(long)signature.invokeExact(cc,2L)!=0 ? AirWordClass.Type.F64 : AirWordClass.Type.I64;
        long count=(long)s.count.invokeExact(cc);
        if((long)s.valid.invokeExact(cc,count)==0) throw new IllegalStateException("Invalid function CIR context");
        AirWordClass.Function body;
        try {
            int frame=Math.toIntExact((long)signature.invokeExact(cc,4L));
            body=CirLoopLowering.lower(name,nargs,locals,types,result,cc,count,s.opcode,s.node,s.control,s.detail,frame);
        } catch(UnsupportedOperationException rejected) {
            throw new SourceFailure(rejected.getMessage());
        }
        var handle=emit(s,body);
        var prototype=new AirWordClass.Function(name,nargs,0,List.of(),List.of(),result,body.arguments(),List.of());
        s.definitions.put(name,new Definition(prototype,handle));
    }

    /** UserTaskCont still owns the queue insertion/removal and repeat decision.
     * The scalar compiler uses an independent guest heap for each context. */
    public static long newContext(long buffer,long flags,long filename) throws Throwable {
        Session s=current();
        if(s.cc!=0 || s.compilerScope!=null || buffer!=0 || filename!=0)
            throw new IllegalStateException("Unexpected prompt compiler context");
        s.compilerHeap=s.heap.registerHeap();
        s.sourceBytes=s.sourceFiles=0;
        try {
            s.compilerScope=s.heap.enter(s.compilerHeap);
            s.cc=LoopHost.initialize(s.lexer,s.guest,s.heap,new byte[0]);
            // Bind private scalar tables before the original try body calls Lex.
            method(s.guest,"LoopBind",void.class,1).invokeExact(s.cc);
            bindDefinitions(s);
            method(s.guest,"PromptConfigure",void.class,2).invokeExact(s.cc,flags);
            return s.cc;
        } catch(Throwable failure) {
            s.cc=0;
            retireCompiler(s);
            throw failure;
        }
    }

    public static void deleteContext(long cc) {
        Session s=current();
        if(s.cc!=cc || s.compilerScope==null)
            throw new IllegalStateException("Unexpected retired prompt compiler context");
        s.cc=0;
        retireCompiler(s);
    }

    private static void retireCompiler(Session s) {
        s.release();
        if(s.pendingGlobal!=null) {
            DataHeap.free(s.pendingGlobal.address());
            s.pendingGlobal=null;
        }
        LoopHost.clearCompiler();
        try {
            if(s.compilerScope!=null) s.compilerScope.close();
        } finally {
            s.compilerScope=null;
            s.heap.retireHeap(s.compilerHeap);
            s.compilerHeap=0;
        }
    }

    /** A JVM exception region, replacing native setjmp/longjmp for this
     * UserTaskCont entry only. Nothing here parses, executes or reads commands. */
    public static long tryIteration(long cc) throws Throwable {
        Session s=current();
        long label=(long)method(s.guest,"PromptTitle",long.class,0).invokeExact();
        var title=s.heap.allocationTail(label);
        byte[] saved=cString(s,label);
        long titleSource=(long)method(s.guest,"PromptTitleSource",long.class,0).invokeExact();
        try {
            return (long)method(s.guest,"PromptTryBody",long.class,1).invokeExact(cc);
        } catch(SourceFailure rejected) {
            method(s.guest,"PromptCompilerExcept",void.class,1).invokeExact(cc);
            s.diagnostic=rejected.getMessage();
            s.errors++;
            method(s.guest,"PromptCatch",void.class,0).invokeExact();
            if((long)s.answer.invokeExact(8L)==0) throw rejected; // native EndCatch contract
            return s.eof ? 0 : 1;
        } catch(GuestExceptions.Thrown rejected) {
            // Generated HolyC already populated Fs->except_ch. Keep the
            // original guest catch path, but do not label it a compiler error.
            s.diagnostic=rejected.getMessage();
            s.guestFailure=true;
            s.errors++;
            method(s.guest,"PromptCatch",void.class,0).invokeExact();
            if((long)s.answer.invokeExact(8L)==0) throw rejected;
            return s.eof ? 0 : 1;
        } finally {
            // Recover abandoned compiler/context allocations on both a guest
            // throw and any unexpected host failure, before leaving this task.
            if(s.cc==cc) {
                try {
                    method(s.guest,"QueRem",void.class,1).invokeExact(cc);
                    method(s.guest,"PromptRestoreTitle",void.class,1).invokeExact(titleSource);
                    MemorySegment.copy(MemorySegment.ofArray(saved),0,title,0,saved.length);
                } finally { deleteContext(cc); }
            }
        }
    }

    public static void putExcept(long catchIt) throws Throwable {
        Session s=current();
        if(s.diagnostic==null) throw new IllegalStateException("Unexpected prompt exception");
        output(s,(s.guestFailure ? "" : "Compiler: ")+s.diagnostic+"\n");
        s.diagnostic=null;
        s.guestFailure=false;
        method(s.guest,"PromptCatchExcept",void.class,1).invokeExact(catchIt);
    }

    public static long rejectDocUnlock(long doc) throws Throwable {
        if(current().terminal!=null) return current().terminal.unlock(doc);
        throw new UnsupportedOperationException("DolDoc terminal recovery is not bound");
    }

    public static void rejectStore(long cc,long b) {
        throw new UnsupportedOperationException("Native AOT not part of the prompt");
    }
    public static void rejectBuffer(long cc,long p,long n) { rejectStore(cc,n); }

    /** Replaces native COCCompile, taking the already-produced live HolyC CIR.
     * No text wrapping, reparsing, native compilation or constant folding here. */
    public static long compileStatement(long cc,long type) throws Throwable {
        Session s=current();
        if(s.cc!=cc || (!s.continuous && s.compiled!=0) || s.pending!=null)
            throw new IllegalArgumentException("Prompt supports exactly one executable statement");
        long count=(long)s.count.invokeExact(cc);
        if((long)s.valid.invokeExact(cc,count)==0)
            throw new IllegalArgumentException("Invalid prompt CIR context");
        long id=NEXT.getAndIncrement();
        String symbol="$PromptEntry"+id;
        var result=AirWordClass.Type.I64;
        long returnOpcode=(long)s.control.invokeExact(3L);
        Boolean floating=null;
        for(long i=1;i<=count;i++) if((long)s.node.invokeExact(cc,i,0L)==returnOpcode) {
            boolean wantFloat=(long)s.detail.invokeExact(cc,i,8L)!=0;
            if(floating!=null && floating!=wantFloat)
                throw new SourceFailure("Prompt return paths disagree on their result type");
            floating=wantFloat;
        }
        if(Boolean.TRUE.equals(floating)) result=AirWordClass.Type.F64;
        AirWordClass.Function body;
        try {
            body=CirLoopLowering.lower(symbol,0,List.of(),List.of(),result,cc,count,s.opcode,s.node,s.control,s.detail,0);
        } catch(UnsupportedOperationException rejected) {
            throw new SourceFailure(rejected.getMessage());
        }
        var entry=emit(s,body);
        boolean f64=result==AirWordClass.Type.F64;
        s.pending=s.program.publish(new ProgramLinker.Definition("prompt.command."+id,
            Map.of(symbol,new ProgramLinker.Code(entry,f64?":D":":J")),Map.of()));
        s.token=s.pending.exportToken(symbol);
        long rawType=(long)s.answer.invokeExact(f64?10L:6L);
        s.heap.allocation(type).set(LONG,0,rawType);
        return s.token;
    }

    /** The typed managed call returns raw F64 bits for the guest Fs->answer word. */
    public static long invokeFloatStatement(long token) {
        Session s=current();
        if(s.token!=token || s.pending==null) throw new IllegalArgumentException("Unregistered prompt command");
        return s.program.invoke(token,new ProgramLinker.CallType(":D"));
    }

    public static void releaseStatement(long token) throws Throwable {
        Session s=current();
        if(s.token!=token || s.pending==null) throw new IllegalArgumentException("Unregistered prompt command");
        s.last=s.answer((long)s.answer.invokeExact(1L));
        s.compiled++;
        s.release();
    }

    /** Requires a live Fs allocation and entered Java platform I/O scope. */
    public static Result runPrompt(GuestEnvironment environment) throws Throwable {
        return run(environment,false,null).last();
    }

    /** Run the original HolyC UserTaskCont until terminal EOF. */
    public static SessionResult runSession(GuestEnvironment environment) throws Throwable {
        return run(environment,true,null);
    }

    /** The same UserTaskCont, with I/O connected to the active guest document. */
    public static SessionResult runSession(GuestEnvironment environment, GuestTerminal terminal) throws Throwable {
        return run(environment,true,java.util.Objects.requireNonNull(terminal));
    }

    private static SessionResult run(GuestEnvironment environment,boolean continuous,GuestTerminal terminal) throws Throwable {
        synchronized(LoopHost.class) {
            var data=DataHeap.currentOwner();
            Class<?> lexer=Class.forName("HolyCLex"), guest=Class.forName("HolyCLoop");
            long task=TaskContext.load(0,FS);
            long taskBytes=(long)method(guest,"PromptAnswer",long.class,1).invokeExact(0L);
            if(task==0 || data.allocation(task).byteSize()<taskBytes)
                throw new IllegalStateException("Prompt needs a live HolyC task");
            long heap=data.registerHeap();
            var program=environment.linker();
            try(var scope=data.enter(heap); var strings=GuestStrings.enter(data);
                var lexBlobs=strings.registerModule(lexer); var guestBlobs=strings.registerModule(guest);
                var platform=program.publish(new ProgramLinker.Definition("prompt.platform",Map.of(),Map.of(
                    "input",new ProgramLinker.Import("CmdLineGetStr",new ProgramLinker.CallType("J:J"),false),
                    "output",new ProgramLinker.Import("PutS",new ProgramLinker.CallType("J:J"),false),
                    "clock",new ProgramLinker.Import("__GetTicksHP",new ProgramLinker.CallType(":J"),false))))) {
                long bitmap=DataHeap.calloc(64,0);
                try(var in=guest.getResourceAsStream("/prompt-bitmap.bin")) {
                    if(in==null) throw new IllegalStateException("Missing original prompt whitespace bitmap");
                    byte[] bits=in.readAllBytes();
                    if(bits.length!=64) throw new IllegalStateException("Invalid prompt whitespace bitmap");
                    MemorySegment.copy(MemorySegment.ofArray(bits),0,data.allocation(bitmap),0,bits.length);
                }
                if(terminal!=null) terminal.registerStrings(strings);
                var session=new Session(data,guest,lexer,program,platform,bitmap,heap,continuous,terminal);
                if(ACTIVE.get()!=null) throw new IllegalStateException("Prompt context is already active");
                ACTIVE.set(session);
                try {
                    if(continuous) {
                        long initial=(long)session.answer.invokeExact(7L);
                        if(initial==0) throw new IllegalStateException("UserTaskCont requires its initialized task compiler queue");
                        method(guest,"UserTaskCont",void.class,0).invokeExact();
                        if(!session.eof || session.cc!=0 || session.pending!=null ||
                           session.pendingGlobal!=null || initial!=(long)session.answer.invokeExact(7L))
                            throw new IllegalStateException("UserTaskCont did not restore its runtime scopes");
                        return new SessionResult(session.compiled,session.errors,session.last,session.definitions.size()+session.globals.size());
                    }
                    session.cc=LoopHost.initialize(lexer,guest,data,new byte[0]);
                    method(guest,"PromptStart",void.class,1).invokeExact(session.cc);
                    method(guest,"LoopBind",void.class,1).invokeExact(session.cc);
                    long result=(long)method(guest,"ExeCmdLine",long.class,1).invokeExact(session.cc);
                    if(session.compiled!=1 || session.pending!=null || session.reads<2)
                        throw new IllegalStateException("Expected one compiled and retired prompt command");
                    return new SessionResult(1,0,session.answer(result),0);
                } finally {
                    session.release();
                    if(session.compilerScope!=null) retireCompiler(session);
                    ACTIVE.remove();
                    LoopHost.clearCompiler();
                }
            } finally { data.retireHeap(heap); }
        }
    }
}
