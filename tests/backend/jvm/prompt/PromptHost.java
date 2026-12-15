package aiwnios.runtime;

import air.runtime.AirWordClass;
import air.runtime.ModuleBlobs;
import air.runtime.TaskContext;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.atomic.AtomicLong;

import static aiwnios.runtime.HolyCLexHost.method;

/** Terminal entry to the original HolyC ExeCmdLine loop. */
public final class PromptHost {
    private static final long FS=0xf0;
    private static final long COMPILER=0x72656c69706d6f43L; // HolyC 'Compiler', low byte first
    private static final AtomicLong NEXT=new AtomicLong();
    private static final ThreadLocal<Session> ACTIVE=new ThreadLocal<>();
    private static final ValueLayout.OfLong LONG=ValueLayout.JAVA_LONG_UNALIGNED;
    private static final ProgramLinker.CallType TASK_ENTRY=new ProgramLinker.CallType("J:J");

    public record Result(long returned,long answer,long type,boolean newAnswer,double seconds) {}

    public record SessionResult(int commands,int errors,Result last,int definitions) {}

    private record Parameter(long raw,String name,long depth) {}
    private record Field(String name,Parameter type,long offset,long size,long count) {}
    private record RecordType(String name,long size,Parameter parent,List<Field> fields) {}
    private record Definition(AirWordClass.Function prototype,MethodHandle handle,Parameter returnType,
                              List<Parameter> parameters,Map<Integer,Long> defaults,long token) {}
    private record Global(String name,long address,Parameter parameter,List<Long> shape,long extent,long width,
                          AirWordClass.Type type,
                          Map<String,RecordType> records) {}

    /** Only explicit source diagnostics take the guest compiler recovery path. */
    static final class SourceFailure extends IllegalArgumentException {
        SourceFailure(String message) { super(message); }
    }

    private record Forward(int slot, java.lang.invoke.VolatileCallSite site) {}

    private static final class Session {
        final Map<String,Forward> forwards=new LinkedHashMap<>();
        final DataHeap heap;
        final GuestTerminal terminal;
        final GuestEnvironment.Registry registry;
        final Class<?> guest,lexer;
        final ProgramLinker program;
        final ProgramLinker.Publication platform;
        final long bitmap,durableHeap;
        final MethodHandle prompt,active,node,opcode,control,detail,count,valid,answer,
            typeInfo,typeResolve,recordNew,recordMember;
        final Map<String,MethodHandle> variadicTargets=new LinkedHashMap<>();
        final LinkedHashMap<String,Definition> platformFunctions=new LinkedHashMap<>();
        final LinkedHashMap<String,Definition> definitions=new LinkedHashMap<>();
        // KCAL ordinals stay stable for the whole session, independently
        // of the compact import table of each live body.
        final ArrayList<Definition> functions=new ArrayList<>();
        final ArrayList<ProgramLinker.Publication> code=new ArrayList<>();
        final ArrayList<Long> applicationTasks=new ArrayList<>();
        final Set<Long> ownedBlocks=java.util.concurrent.ConcurrentHashMap.newKeySet();
        boolean reportedExports;
        MethodHandle appSpawn,appKill,appRun;
        long voidType;
        final LinkedHashMap<String,Global> globals=new LinkedHashMap<>();
        final LinkedHashMap<String,Global> platformGlobals=new LinkedHashMap<>();
        final LinkedHashMap<String,RecordType> records=new LinkedHashMap<>();
        final Map<Long,Map<Integer,Attachment>> sourceAttachments=new LinkedHashMap<>();
        Set<String> externalRecordNames=Set.of();
        Global pendingGlobal;
        final ArrayList<Long> pendingStatics=new ArrayList<>();
        long cc,token;
        int reads,compiled,errors,sourceBytes,sourceTextBytes,sourceFiles,registryDepth;
        final Map<Long,FileNode> directoryNodes=new LinkedHashMap<>();
        final LinkedHashMap<String,Long> defines=new LinkedHashMap<>();
        long literalBytes,defineBytes;
        final boolean continuous;
        boolean eof,guestFailure;
        String diagnostic;
        Result last;
        DataHeap.Scope compilerScope;
        long compilerHeap;
        ProgramLinker.Publication pending;

        Session(DataHeap heap,Class<?> guest,Class<?> lexer,ProgramLinker program,
                ProgramLinker.Publication platform,long bitmap,long durableHeap,boolean continuous,
                GuestTerminal terminal,GuestEnvironment.Registry registry) throws ReflectiveOperationException {
            this.heap=heap; this.guest=guest; this.lexer=lexer; this.program=program; this.platform=platform; this.bitmap=bitmap;
            this.continuous=continuous;
            this.terminal=terminal;
            this.registry=registry;
            this.durableHeap=durableHeap;
            prompt=method(guest,"CmdLinePmt",long.class,0);
            active=method(guest,"PromptActive",void.class,2);
            node=method(guest,"ExpressionNode",long.class,3);
            opcode=method(guest,"ExpressionOpcode",long.class,1);
            control=method(guest,"LoopOpcode",long.class,1);
            detail=method(guest,"LoopData",long.class,3);
            count=method(guest,"ExpressionCount",long.class,1);
            valid=method(guest,"FoldArenaOK",long.class,2);
            answer=method(guest,"PromptAnswer",long.class,1);
            typeInfo=method(lexer,"PromptTypeInfo",long.class,2);
            typeResolve=method(lexer,"PromptTypeResolve",long.class,4);
            recordNew=method(lexer,"PromptRecordNew",long.class,4);
            recordMember=method(lexer,"PromptRecordMember",void.class,7);
            try {
                long i64=(long)typeInfo.invokeExact(0L,19L), f64=(long)typeInfo.invokeExact(0L,18L);
                registerPlatform(this,"SqrI64",method(lexer,"SqrI64",long.class,1),
                                 new Parameter(i64,null,0),AirWordClass.Type.I64,
                                 List.of(new Parameter(i64,null,0)),List.of(AirWordClass.Type.I64),Map.of());
                registerPlatform(this,"Sqrt",MethodHandles.publicLookup().findStatic(Math.class,"sqrt",
                                 MethodType.methodType(double.class,double.class)),
                                 new Parameter(f64,null,0),AirWordClass.Type.F64,
                                 List.of(new Parameter(f64,null,0)),List.of(AirWordClass.Type.F64),Map.of());
                // IC_POWER is rewritten by the original parser to an
                // indirect call through the ordinary Pow kernel import.
                var d=new Parameter(f64,null,0);
                registerPlatform(this,"Pow",MethodHandles.publicLookup().findStatic(Math.class,"pow",
                                 MethodType.methodType(double.class,double.class,double.class)),
                                 d,AirWordClass.Type.F64,List.of(d,d),
                                 List.of(AirWordClass.Type.F64,AirWordClass.Type.F64),Map.of());
                var lookup=MethodHandles.lookup();
                var word=AirWordClass.Type.I64;
                long bool=(long)typeInfo.invokeExact(0L,21L), u8=(long)typeInfo.invokeExact(0L,24L);
                var str=new Parameter(u8,null,1);
                var dft=lookup.findStatic(PromptHost.class,"registryDefault",
                    MethodType.methodType(long.class,long.class,long.class,long.class));
                var exe=lookup.findStatic(PromptHost.class,"registryExecute",
                    MethodType.methodType(long.class,long.class));
                registerPlatform(this,"RegDft",dft,new Parameter(bool,null,0),word,
                    List.of(str,str,new Parameter(bool,null,0)),List.of(word,word,word),Map.of(2,0L));
                registerPlatform(this,"RegExe",exe,new Parameter(i64,null,0),word,
                    List.of(str),List.of(word),Map.of());
                registerPlatform(this,"mp_cnt",lookup.findStatic(GuestScheduler.class,"cpuCount",
                    MethodType.methodType(long.class)),new Parameter(i64,null,0),word,
                    List.of(),List.of(),Map.of());

            } catch(ReflectiveOperationException e) {throw e;}
            catch(Throwable failure) {throw new IllegalStateException("Could not register managed HolyC platform math",failure);}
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

    /** Copy real compiler literal bytes into storage owned by this prompt.
     * Successful functions can retain them after the parser heap is retired. */
    private static final class LiveOperands implements CirLoopLowering.SourceOperands,AutoCloseable {
        private static final long MAX_LITERAL=1024*1024L, MAX_SESSION_LITERAL_BYTES=16*1024*1024L;
        private final Session session;
        private final List<Definition> definitions;
        private final ArrayList<Long> pending=new ArrayList<>();
        private record Indirect(List<AirWordClass.Type> arguments, AirWordClass.Type result) {}
        private record Variadic(int callee,List<AirWordClass.Type> extras) {}
        private final Map<Object,Integer> slots=new LinkedHashMap<>();
        private final ArrayList<Definition> imports=new ArrayList<>();
        private long bytes;
        private boolean keep;

        LiveOperands(Session session) {
            this.session=session;
            definitions=session.functions;
        }

        // Index zero in this class is always the new body (self recursion).
        // The guest uses a different, session-wide ordinal space. Never let
        // the first indirect/variadic adapter alias the function being built.
        private int bind(Object key,Definition target) {
            if(imports.size()>=CirLoopLowering.MODULE_SLOTS-1)
                throw new SourceFailure("Too many JVM call signatures");
            imports.add(target);
            slots.put(key,imports.size());
            return imports.size();
        }

        @Override public int directSlot(int slot) {
            if(slot>=CirLoopLowering.ANY_BUILTIN) return slot;
            if(slot==definitions.size()) return 0;
            if(slot<0 || slot>definitions.size()) throw new SourceFailure("Unknown function slot");
            var prior=slots.get(slot);
            return prior!=null ? prior : bind(slot,definitions.get(slot));
        }

        @Override public long codeToken(int slot) {
            if(slot>=definitions.size()) return 0;
            var fn=definitions.get(slot);
            if(fn.token()!=0 || session.variadicTargets.containsKey(fn.prototype().name())) return fn.token();
            // An addressable HCRT function is an ordinary typed guest
            // capability, with the same lifetime as live definitions.
            long token=publishCode(session,fn.prototype(),fn.handle());
            var bound=new Definition(fn.prototype(),fn.handle(),fn.returnType(),fn.parameters(),fn.defaults(),token);
            session.platformFunctions.put(fn.prototype().name(),bound);
            definitions.set(slot,bound);
            return token;
        }

        @Override public int missingCaseSlot(AirWordClass.Type result) {
            var prior=slots.get("$MissingCase");
            if(prior!=null) return prior;
            Class<?> type=result==AirWordClass.Type.F64?double.class:long.class;
            var handle=MethodHandles.throwException(type,SourceFailure.class)
                .bindTo(new SourceFailure("Unmatched switch would read an uninitialized HolyC local"));
            var prototype=new AirWordClass.Function("$MissingCase",0,0,List.of(),List.of(),
                                                     result,List.of(),List.of());
            return bind("$MissingCase",new Definition(prototype,handle,null,List.of(),Map.of(),0));
        }

        @Override public int reinterpretSlot(AirWordClass.Type result) throws Throwable {
            var prior=slots.get(result);
            if(prior!=null) return prior;
            boolean toFloat=result==AirWordClass.Type.F64;
            var input=toFloat?AirWordClass.Type.I64:AirWordClass.Type.F64;
            var handle=MethodHandles.publicLookup().findStatic(Double.class,
                toFloat?"longBitsToDouble":"doubleToRawLongBits",
                toFloat?MethodType.methodType(double.class,long.class):MethodType.methodType(long.class,double.class));
            var prototype=new AirWordClass.Function("$GuestCast"+imports.size(),1,0,List.of(),List.of(),
                                                     result,List.of(input),List.of());
            return bind(result,new Definition(prototype,handle,null,List.of(),Map.of(),0));
        }

        @Override public int indirectSlot(List<AirWordClass.Type> arguments, AirWordClass.Type result) throws Throwable {
            var key=new Indirect(arguments,result);
            var prior=slots.get(key);
            if(prior!=null) return prior;
            var signature=new StringBuilder();
            for(var t:arguments) signature.append(t==AirWordClass.Type.F64?'D':'J');
            signature.append(':').append(result==AirWordClass.Type.F64?'D':'J');
            var lookup=MethodHandles.lookup();
            var dispatch=lookup.findStatic(PromptHost.class,"invokeGuestToken",
                MethodType.methodType(long.class,ProgramLinker.class,ProgramLinker.CallType.class,long.class,long[].class));
            dispatch=MethodHandles.insertArguments(dispatch,0,session.program,
                new ProgramLinker.CallType(signature.toString())).asCollector(long[].class,arguments.size());
            var toBits=lookup.findStatic(Double.class,"doubleToRawLongBits",
                MethodType.methodType(long.class,double.class));
            for(int j=0;j<arguments.size();j++)
                if(arguments.get(j)==AirWordClass.Type.F64)
                    dispatch=MethodHandles.filterArguments(dispatch,j+1,toBits);
            if(result==AirWordClass.Type.F64) {
                var toDouble=lookup.findStatic(Double.class,"longBitsToDouble",
                    MethodType.methodType(double.class,long.class));
                dispatch=MethodHandles.filterReturnValue(dispatch,toDouble);
            }
            var types=new ArrayList<AirWordClass.Type>();
            types.add(AirWordClass.Type.I64);
            types.addAll(arguments);
            var prototype=new AirWordClass.Function("$GuestIndirect"+imports.size(),types.size(),0,List.of(),List.of(),
                                                     result,types,List.of());
            return bind(key,new Definition(prototype,dispatch,null,List.of(),Map.of(),0));
        }

        @Override public int variadicSlot(int callee,List<AirWordClass.Type> fixed,
                List<AirWordClass.Type> extras,AirWordClass.Type result) throws Throwable {
            if(callee<0 || callee>=definitions.size()) throw new SourceFailure("Unknown variadic target");
            var fn=definitions.get(callee).prototype();
            var target=session.variadicTargets.get(fn.name());
            if(target==null || !fn.arguments().equals(fixed) || fn.result()!=result)
                throw new SourceFailure("Unbound variadic ABI for "+fn.name());
            var key=new Variadic(callee,extras);
            var prior=slots.get(key);
            if(prior!=null) return prior;
            var handle=target.asCollector(long[].class,extras.size());
            var toBits=MethodHandles.publicLookup().findStatic(Double.class,"doubleToRawLongBits",
                MethodType.methodType(long.class,double.class));
            for(int j=0;j<extras.size();j++)
                if(extras.get(j)==AirWordClass.Type.F64)
                    handle=MethodHandles.filterArguments(handle,fixed.size()+j,toBits);
            var types=new ArrayList<>(fixed);
            types.addAll(extras);
            var prototype=new AirWordClass.Function("$GuestVariadic"+imports.size(),types.size(),0,List.of(),List.of(),
                                                     result,types,List.of());
            return bind(key,new Definition(prototype,handle,null,List.of(),Map.of(),0));
        }

        @Override public long stringLiteral(long source,long count) {
            if(count<0 || count>MAX_LITERAL || session.literalBytes+bytes+count+1>MAX_SESSION_LITERAL_BYTES)
                throw new SourceFailure("HolyC literal storage exceeds the JVM session budget");
            var from=session.heap.allocationTail(source);
            if(from==null || from.byteSize()<count)
                throw new IllegalStateException("HolyC literal points outside the active compiler heap");
            long address=DataHeap.calloc(count+1,session.durableHeap);
            if(address==0) throw new OutOfMemoryError("HolyC string literal");
            pending.add(address);
            bytes+=count+1;
            MemorySegment.copy(from,0,session.heap.allocation(address),0,count);
            return address;
        }

        void publish() {
            session.literalBytes+=bytes;
            keep=true;
        }

        @Override public void close() {
            if(!keep) for(long address:pending) DataHeap.free(address);
        }
    }

    private static long invokeGuestToken(ProgramLinker program,ProgramLinker.CallType type,
                                         long token,long[] arguments) {
        try {
            return program.invoke(token,type,arguments);
        } catch(ProgramLinker.InvalidCall rejected) {
            throw new SourceFailure("Invalid, stale, or wrong-signature guest callback");
        }
    }

    private record CompiledBody(AirWordClass.Function function,MethodHandle handle) {}

    // Prove the narrow "produce; local = result; borrow(local); Free(local)"
    // pattern on the final AIR graph. A VGET in another block, any alias
    // (including a second argument to a trusted call), or a path around
    // Free keeps the ordinary shared ABI. Never infer effects from source names.
    static Map<Integer,Integer> localResults(AirWordClass.Function fn,List<String> effects) {
        var found=new LinkedHashMap<Integer,Integer>();
        if(fn.result()!=AirWordClass.Type.I64 || !fn.exceptions().isEmpty() ||
                fn.calls().stream().anyMatch(c->c.target()==0)) return found;
        int[] accesses=new int[fn.variables()], sites=new int[fn.calls().size()];
        for(var block:fn.blocks()) for(var op:block.code()) switch(op.op()) {
            case VGET,VSET -> accesses[Math.toIntExact(op.imm())]++;
            case CALL -> sites[Math.toIntExact(op.imm())]++;
            default -> {}
        }
        for(var block:fn.blocks()) {
            var code=block.code();
            for(int i=0;i+1<code.size();i++) {
                if(code.get(i).op()!=AirWordClass.Op.CALL) continue;
                int index=Math.toIntExact(code.get(i).imm());
                int target=fn.calls().get(index).target();
                if(sites[index]!=1 || target>effects.size()) continue;
                var producer=effects.get(target-1);
                if(!producer.equals("SpriteInterpolate") && !producer.equals("SpriteTransform")) continue;
                var set=code.get(i+1);
                if(set.op()!=AirWordClass.Op.VSET || set.a()!=i || set.imm()<fn.argc() ||
                        accesses[Math.toIntExact(set.imm())]!=3) continue;
                int free=localFree(fn,block,effects,i,set.imm(),producer.equals("SpriteTransform"));
                if(free>=0 && sites[free]==1) found.put(index,free);
            }
        }
        return found;
    }

    private static int localFree(AirWordClass.Function fn,AirWordClass.Block block,List<String> effects,
                                 int producer,long local,boolean transformed) {
        // Transform reads its packed input; Sprite3 on transformable elements
        // only passes copies of vertices to lighting, not the packed sprite.
        var code=block.code();
        boolean[] pointer=new boolean[code.size()];
        pointer[producer]=true;
        int reads=0,borrow=-1,free=-1;
        for(int i=producer+2;i<code.size();i++) {
            var op=code.get(i);
            switch(op.op()) {
            case VGET -> {
                if(op.imm()==local) {
                    if(free>=0) return -1;
                    pointer[i]=true;
                    reads++;
                }
            }
            case CALL -> {
                int index=Math.toIntExact(op.imm());
                var call=fn.calls().get(index);
                for(int arg=0;arg<call.args().size();arg++) {
                    int value=call.args().get(arg);
                    if(!pointer[value]) continue;
                    if(value==producer || free>=0 || call.target()>effects.size()) return -1;
                    String effect=effects.get(call.target()-1);
                    if(effect.equals("Free") && arg==0 && borrow>=0 && value>borrow) free=index;
                    else if(borrow<0 && (transformed ? effect.equals("Sprite3") && arg==4
                                                      : effect.equals("SpriteTransform") && arg==0)) borrow=i;
                    else return -1;
                }
            }
            case ARG,IMM,FIMM,FRAME_ADDR -> {}
            default -> { if(pointer[op.a()] || pointer[op.b()]) return -1; }
            }
        }
        if(block.exit()!=AirWordClass.Exit.JUMP && pointer[block.value()]) return -1;
        return reads==2 ? free : -1;
    }

    private static MethodHandle emitScoped(Session s,AirWordClass.Function fn,ArrayList<Definition> imports)
            throws Throwable {
        if(imports.stream().noneMatch(d->d.prototype().name().equals("SpriteTransform"))) return emit(fn,imports);
        var effects=imports.stream().map(d->{
            String name=d.prototype().name();
            var platform=s.platformFunctions.get(name);
            return platform!=null && platform.handle()==d.handle() ? name : "";
        }).toList();
        var pairs=localResults(fn,effects);
        if(pairs.isEmpty() || imports.size()+4>=CirLoopLowering.MODULE_SLOTS) return emit(fn,imports);
        var lookup=MethodHandles.lookup();
        var arm=lookup.findStatic(DataHeap.Results.class,"arm",MethodType.methodType(void.class));
        var release=lookup.findStatic(DataHeap.Results.class,"release",MethodType.methodType(long.class,long.class));
        var calls=new ArrayList<>(fn.calls());
        var aliases=new LinkedHashMap<Integer,Integer>();
        for(var pair:pairs.entrySet()) for(int index:List.of(pair.getKey(),pair.getValue())) {
            var call=calls.get(index);
            var alias=aliases.computeIfAbsent(call.target(),slot->{
                var def=imports.get(slot-1);
                var p=def.prototype();
                var prototype=new AirWordClass.Function("$Local"+p.name(),p.argc(),0,List.of(),List.of(),
                    p.result(),p.arguments(),List.of());
                var target=p.name().equals("Free") ? release : MethodHandles.foldArguments(def.handle(),arm);
                imports.add(new Definition(prototype,target,def.returnType(),def.parameters(),def.defaults(),0));
                return imports.size();
            });
            calls.set(index,new AirWordClass.Call(alias,call.args()));
        }
        var body=new AirWordClass.Function(fn.name(),fn.argc(),fn.variables(),fn.blocks(),calls,
            fn.result(),fn.arguments(),fn.locals(),fn.exceptions());
        var enter=lookup.findStatic(DataHeap.Results.class,"enter",MethodType.methodType(void.class));
        var exit=lookup.findStatic(DataHeap.Results.class,"exit",
            MethodType.methodType(long.class,Throwable.class,long.class));
        return MethodHandles.foldArguments(MethodHandles.tryFinally(emit(body,imports),exit),enter);
    }

    private static CompiledBody compileBody(Session s,String name,int args,List<Long> locals,
            List<AirWordClass.Type> types,AirWordClass.Type result,long count,int frame) throws Throwable {
        try(var operands=new LiveOperands(s)) {
            var function=CirLoopLowering.lower(name,args,locals,types,result,
                s.cc,count,s.opcode,s.node,s.control,s.detail,frame,operands);
            var handle=emitScoped(s,function,operands.imports);
            operands.publish();
            return new CompiledBody(function,handle);
        } catch(UnsupportedOperationException rejected) {
            throw new SourceFailure(rejected.getMessage());
        }
    }

    private static long publishCode(Session s,AirWordClass.Function prototype,MethodHandle handle) {
        var id=NEXT.getAndIncrement();
        String symbol="$PromptFunction"+id;
        var carrier=new StringBuilder();
        for(var arg:prototype.arguments()) carrier.append(arg==AirWordClass.Type.F64?'D':'J');
        carrier.append(':').append(prototype.result()==AirWordClass.Type.F64?'D':'J');
        var publication=s.program.publish(new ProgramLinker.Definition("prompt.function."+id,
            Map.of(symbol,new ProgramLinker.Code(handle,carrier.toString())),Map.of()));
        long token=publication.exportToken(symbol);
        s.code.add(publication);
        return token;
    }

    /** A managed descriptor and an exact typed method constitute a binding.
     * No native symbol lookup or host address can be supplied by HolyC source. */
    private static void registerPlatform(Session s,String name,MethodHandle target,Parameter returnType,
                                         AirWordClass.Type result,List<Parameter> params,
                                         List<AirWordClass.Type> arguments,Map<Integer,Long> defaults) {
        if(s.platformFunctions.containsKey(name) || s.functions.size()>=CirLoopLowering.MODULE_SLOTS-1 ||
            params.size()!=arguments.size() || params.size()>16 ||
            defaults.keySet().stream().anyMatch(i->i<0 || i>=params.size()))
            throw new IllegalArgumentException("Invalid HolyC platform signature for "+name);
        var signature=MethodType.methodType(result==AirWordClass.Type.F64?double.class:long.class,
            arguments.stream().map(t->t==AirWordClass.Type.F64?double.class:long.class).toArray(Class<?>[]::new));
        if(!signature.equals(target.type()))
            throw new IllegalArgumentException("Wrong managed target descriptor for "+name);
        var prototype=new AirWordClass.Function(name,params.size(),0,List.of(),List.of(),result,arguments,List.of());
        var binding=new Definition(prototype,target,returnType,params,defaults,0);
        s.platformFunctions.put(name,binding);
        s.functions.add(binding);
    }

    private static Parameter parameter(KernelExports.Type type) {
        return new Parameter(type.raw(),type.raw()==9?type.name():null,type.depth());
    }

    private static AirWordClass.Type carrier(KernelExports.Type type) {
        return type.carrier()==double.class?AirWordClass.Type.F64:AirWordClass.Type.I64;
    }

    // Only addresses allocated to HolyC callers may be released,
    // not arbitrary task or compiler allocations.
    private static long allocationHeap(Session s,long task) {
        return task==0?s.durableHeap:task;
    }

    private static long rememberAllocation(Session s,long address) {
        if(address!=0 && !s.ownedBlocks.add(address))
            throw new IllegalStateException("Duplicate live HolyC allocation");
        return address;
    }

    private static void freeAllocation(Session s,long address) {
        if(address==0) return;
        if(!s.ownedBlocks.remove(address))
            throw new SourceFailure("Free requires a live application allocation");
        DataHeap.free(address);
    }

    private static long spriteTransform(Session s,MethodHandle transform,long source,long matrix) throws Throwable {
        try(var scope=s.heap.enter(s.durableHeap)) {
            long address=(long)transform.invokeExact(source,matrix);
            return DataHeap.Results.owns(address)?address:rememberAllocation(s,address);
        }
    }

    private static long spriteInterpolate(Session s,MethodHandle interpolate,double factor,long first,long second)
                                         throws Throwable {
        try(var scope=s.heap.enter(s.durableHeap)) {
            long address=(long)interpolate.invokeExact(factor,first,second);
            return DataHeap.Results.owns(address)?address:rememberAllocation(s,address);
        }
    }

    private static void registerExport(Session s,KernelExports.Target target) throws ReflectiveOperationException {
        var fn=target.signature();
        var handle=target.handle();
        if(fn.name().equals("MAlloc") || fn.name().equals("CAlloc") || fn.name().equals("DirCur") || fn.name().equals("StrNew") ||
             fn.name().startsWith("Mat4x4") && fn.name().endsWith("New")) {
            var lookup=MethodHandles.lookup();
            var unary=MethodType.methodType(long.class,Session.class,long.class);
            var heap=lookup.findStatic(PromptHost.class,"allocationHeap",unary).bindTo(s);
            var owned=lookup.findStatic(PromptHost.class,"rememberAllocation",unary).bindTo(s);
            handle=MethodHandles.filterArguments(handle,fn.args().size()-1,heap);
            handle=MethodHandles.filterReturnValue(handle,owned);
        } else if(fn.name().equals("SpriteTransform") || fn.name().equals("SpriteInterpolate")) {
            var method=fn.name().equals("SpriteTransform")?"spriteTransform":"spriteInterpolate";
            var wrapper=MethodHandles.lookup().findStatic(PromptHost.class,method,
                handle.type().insertParameterTypes(0,Session.class,MethodHandle.class));
            handle=MethodHandles.insertArguments(wrapper,0,s,handle);
        }
        registerPlatform(s,fn.name(),handle,parameter(fn.result()),carrier(fn.result()),
            fn.args().stream().map(PromptHost::parameter).toList(),
            fn.args().stream().map(PromptHost::carrier).toList(),fn.defaults());
    }

    // Per-session data survives compiler resets. Never carry the previous
    // context's hash chain, or point an index into a temporary caller buffer.
    private static long durableBytes(Session s,byte[] data) {
        long address=DataHeap.calloc(data.length,s.durableHeap);
        if(address==0) throw new OutOfMemoryError("HolyC define");
        MemorySegment.copy(MemorySegment.ofArray(data),0,s.heap.allocation(address),0,data.length);
        return address;
    }

    private static void attachDefine(Session s,long entry) throws Throwable {
        try(var scope=s.heap.enter(s.compilerHeap)) {
            method(s.lexer,"PromptAttachDefine",void.class,2).invokeExact(s.cc,entry);
        }
    }

    private static long installDefine(Session s,long name,byte[] data,List<Integer> offsets) throws Throwable {
        byte[] key=cString(s,name);
        int count=offsets==null?-1:offsets.size();
        long bytes=key.length+data.length+Math.max(count,0)*8L+KernelTypes.recordBytes("CHashDefineStr");
        if(key.length<2 || key.length>145 || s.defineBytes+bytes>LiveOperands.MAX_SESSION_LITERAL_BYTES)
            throw new SourceFailure("Invalid or oversized HolyC define");
        long entry;
        try(var scope=s.heap.enter(s.durableHeap)) {
            long text=durableBytes(s,data);
            long index=0;
            if(count>0) {
                index=DataHeap.calloc(8L*count,s.durableHeap);
                var table=s.heap.allocation(index);
                for(int i=0;i<count;i++) table.setAtIndex(LONG,i,text+offsets.get(i));
            }
            entry=(long)method(s.lexer,"PromptMakeDefine",long.class,4)
                .invokeExact(durableBytes(s,key),text,index,(long)count);
        }
        attachDefine(s,entry);
        s.defineBytes+=bytes;
        s.defines.put(new String(key,StandardCharsets.ISO_8859_1),entry);
        return entry;
    }

    private static long DefineLoad(Session s,long name,long data) throws Throwable {
        return installDefine(s,name,cString(s,data),null);
    }

    private static long DefineLstLoad(Session s,long name,long data) throws Throwable {
        var offsets=new ArrayList<Integer>();
        var bytes=new java.io.ByteArrayOutputStream();
        try {
            for(;;) {
                byte[] part=cString(s,data+bytes.size());
                if(bytes.size()+part.length>LiveOperands.MAX_LITERAL)
                    throw new SourceFailure("Oversized HolyC define list");
                if(part[0]!=0 && part[0]!='@') offsets.add(bytes.size());
                bytes.writeBytes(part);
                if(part[0]==0) break;
            }
        } catch(IllegalArgumentException ex) { throw new SourceFailure(ex.getMessage()); }
        return installDefine(s,name,bytes.toByteArray(),offsets);
    }

    private static long definePrint(Session s,long name,long format,long[] args) throws Throwable {
        byte[] data=formatScalarFields(s,"DefinePrint",format,args);
        installDefine(s,name,java.util.Arrays.copyOf(data,data.length+1),null);
        return 0;
    }

    private static long strPrint(Session s,long destination,long format,long[] args) {
        try {
            byte[] data=formatScalarFields(s,"StrPrint",format,args);
            byte[] bytes=java.util.Arrays.copyOf(data,data.length+1);
            // StrPrintJoin(NULL, ...) returns a newly owned, terminated string.
            if(destination==0) return rememberAllocation(s,durableBytes(s,bytes));
            var target=s.heap.viewTail(destination);
            if(target==null || target.byteSize()<bytes.length)
                throw new SourceFailure("StrPrint: destination is too small");
            DataHeap.View.copy(MemorySegment.ofArray(bytes),0,target,0,bytes.length);
            return destination;
        } catch(IllegalArgumentException ex) {throw new SourceFailure(ex.getMessage());}
    }

    private static long queryDefine(Session s,long name,long op,long sub) throws Throwable {
        if(name==0) return op==1?-1:0;
        // Don't let the compiler hash routine walk arbitrary guest addresses.
        byte[] key=cString(s,name);
        if(key.length>145) throw new SourceFailure("Oversized define name");
        return (long)method(s.lexer,"PromptQueryDefine",long.class,4).invokeExact(s.cc,name,op,sub);
    }

    private static long Define(Session s,long name) throws Throwable { return queryDefine(s,name,0,0); }
    private static long DefineCnt(Session s,long name) throws Throwable { return queryDefine(s,name,1,0); }
    private static long DefineSub(Session s,long sub,long name) throws Throwable { return queryDefine(s,name,2,sub); }

    private static MethodHandle kernelMethod(Session s,String name,Class<?> result,int arity)
            throws ReflectiveOperationException {
        return method(Class.forName("HolyCKernelTypes",false,s.guest.getClassLoader()),name,result,arity);
    }

    private static long WildMatch(Session s,long value,long pattern) throws Throwable {
        if(cString(s,value).length>4096 || cString(s,pattern).length>512)
            throw new SourceFailure("Oversized wildcard expression");
        return (long)kernelMethod(s,"WildMatch",long.class,2).invokeExact(value,pattern);
    }

    private static long FileExtDot(Session s,long source) throws Throwable {
        cString(s,source);
        return (long)kernelMethod(s,"FileExtDot",long.class,1).invokeExact(source);
    }

    private static long FileExtRem(Session s,long source,long target) throws Throwable {
        long dot=FileExtDot(s,source);
        if(dot!=0) {
            if(target!=0) LiveDataMemory.MemCpy(target,dot+1,cString(s,dot+1).length);
            LiveDataMemory.store(dot,0,1);
        } else if(target!=0) LiveDataMemory.store(target,0,1);
        return target;
    }

    private record FileNode(long fullName,long next) {}

    private static void DirEntryDel(Session s,long entry) {
        if(entry==0) return;
        var node=s.directoryNodes.remove(entry);
        if(node==null) throw new SourceFailure("Expected a live directory entry");
        DataHeap.free(node.fullName());
        DataHeap.free(entry);
    }

    private static void DirTreeDel(Session s,long entry) {
        while(entry!=0) {
            var node=s.directoryNodes.get(entry);
            DirEntryDel(s,entry);
            entry=node.next();
        }
    }

    private static String extension(GuestHostIO.DirectoryFile file) {
        int i=file.name().indexOf('.');
        return i<0?"":file.name().substring(i+1);
    }

    private static boolean matchesFile(MethodHandle wild,String name,String[] masks,Session s) throws Throwable {
        long value=allocateString(s,name);
        try {
            boolean found=false;
            for(String mask:masks) {
                if(mask.isEmpty()) break;
                boolean negative=mask.charAt(0)=='!';
                long pattern=allocateString(s,negative?mask.substring(1):mask);
                try {
                    if((long)wild.invokeExact(value,pattern)!=0) {
                        if(negative) return false;
                        found=true;
                    }
                } finally {DataHeap.free(pattern);}
            }
            return found;
        } finally {DataHeap.free(value);}
    }

    private static long fillEntry(Session s,MethodHandle init,long value,long next,GuestHostIO.DirectoryFile file)
            throws Throwable {
        byte[] data=(file.fullName()+'\0').getBytes(StandardCharsets.UTF_8);
        long full=durableBytes(s,data);
        try {
            long offset=data.length-1L-file.name().getBytes(StandardCharsets.UTF_8).length;
            init.invokeExact(value,next,full,offset,file.size(),file.modified(),file.directory()?1L:0L,
                             file.compressed()?1L:0L);
            return full;
        } catch(Throwable failure) {DataHeap.free(full); throw failure;}
    }

    private static long FileFind(Session s,long pointer,long entry,long flags) throws Throwable {
        long files=KernelTypes.integerLiteral("FUF_JUST_FILES"),dirs=KernelTypes.integerLiteral("FUF_JUST_DIRS");
        long toggle=KernelTypes.integerLiteral("FUF_Z_OR_NOT_Z"),scan=KernelTypes.integerLiteral("FUF_SCAN_PARENTS");
        if((flags&~(files|dirs|toggle|scan))!=0) throw new SourceFailure("Invalid FileFind flags");
        if(pointer==0) return 0;
        GuestHostIO.DirectoryFile file;
        try {
            file=GuestHostIO.locateFile(text(s,pointer),(flags&files)!=0,(flags&dirs)!=0,
                                        (flags&toggle)!=0,(flags&scan)!=0);
        } catch(java.io.IOException failure) {file=null;}
          catch(IllegalArgumentException ex) {throw new SourceFailure("FileFind: "+ex.getMessage());}
        if(entry!=0) {
            long bytes=KernelTypes.recordBytes("CDirEntry");
            if(file==null) LiveDataMemory.MemSet(entry,0,bytes);
            else {
                // Initialize only an owned record; validate the caller's
                // complete destination before transferring full_name.
                long tmp=DataHeap.calloc(bytes,s.durableHeap),full=0;
                if(tmp==0) throw new SourceFailure("FileFind: no space for a directory entry");
                try {
                    full=fillEntry(s,kernelMethod(s,"JvmDirEntry",void.class,8),tmp,0,file);
                    LiveDataMemory.MemCpy(entry,tmp,bytes);
                    rememberAllocation(s,full);
                    full=0;
                } finally {
                    if(full!=0) DataHeap.free(full);
                    DataHeap.free(tmp);
                }
            }
        }
        return file==null?0:1;
    }

    private static long FileRead(Session s,long pointer,long size,long attr) {
        long bytes=0,flags=0,result=0;
        try {
            if(pointer!=0) {
                var file=GuestHostIO.locateFile(text(s,pointer),true,false,true,true);
                if(file!=null) {
                    byte[] data=GuestHostIO.readFile(file);
                    bytes=data.length;
                    if(file.compressed()) flags|=KernelTypes.integerLiteral("RS_ATTR_COMPRESSED");
                    if(file.contiguous()) flags|=KernelTypes.integerLiteral("RS_ATTR_CONTIGUOUS");
                    result=DataHeap.calloc(bytes+1,s.durableHeap);
                    if(result==0) throw new SourceFailure("no space for the guest file");
                    MemorySegment.copy(MemorySegment.ofArray(data),0,s.heap.allocation(result),0,bytes);
                }
            }
        } catch(java.io.IOException failure) { /* Not readable: zero both outputs. */ }
          catch(IllegalArgumentException ex) {throw new SourceFailure("FileRead: "+ex.getMessage());}
        try {
            if(attr!=0) LiveDataMemory.store(attr,flags,8);
            if(size!=0) LiveDataMemory.store(size,bytes,8);
            return rememberAllocation(s,result);
        } catch(Throwable failure) {
            if(result!=0) DataHeap.free(result);
            throw failure;
        }
    }

    private static long FilesFind(Session s,long pointer,long flags) throws Throwable {
        long files=KernelTypes.integerLiteral("FUF_JUST_FILES"),dirs=KernelTypes.integerLiteral("FUF_JUST_DIRS");
        if((flags&~(files|dirs))!=0) throw new SourceFailure("Unsupported directory traversal flags");
        String path=text(s,pointer);
        if(path.isEmpty() || path.length()>511) throw new SourceFailure("Invalid guest file mask");
        int split=path.lastIndexOf('/')+1;
        String[] masks=path.substring(split).split(";",-1);
        List<GuestHostIO.DirectoryFile> entries;
        try {
            entries=GuestHostIO.snapshotDirectory(path.substring(0,split));
        } catch(java.io.IOException|IllegalArgumentException ex) {
            throw new SourceFailure("Cannot enumerate the guest directory");
        }
        if(entries.isEmpty()) return 0;
        // DirEntryCompareName puts directories first, then extension, then stem.
        entries.sort(java.util.Comparator.comparing(GuestHostIO.DirectoryFile::directory).reversed()
            .thenComparing(PromptHost::extension).thenComparing(GuestHostIO.DirectoryFile::name));
        var wild=kernelMethod(s,"WildMatch",long.class,2);
        var init=kernelMethod(s,"JvmDirEntry",void.class,8);
        long head=0;
        try {
            for(var file:entries.reversed()) {
                if((flags&(file.directory()?files:dirs))!=0 || !matchesFile(wild,file.name(),masks,s)) continue;
                long value=DataHeap.calloc(KernelTypes.recordBytes("CDirEntry"),s.durableHeap),full=0;
                try {
                    full=fillEntry(s,init,value,head,file);
                    s.directoryNodes.put(value,new FileNode(full,head));
                    head=value;
                } catch(Throwable failure) {
                    if(full!=0) DataHeap.free(full);
                    DataHeap.free(value);
                    throw failure;
                }
            }
            return head;
        } catch(Throwable failure) {
            DirTreeDel(s,head);
            throw failure;
        }
    }

    private static void registerKernelContext(Session s) throws Throwable {
        try {
            Class.forName("HolyCKernelTypes",false,s.guest.getClassLoader());
        } catch(ClassNotFoundException noKernelTypes) {
            return;
        }
        var lookup=MethodHandles.lookup();
        for(var target:KernelExports.scalars()) registerExport(s,target);
        KernelTypes.verifyQueueLayout();
        for(var name:List.of("MemCpy","MemCmp","MemSet","MemSetU16","MemSetU32","MemSetU64","MemSetI64",
                             "QueInit","QueIns","QueInsRev","QueRem","QueCnt","QueSize",
                             "Bt","Bts","Btr","Btc","LBts","LBtr","LBtc","LBEqu")) {
            String method=switch(name) {
            case "MemSetI64" -> "MemSetU64";
            case "LBts","LBtr","LBtc" -> name.substring(1);
            default -> name;
            };
            registerExport(s,KernelExports.target(name,lookup.findStatic(LiveDataMemory.class,method,
                KernelExports.signature(name).descriptor())));
        }
        for(var name:List.of("MAlloc","CAlloc","MSize")) {
            var method=lookup.findStatic(DataHeap.class,name.equals("MSize")?"msize":"guestAlloc",KernelExports.signature(name).descriptor());
            registerExport(s,KernelExports.target(name,method));
        }
        registerExport(s,KernelExports.target("StrNew",lookup.findStatic(GuestStrings.class,"strNew",
            KernelExports.signature("StrNew").descriptor())));
        registerExport(s,KernelExports.target("Unix2CDate",kernelMethod(s,"Unix2CDate",long.class,1)));
        for(var name:List.of("DefineLoad","DefineLstLoad","Define","DefineSub","DefineCnt",
                             "FileRead","FileFind","FilesFind","FileExtDot","FileExtRem","WildMatch","DirTreeDel","DirEntryDel"))
            registerExport(s,KernelExports.target(name,lookup.findStatic(PromptHost.class,name,
                KernelExports.signature(name).descriptor().insertParameterTypes(0,Session.class)).bindTo(s)));
        registerVariadic(s,KernelExports.signature("StrPrint",true),lookup.findStatic(PromptHost.class,"strPrint",
            MethodType.methodType(long.class,Session.class,long.class,long.class,long[].class)).bindTo(s));
        registerVariadic(s,KernelExports.signature("DefinePrint",true),lookup.findStatic(PromptHost.class,"definePrint",
            MethodType.methodType(long.class,Session.class,long.class,long.class,long[].class)).bindTo(s));
        registerExport(s,KernelExports.target("Cd",lookup.findStatic(GuestHostIO.class,"promptCd",
            KernelExports.signature("Cd").descriptor())));
        registerExport(s,KernelExports.target("DirCur",lookup.findStatic(GuestHostIO.class,"saveDirectory",
            KernelExports.signature("DirCur").descriptor())));
        registerExport(s,KernelExports.target("Free",lookup.findStatic(PromptHost.class,"freeAllocation",
            MethodType.methodType(void.class,Session.class,long.class)).bindTo(s)));
        var result=MethodType.methodType(long.class);
        long pointer=(long)s.typeInfo.invokeExact(0L,20L);
        registerPlatform(s,"Fs",lookup.findStatic(PromptHost.class,"currentTask",result),
                         new Parameter(pointer,"CTask",1),AirWordClass.Type.I64,List.of(),List.of(),Map.of());
        registerPlatform(s,"Gs",lookup.findStatic(PromptHost.class,"currentCpu",result),
                         new Parameter(pointer,"CCPU",1),AirWordClass.Type.I64,List.of(),List.of(),Map.of());
    }

    private static long currentTask() { return TaskContext.load(0,FS); }
    private static long currentCpu() { return TaskContext.load(1,0xf8); }

    private static void registerDesktop(Session s,long i64,long f64) throws Throwable {
        Class<?> raster;
        try {
            Class.forName("HolyCKernelTypes",false,s.guest.getClassLoader());
            raster=Class.forName("HcrtGamePrimitives",false,s.guest.getClassLoader());
        } catch(ClassNotFoundException noDesktop) {
            return;
        }
        var lookup=MethodHandles.publicLookup();
        for(var target:KernelExports.desktop(s.guest.getClassLoader(),raster)) registerExport(s,target);
        for(var target:KernelExports.raster(s.guest.getClassLoader())) registerExport(s,target);
        for(var target:KernelExports.sprites(s.guest.getClassLoader())) registerExport(s,target);
        // Reuse the generated layout switch built from SpriteNew.HC, including
        // variable-length records for which only the header is in this table.
        var layout=Class.forName("HcrtSpriteLayout",false,s.guest.getClassLoader());
        var base=lookup.findStatic(layout,"SpriteElementBase",MethodType.methodType(long.class,long.class));
        long count=KernelTypes.integerLiteral("SPT_TYPES_NUM");
        long table=DataHeap.calloc(count*Long.BYTES,s.durableHeap);
        var sizes=s.heap.allocation(table);
        for(long i=0;i<count;i++) sizes.setAtIndex(LONG,i,(long)base.invokeExact(i));
        s.platformGlobals.put("sprite_elem_base_sizes",new Global("sprite_elem_base_sizes",table,
            new Parameter(i64,null,0),List.of(count),count,Long.BYTES,AirWordClass.Type.I64,Map.of()));
        var method=lookup.findStatic(raster,"GrCircle",
                    MethodType.methodType(long.class,long.class,long.class,long.class,long.class,
                                          long.class,double.class,double.class));
        long pointer=(long)s.typeInfo.invokeExact(0L,20L), bool=(long)s.typeInfo.invokeExact(0L,21L);
        var word=AirWordClass.Type.I64;
        var fp=AirWordClass.Type.F64;
        var integer=new Parameter(i64,null,0);
        var real=new Parameter(f64,null,0);
        var clock=Class.forName("HcrtGameClock",false,s.guest.getClassLoader());
        registerExport(s,KernelExports.target("tS",lookup.findStatic(clock,"tS",
            KernelExports.signature("tS").descriptor())));
        registerExport(s,KernelExports.target("Blink",lookup.findStatic(clock,"Blink",
            KernelExports.signature("Blink").descriptor())));
        registerExport(s,KernelExports.target("Wrap",lookup.findStatic(raster,"Wrap",
            KernelExports.signature("Wrap").descriptor())));
        registerExport(s,KernelExports.target("Abs",lookup.findStatic(raster,"Abs",
            KernelExports.signature("Abs").descriptor())));
        registerExport(s,KernelExports.target("GrCircle",method));
        long voidType=(long)s.typeInfo.invokeExact(0L,17L);
        var graphics=Class.forName("aiwnios.runtime.HcrtGraphics",false,s.guest.getClassLoader());
        var checkpoint=MethodHandles.insertArguments(lookup.findStatic(graphics,"applicationCheckpoint",
            MethodType.methodType(void.class,long.class,long.class,long.class,long.class,long.class)),0,
            KernelTypes.integerLiteral("CTRL_ALT_C"),KernelTypes.taskFlagsOffset("task_flags"),
            (1L<<KernelTypes.integerLiteral("TASKf_BREAK_LOCKED")) |
            (1L<<KernelTypes.integerLiteral("TASKf_BREAK_TO_SHIFT_ESC")),
            KernelTypes.taskFlagsOffset("win_inhibit"),1L<<KernelTypes.integerLiteral("WIf_SELF_FOCUS"));
        var sleep=lookup.findStatic(raster,"Sleep",MethodType.methodType(void.class,long.class));
        sleep=MethodHandles.filterReturnValue(sleep,checkpoint);
        registerPlatform(s,"Sleep",MethodHandles.filterReturnValue(sleep,MethodHandles.constant(long.class,0L)),
            new Parameter(voidType,null,0),word,List.of(integer),List.of(word),Map.of());
        var yield=lookup.findStatic(GuestScheduler.class,"yieldTask",KernelExports.signature("Yield").descriptor());
        registerExport(s,KernelExports.target("Yield",MethodHandles.filterReturnValue(yield,checkpoint)));
        var random=MethodType.methodType(long.class);
        long u16=(long)s.typeInfo.invokeExact(0L,22L), i32=(long)s.typeInfo.invokeExact(0L,23L);
        registerPlatform(s,"RandU16",lookup.findStatic(raster,"RandU16",random),
            new Parameter(u16,null,0),word,List.of(),List.of(),Map.of());
        registerPlatform(s,"RandI32",lookup.findStatic(raster,"RandI32",random),
            new Parameter(i32,null,0),word,List.of(),List.of(),Map.of());
        var settings=Class.forName("HcrtGameSettings",false,s.guest.getClassLoader());
        var settingsArgs=List.of(new Parameter(pointer,"CTask",1),integer);
        var settingsCarriers=List.of(word,word);
        var settingsDefaults=Map.of(0,0L,1,0L);
        var push=lookup.findStatic(settings,"SettingsPush",MethodType.methodType(long.class,long.class,long.class));
        registerPlatform(s,"SettingsPush",push,new Parameter(pointer,"CTaskSettings",1),word,
            settingsArgs,settingsCarriers,settingsDefaults);
        var pop=lookup.findStatic(settings,"SettingsPop",MethodType.methodType(void.class,long.class,long.class));
        registerPlatform(s,"SettingsPop",MethodHandles.filterReturnValue(pop,MethodHandles.constant(long.class,0L)),
            new Parameter(voidType,null,0),word,settingsArgs,settingsCarriers,settingsDefaults);
        s.voidType=voidType;
        for(var pair:Map.of("DCNew","createDevice", "DCAlias","aliasDevice", "DCDel","deleteDevice",
                            "DCDepthBufAlloc","allocateDeviceDepth","DCDepthBufRst","resetDeviceDepth",
                            "DCFill","fillDevice").entrySet()) {
            var name=pair.getKey();
            registerExport(s,KernelExports.target(name,lookup.findStatic(graphics,pair.getValue(),
                KernelExports.signature(name).descriptor())));
        }
        for(var name:List.of("Snd","SndRst","Beep","SndTaskEndCB","MusicSettingsRst","Play","Refresh","AutoComplete","WinBorder","WinMax","MenuPush","MenuPop")) {
            var fn=KernelExports.signature(name);
            MethodHandle handle;
            if(name.equals("Play")) {
                var checked=lookup.findStatic(graphics,"settingsPlay",fn.descriptor());
                var diagnostic=MethodHandles.lookup().findStatic(PromptHost.class,"rejectScore",
                    MethodType.methodType(void.class,IllegalArgumentException.class));
                handle=MethodHandles.catchException(checked,IllegalArgumentException.class,diagnostic);
            } else handle=lookup.findStatic(settings,name,fn.descriptor());
            if(name.equals("Refresh")) handle=MethodHandles.filterReturnValue(handle,checkpoint);
            registerExport(s,KernelExports.target(name,handle));
        }
        for(var pair:Map.of("Exit","settingsExit","Kill","settingsKill","PutExcept","settingsPutExcept").entrySet()) {
            var fn=KernelExports.signature(pair.getKey());
            registerExport(s,KernelExports.target(fn.name(),lookup.findStatic(graphics,pair.getValue(),fn.descriptor())));
        }
        var input=Class.forName("HcrtGameInput",false,s.guest.getClassLoader());
        var scan=KernelExports.signature("ScanKey");
        registerExport(s,KernelExports.target(scan.name(),lookup.findStatic(input,scan.name(),scan.descriptor())));
        var localLookup=MethodHandles.lookup();
        var queDel=KernelExports.signature("QueDel");
        var checkedQueue=localLookup.findStatic(PromptHost.class,"queueDelete",
            queDel.descriptor().insertParameterTypes(0,Session.class)).bindTo(s);
        registerExport(s,KernelExports.target(queDel.name(),checkedQueue));
        var print=KernelExports.signature("Print",true);
        var text=localLookup.findStatic(PromptHost.class,"print",
            print.descriptor().appendParameterTypes(long[].class).insertParameterTypes(0,Session.class)).bindTo(s);
        registerVariadic(s,print,MethodHandles.filterReturnValue(text,MethodHandles.constant(long.class,0L)));
        var chars=KernelExports.signature("PutChars");
        var packed=localLookup.findStatic(PromptHost.class,"putChars",
            chars.descriptor().insertParameterTypes(0,Session.class)).bindTo(s);
        registerExport(s,KernelExports.target(chars.name(),packed));
        var grPrint=KernelExports.signature("GrPrint",true);
        var put=lookup.findStatic(graphics,"grPrintText",
            MethodType.methodType(long.class,long.class,long.class,long.class,byte[].class));
        var adapter=localLookup.findStatic(PromptHost.class,"grPrint",
            grPrint.descriptor().appendParameterTypes(long[].class)
                .insertParameterTypes(0,Session.class,MethodHandle.class));
        registerVariadic(s,grPrint,MethodHandles.insertArguments(adapter,0,s,put));
        var regWrite=KernelExports.signature("RegWrite",true);
        var rewrite=localLookup.findStatic(PromptHost.class,"registryWrite",
            regWrite.descriptor().appendParameterTypes(long[].class).insertParameterTypes(0,Session.class)).bindTo(s);
        registerVariadic(s,regWrite,rewrite);
        for(var target:DesktopLinks.bind(s.guest.getClassLoader(),s.platformFunctions.keySet(),checkpoint,
                lookup.findStatic(graphics,"graphics",MethodType.methodType(long.class))))
            registerExport(s,target);
        var globals=(Map<?,?>)lookup.findStatic(graphics,"promptGlobals",MethodType.methodType(Map.class)).invokeExact();
        for(var item:Map.of("winmgr","CWinMgrGlbls","cnts","CCntsGlbls","music","CMusicGlbls",
                              "gr","CGrGlbls","ms","CMsStateGlbls","kbd","CKbdStateGlbls").entrySet()) {
            Long address=(Long)globals.get(item.getKey());
            if(address==null) continue;
            var type=new Parameter(pointer,item.getValue(),0);
            s.platformGlobals.put(item.getKey(),new Global(item.getKey(),address,type,List.of(),1,
                KernelTypes.recordBytes(item.getValue()),word,Map.of()));
        }
        var longs=MethodType.methodType(long.class,long.class,long.class,long.class,long.class,long.class,
                                       long.class,long.class);
        s.appSpawn=lookup.findStatic(graphics,"applicationSpawn",longs.insertParameterTypes(1,MethodHandle.class));
        s.appKill=lookup.findStatic(graphics,"settingsKill",
            MethodType.methodType(long.class,long.class,long.class,long.class));
        var local=MethodHandles.lookup();
        s.appRun=local.findStatic(PromptHost.class,"runApplication",
            MethodType.methodType(void.class,ProgramLinker.class,long.class,long.class));
        var spawn=local.findStatic(PromptHost.class,"spawn",longs.insertParameterTypes(0,Session.class)).bindTo(s);
        var task=new Parameter(pointer,"CTask",1);
        for(String name:List.of("sys_task_being_scrn_updated","sys_winmgr_task")) {
            Long address=(Long)globals.get(name);
            if(address!=null) s.platformGlobals.put(name,new Global(name,address,task,List.of(),1,8,word,Map.of()));
        }
        var opaque=new Parameter(pointer,null,1);
        long runnable=(long)method(Class.forName("HcrtCompiledTask"),"Layout",long.class,1).invokeExact(22L);
        registerPlatform(s,"Spawn",spawn,task,word,List.of(opaque,opaque,opaque,integer,task,integer,integer),
                         java.util.Collections.nCopies(7,word),Map.of(1,0L,2,0L,3,-1L,4,0L,5,0L,6,runnable));
        Class<?> doc;
        try {doc=Class.forName("HcrtCompiledDolDoc",false,s.guest.getClassLoader());}
        catch(ClassNotFoundException noDolDoc) {return;}
        var document=new Parameter(pointer,"CDoc",1);
        var boolType=new Parameter(bool,null,0);
        var cursor=lookup.findStatic(doc,"DocCursor",MethodType.methodType(long.class,long.class,long.class));
        registerPlatform(s,"DocCursor",cursor,boolType,word,List.of(boolType,document),
            settingsCarriers,settingsDefaults);
        var clear=lookup.findStatic(doc,"DocClear",MethodType.methodType(void.class,long.class,long.class));
        registerPlatform(s,"DocClear",MethodHandles.filterReturnValue(clear,MethodHandles.constant(long.class,0L)),
            new Parameter(voidType,null,0),word,List.of(document,boolType),settingsCarriers,settingsDefaults);
        var getChar=lookup.findStatic(input,"GetChar",MethodType.methodType(long.class,long.class,long.class,long.class));
        registerPlatform(s,"GetChar",getChar,integer,word,List.of(new Parameter(i64,null,1),boolType,boolType),
                         List.of(word,word,word),Map.of(0,0L,1,1L,2,0L));
    }

    private static void runApplication(ProgramLinker linker,long token,long argument) {
        linker.invoke(token,TASK_ENTRY,argument);
    }

    private static long spawn(Session s,long target,long argument,long name,long cpu,long parent,long stack,long flags)
            throws Throwable {
        if(current()!=s) throw new IllegalStateException("Spawn requires the defining HolyC session");
        var callback=s.definitions.values().stream().filter(fn->fn.token()==target).findFirst().orElse(null);
        if(callback==null || callback.returnType().raw()!=s.voidType ||
           !callback.handle().type().equals(MethodType.methodType(long.class,long.class)))
            throw new SourceFailure("Spawn requires a live HolyC U0 single-word task entry");
        if(s.applicationTasks.size()>=256) throw new SourceFailure("Too many application tasks in this JVM session");
        var run=MethodHandles.insertArguments(s.appRun,0,s.program,target);
        long task=(long)s.appSpawn.invokeExact(target,run,argument,name,cpu,parent,stack,flags);
        if(task!=0) s.applicationTasks.add(task);
        return task;
    }

    private static void retireApplications(Session s) throws Throwable {
        // Child stacks can hold function capabilities and literal addresses.
        // Revoke neither until the children have unwound or already exited.
        if(s.appKill!=null) for(long task:s.applicationTasks.reversed()) {
            long ignored=(long)s.appKill.invokeExact(task,1L,0L);
        }
    }

    private static void registerVariadic(Session s,KernelExports.Prototype fn,MethodHandle adapter)
            throws ReflectiveOperationException {
        registerExport(s,new KernelExports.Target(fn,adapter.asCollector(long[].class,0)));
        s.variadicTargets.put(fn.name(),adapter);
    }

    private static void queueDelete(Session s,long head,long unlink) {
        var nodes=new java.util.LinkedHashSet<Long>();
        long link=LiveDataMemory.load(head,8);
        while(link!=head) {
            if(nodes.size()>=65536 || !s.ownedBlocks.contains(link) || !nodes.add(link))
                throw new SourceFailure("QueDel needs an owned, closed queue");
            if(s.heap.payloadSize(link)<16)
                throw new SourceFailure("QueDel needs complete queue nodes");
            link=LiveDataMemory.load(link,8);
        }
        if(unlink!=0) LiveDataMemory.QueInit(head);
        for(long address:nodes) freeAllocation(s,address);
    }

    private static void print(Session s,long format,long[] args) throws Throwable {
        output(s,new String(formatScalarFields(s,"Print",format,args),StandardCharsets.ISO_8859_1));
    }

    private static void putChars(Session s,long chars) throws Throwable {
        var text=new StringBuilder(8);
        for(;chars!=0;chars>>>=8)
            if((chars&255)!=0) text.append((char)(chars&255));
        output(s,text.toString());
    }

    private static long registryWrite(Session s,long path,long format,long[] args) {
        try {
            return s.registry.write(text(s,path),formatScalarFields(s,"RegWrite",format,args))?1:0;
        } catch(IllegalArgumentException rejected) {
            if(rejected instanceof SourceFailure failure) throw failure;
            throw new SourceFailure("RegWrite: "+rejected.getMessage());
        }
    }

    /** Bridge common HolyC scalar printf fields to the guest glyph renderer. */
    private static long grPrint(Session s,MethodHandle draw,long dc,long x,long y,long format,long[] args)
            throws Throwable {
        try {
            return (long)draw.invokeExact(dc,x,y,formatScalarFields(s,"GrPrint",format,args));
        } catch(IllegalArgumentException rejected) {
            if(rejected instanceof SourceFailure failure) throw failure;
            throw new SourceFailure("GrPrint: "+rejected.getMessage());
        }
    }

    private static byte[] formatScalarFields(Session s,String name,long format,long[] args) {
        var bytes=cString(s,format);
        if(bytes.length>4096) throw new SourceFailure(name + " format is too long");
        var spec=new String(bytes,0,bytes.length-1,StandardCharsets.ISO_8859_1);
        var text=new StringBuilder();
        int arg=0;
        for(int i=0;i<spec.length();i++) {
            char c=spec.charAt(i);
            if(c!='%') {text.append(c); continue;}
            i++;
            if(i==spec.length()) throw new SourceFailure("Incomplete " + name + " format");
            if(spec.charAt(i)=='%') {text.append('%'); continue;}
            // HolyC StrPrint: h is a repeat count for the packed character
            // conversion, not the C short length modifier. Width and repeat
            // have separate argument positions.
            boolean left=spec.charAt(i)=='-';
            if(left) i++;
            boolean zero=i<spec.length() && spec.charAt(i)=='0';
            long width=0,precision=0;
            if(i<spec.length() && spec.charAt(i)=='*') {
                if(arg>=args.length) throw new SourceFailure("Missing " + name + " width");
                width=args[arg++];
                if(width<0 || width>256) throw new SourceFailure(name+" width out of range");
                i++;
            } else while(i<spec.length() && spec.charAt(i)>='0' && spec.charAt(i)<='9') {
                width=width*10+spec.charAt(i++)-'0';
                if(width>256) throw new SourceFailure(name + " field is too wide");
            }
            boolean truncate=i<spec.length() && spec.charAt(i)=='t';
            if(truncate) i++;
            boolean repeated=i<spec.length() && spec.charAt(i)=='h';
            long repeat=repeated?0:1;
            if(repeated) {
                i++;
                if(i<spec.length() && spec.charAt(i)=='*') {
                    if(arg>=args.length) throw new SourceFailure("Missing " + name + " repeat count");
                    repeat=args[arg++];
                    i++;
                } else {
                    boolean negative=i<spec.length() && spec.charAt(i)=='-';
                    if(negative) i++;
                    while(i<spec.length() && spec.charAt(i)>='0' && spec.charAt(i)<='9') {
                        repeat=repeat*10+spec.charAt(i++)-'0';
                        if(repeat>8192) throw new SourceFailure(name+" repeat count out of range");
                    }
                    if(negative) repeat=0;
                }
                if(repeat>8192) throw new SourceFailure(name+" repeat count out of range");
                if(i>=spec.length() || spec.charAt(i)!='c' && spec.charAt(i)!='C')
                    throw new SourceFailure("Unsupported " + name + " auxiliary conversion");
            }
            int suffix=i;
            if(i<spec.length() && spec.charAt(i)=='.') {
                i++;
                while(i<spec.length() && spec.charAt(i)>='0' && spec.charAt(i)<='9') {
                    precision=precision*10+spec.charAt(i++)-'0';
                    if(precision>18) throw new SourceFailure(name + " precision is too large");
                }
            }
            if(i>=spec.length() || arg>=args.length)
                throw new SourceFailure("Missing " + name + " argument or conversion");
            long bits=args[arg++];
            char conversion=spec.charAt(i);
            if(conversion=='c' || conversion=='C') {
                var field=new StringBuilder();
                for(long n=bits;(n&255)!=0;n>>>=8) {
                    char ch=(char)(n&255);
                    field.append(conversion=='C' && ch>='a' && ch<='z'?(char)(ch-32):ch);
                }
                if(truncate && field.length()>width) field.setLength((int)width);
                String pad=" ".repeat((int)Math.max(0,width-field.length()));
                var block=left?field+pad:pad+field;
                long count=Math.max(0,repeat);
                if(text.length()+count*block.length()>8192) throw new SourceFailure(name+" output is too long");
                text.append(block.repeat((int)count));
                continue;
            }
            if(truncate && conversion!='s') throw new SourceFailure("Unsupported " + name + " truncation");
            Object value=switch(conversion) {
                case 'd','x','X','o' -> (Long)bits;
                case 'f','e','E','g','G' -> (Double)Double.longBitsToDouble(bits);
                case 's' -> {
                    if(bits==0) yield "";
                    var str=cString(s,bits);
                    if(str.length>4096) throw new SourceFailure(name + " string is too long");
                    int length=truncate?(int)Math.min(width,str.length-1):str.length-1;
                    yield new String(str,0,length,StandardCharsets.ISO_8859_1);
                }
                default -> throw new SourceFailure("Unsupported " + name + " format: %"+spec.charAt(i));
            };
            try {
                String flags=width==0?"":(left?"-":zero?"0":"")+width;
                text.append(String.format(Locale.ROOT,"%"+flags+spec.substring(suffix,i+1),value));
            } catch(java.util.IllegalFormatException invalid) {
                throw new SourceFailure(name+": "+invalid.getMessage());
            }
            if(text.length()>8192) throw new SourceFailure(name + " output is too long");
        }
        return text.toString().getBytes(StandardCharsets.ISO_8859_1);
    }

    private static void rejectScore(IllegalArgumentException invalid) {
        throw new SourceFailure(invalid.getMessage());
    }

    private static long registryDefault(long path,long value,long adam) {
        Session s=current();
        if(adam!=0) throw new SourceFailure("JVM user registry cannot execute defaults in Adam");
        try {
            byte[] source=cString(s,value);
            return s.registry.defineDefault(text(s,path),java.util.Arrays.copyOf(source,source.length-1))?1:0;
        } catch(IllegalArgumentException invalid) {throw new SourceFailure(invalid.getMessage());}
    }

    private static long registryExecute(long path) throws Throwable {
        Session s=current();
        byte[] source;
        try {source=s.registry.source(text(s,path));}
        catch(IllegalArgumentException invalid) {throw new SourceFailure(invalid.getMessage());}
        if(source.length==0) return 0;
        if(s.cc==0 || s.registryDepth>=4 || s.pendingGlobal!=null)
            throw new SourceFailure("Nested HolyC registry execution exceeds its supported context");
        long outer=s.cc, outerToken=s.token, queue=(long)s.answer.invokeExact(7L);
        var outerCode=s.pending;
        var outerLast=s.last;
        int outerCompiled=s.compiled;
        long nested=HolyCLexHost.nested(s.lexer,source);
        method(s.lexer,"PromptBorrowHash",void.class,2).invokeExact(nested,outer);
        // Share the live compiler heap. Added hash records must survive until
        // the outer include completes; the parent compiler owns them.
        var insert=method(s.guest,"QueIns",void.class,2);
        var remove=method(s.guest,"QueRem",void.class,1);
        insert.invokeExact(nested,queue);
        s.cc=nested;
        s.pending=null;
        s.token=0;
        s.registryDepth++;
        try {
            LoopHost.Lex(nested);
            return (long)method(s.guest,"ExeCmdLine",long.class,1).invokeExact(nested);
        } finally {
            s.registryDepth--;
            try {s.release();}
            finally {
                try {remove.invokeExact(nested);}
                finally {
                    s.cc=outer;
                    s.pending=outerCode;
                    s.token=outerToken;
                    s.last=outerLast;
                    s.compiled=outerCompiled;
                }
            }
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
        s.active.invokeExact(s.cc,0L);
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

    private record Attachment(int end,byte[] bytes) {}
    private static final java.util.regex.Pattern INSERT_BIN=java.util.regex.Pattern.compile(
        "\\$IB(?:[ \t]*,[ \t]*\"[^\"\\r\\n]*\")?[ \t]*,[ \t]*BI[ \t]*=[ \t]*([0-9]{1,10})[ \t]*\\$",
        java.util.regex.Pattern.CASE_INSENSITIVE);

    /** A source DolDoc stores raw binary bins after its first NUL. Their
     * serialized interval is CDocBin.start..end: four little-endian U32
     * words, followed by size bytes. Source text is never rewritten. */
    private static Map<Integer,Attachment> sourceAttachments(byte[] source,int text) {
        var tags=INSERT_BIN.matcher(new String(source,0,text,StandardCharsets.ISO_8859_1));
        if(!tags.find()) return Map.of();
        if(text==source.length) throw new SourceFailure("Missing DolDoc binary attachment table");
        var data=java.nio.ByteBuffer.wrap(source,text+1,source.length-text-1)
            .slice().order(java.nio.ByteOrder.LITTLE_ENDIAN);
        var bins=new LinkedHashMap<Integer,byte[]>();
        while(data.hasRemaining()) {
            if(data.remaining()<16 || bins.size()>=4096)
                throw new SourceFailure("Invalid DolDoc binary attachment header");
            int number=data.getInt();
            data.getInt(); // flags
            int size=data.getInt();
            data.getInt(); // use count
            if(number==0 || size<0 || size>LiveOperands.MAX_LITERAL || size>data.remaining() || bins.containsKey(number))
                throw new SourceFailure("Invalid or duplicated DolDoc binary attachment");
            var bytes=new byte[size];
            data.get(bytes);
            bins.put(number,bytes);
        }
        var references=new LinkedHashMap<Integer,Attachment>();
        do {
            int number;
            try {number=Integer.parseUnsignedInt(tags.group(1));}
            catch(NumberFormatException invalid) {throw new SourceFailure("Invalid DolDoc binary attachment number");}
            var bytes=bins.get(number);
            if(bytes==null) throw new SourceFailure("Missing DolDoc binary attachment "+Integer.toUnsignedString(number));
            references.put(tags.start(),new Attachment(tags.end(),bytes));
        } while(tags.find());
        return references;
    }

    /** Return the actual guest token payload when the original lexer is
     * positioned on a validated binary tag in its current source buffer. */
    public static long attachmentToken(long cc,long buffer,long cursor,long out) {
        Session s=ACTIVE.get();
        if(s==null || s.cc!=cc) return 0;
        var source=s.sourceAttachments.get(buffer);
        long offset=cursor-buffer;
        if(source==null || offset<0 || offset>Integer.MAX_VALUE) return 0;
        var attachment=source.get((int)offset);
        if(attachment==null) return 0;
        int size=attachment.bytes().length;
        long payload=DataHeap.calloc(size+1L,0);
        if(payload==0) throw new OutOfMemoryError("HolyC binary attachment token");
        var packet=s.heap.allocation(out);
        MemorySegment.copy(MemorySegment.ofArray(attachment.bytes()),0,s.heap.allocation(payload),0,size);
        packet.setAtIndex(LONG,0,payload);
        packet.setAtIndex(LONG,1,size);
        packet.setAtIndex(LONG,2,buffer+attachment.end());
        return 1;
    }

    public static void forgetAttachments(long buffer) {
        Session s=ACTIVE.get();
        if(s!=null) s.sourceAttachments.remove(buffer);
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
        int text=0;
        while(text<source.length && source[text]!=0) text++;
        var attachments=sourceAttachments(source,text);
        long bytes=DataHeap.calloc(source.length+1L,0);
        if(bytes==0) throw new OutOfMemoryError("HolyC include buffer");
        long includeName=0;
        try {
            MemorySegment.copy(MemorySegment.ofArray(source),0,s.heap.allocation(bytes),0,source.length);
            includeName=allocateString(s,file.name());
            method(s.lexer,"LexIncludeStr",void.class,4).invokeExact(cc,includeName,bytes,1L);
            if(!attachments.isEmpty()) s.sourceAttachments.put(bytes,attachments);
            s.sourceBytes+=source.length;
            s.sourceTextBytes+=text;
            LoopHost.mountedSourceBudget(s.sourceTextBytes);
        } catch(Throwable failure) {
            DataHeap.free(bytes);
            throw failure;
        } finally { if(includeName!=0) DataHeap.free(includeName); }
        // Ownership of the file buffer transferred to the original LexFilePop.
    }

    private static long allocateString(Session s,String value) {
        return allocateString(s,value,StandardCharsets.UTF_8);
    }

    private static long allocateString(Session s,String value,java.nio.charset.Charset charset) {
        byte[] data=(value+'\0').getBytes(charset);
        long address=DataHeap.calloc(data.length,0);
        if(address==0) throw new OutOfMemoryError("HolyC source name");
        MemorySegment.copy(MemorySegment.ofArray(data),0,s.heap.allocation(address),0,data.length);
        return address;
    }

    /** The filename is the canonical guest path provided by readInclude,
     * never a host path. A root-level file keeps the slash in T:/. */
    public static long sourceDirectory(long file) {
        if(file==0) return GuestHostIO.saveDirectory(0,0);
        Session s=current();
        String path=text(s,file);
        int slash=path.lastIndexOf('/');
        if(slash<2) return GuestHostIO.saveDirectory(0,0);
        return allocateString(s,path.substring(0,Math.max(3,slash)));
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

    // HolyC identifiers are byte strings, not necessarily valid UTF-8. Use a
    // lossless one-to-one mapping for the hash-table rebind, not for paths.
    private static String identifier(Session s,long address) {
        byte[] chars=cString(s,address);
        return new String(chars,0,chars.length-1,StandardCharsets.ISO_8859_1);
    }

    static byte[] desktopString(long address) {return cString(current(),address);}

    private static byte[] cString(Session s,long address) {
        var tail=s.heap.viewTail(address);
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
        Session s=ACTIVE.get();
        if(s==null) return LoopHost.compare(a,b);
        return java.util.Arrays.compareUnsigned(cString(s,a),cString(s,b));
    }

    public static double seconds() { return current().platform.invokeImport("clock")/1_000_000.0; }

    public static long copyString(long dst,long src) {
        Session s=current();
        var source=s.heap.viewTail(src);
        var target=s.heap.viewTail(dst);
        if(source==null || target==null) throw new IllegalArgumentException("Unregistered prompt string");
        long size=0;
        while(size<source.byteSize() && source.get(ValueLayout.JAVA_BYTE,size)!=0) size++;
        if(size>=source.byteSize()) throw new IllegalArgumentException("Unterminated prompt string");
        DataHeap.View.copy(source,0,target,0,size+1);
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
        String name=identifier(s,nameAddress);
        if(!s.continuous) throw new SourceFailure("Definitions require a continuous terminal");
        Forward prior=s.forwards.get(name);
        if(prior!=null) return prior.slot()+1L;
        if(s.platformFunctions.containsKey(name) || s.definitions.containsKey(name) || s.globals.containsKey(name))
            throw new SourceFailure("Prompt symbol already defined");
        if(s.functions.size()>=CirLoopLowering.MODULE_SLOTS)
            throw new SourceFailure("Too many functions in the terminal scope");
        return s.functions.size()+1L;
    }

    private static void bindSymbol(Session s,MethodHandle bind,String label,long slot,long argc,long shape) throws Throwable {
        long name=allocateString(s,label,StandardCharsets.ISO_8859_1);
        try {
            bind.invokeExact(s.cc,name,slot,argc,shape);
        } finally { DataHeap.free(name); }
    }

    private static Parameter parameter(Session s,long address) throws Throwable {
        if(address==0) throw new SourceFailure("Missing HolyC parameter type");
        long raw=(long)s.typeInfo.invokeExact(address,1L);
        long depth=(long)s.typeInfo.invokeExact(address,2L);
        long name=(long)s.typeInfo.invokeExact(address,0L);
        if(raw==(long)s.typeInfo.invokeExact(0L,20L) ||
           (name!=0 && s.externalRecordNames.contains(identifier(s,name)))) {
            if(name==0) throw new SourceFailure("Unnamed record types are not persistent in the prompt");
            return new Parameter(raw,identifier(s,name),depth);
        }
        if(raw<1 || raw>10) throw new SourceFailure("Unsupported prompt argument type");
        return new Parameter(raw,null,depth);
    }

    /** Snapshot actual compiler members; retain no pointers from that context. */
    private static void recordType(Session s,Parameter type,long address,
                                   Map<String,RecordType> captured) throws Throwable {
        if(type.name()==null || s.externalRecordNames.contains(type.name()) ||
                s.records.containsKey(type.name()) || captured.containsKey(type.name())) return;
        // The class and its contiguous pointer variants have the actual HolyC
        // ABI stride. This is obtained from the guest rather than assumed.
        long base=address-type.depth()*(long)s.typeInfo.invokeExact(0L,16L);
        if((long)s.typeInfo.invokeExact(base,4L)!=0)
            throw new SourceFailure("Unsupported persistent record forwarding type");
        if(s.records.size()+captured.size()>=64) throw new SourceFailure("Too many persistent prompt record types");
        long size=(long)s.typeInfo.invokeExact(base,3L);
        if(size<1 || size>65536) throw new SourceFailure("Invalid persistent record size");
        // Preserve the actual base-class link (not a flattened copy).
        // Members keep their original packed byte offsets and shadowing.
        long parentAddress=(long)s.typeInfo.invokeExact(base,5L);
        Parameter parent=parentAddress==0?null:parameter(s,parentAddress);
        var fields=new ArrayList<Field>();
        captured.put(type.name(),new RecordType(type.name(),size,parent,fields));
        if(parent!=null) {
            if(parentAddress==base || parent.name()==null || parent.depth()!=0 ||
               (long)s.typeInfo.invokeExact(parentAddress,3L)>size)
                throw new SourceFailure("Invalid persistent record base");
            recordType(s,parent,parentAddress,captured);
        }
        for(long field=(long)s.typeInfo.invokeExact(base,6L);field!=0;field=(long)s.typeInfo.invokeExact(field,12L)) {
            long name=(long)s.typeInfo.invokeExact(field,7L);
            if(name==0 || fields.size()>=256 || (long)s.typeInfo.invokeExact(field,13L)!=0 ||
                    (long)s.typeInfo.invokeExact(field,14L)!=0)
                throw new SourceFailure("Unsupported persistent record member");
            long fieldType=(long)s.typeInfo.invokeExact(field,8L);
            var decoded=parameter(s,fieldType);
            recordType(s,decoded,fieldType,captured);
            long offset=(long)s.typeInfo.invokeExact(field,9L);
            long bytes=(long)s.typeInfo.invokeExact(field,10L);
            long count=(long)s.typeInfo.invokeExact(field,15L)!=0?(long)s.typeInfo.invokeExact(field,11L):0;
            if(offset<0 || bytes<0 || offset>size-bytes || count<0 || count>65536)
                throw new SourceFailure("Invalid persistent record member layout");
            fields.add(new Field(identifier(s,name),decoded,offset,bytes,count));
        }
        captured.put(type.name(),new RecordType(type.name(),size,parent,List.copyOf(fields)));
    }

    private static long resolveType(Session s,Parameter type) throws Throwable {
        long name=type.name()==null?0:allocateString(s,type.name(),StandardCharsets.ISO_8859_1);
        try { return (long)s.typeResolve.invokeExact(s.cc,type.raw(),name,type.depth()); }
        finally { if(name!=0) DataHeap.free(name); }
    }

    private static void bindRecords(Session s) throws Throwable {
        var allocated=new LinkedHashMap<RecordType,Long>();
        var remaining=new LinkedHashMap<>(s.records);
        while(!remaining.isEmpty()) {
            int before=remaining.size();
            for(var it=remaining.values().iterator();it.hasNext();) {
                var type=it.next();
                if(type.parent()!=null && remaining.containsKey(type.parent().name())) continue;
                long parent=type.parent()==null?0:resolveType(s,type.parent());
                long name=allocateString(s,type.name(),StandardCharsets.ISO_8859_1);
                try {
                    long handle=(long)s.recordNew.invokeExact(s.cc,name,type.size(),parent);
                    if(handle!=0) allocated.put(type,handle);
                } finally {DataHeap.free(name);}
                it.remove();
            }
            if(before==remaining.size()) throw new SourceFailure("Cyclic HolyC base classes");
        }
        for(var item:allocated.entrySet()) for(var field:item.getKey().fields()) {
            long owner=item.getValue(), name=allocateString(s,field.name(),StandardCharsets.ISO_8859_1);
            try {s.recordMember.invokeExact(s.cc,owner,name,resolveType(s,field.type()),
                                            field.offset(),field.size(),field.count());}
            finally {DataHeap.free(name);}
        }
    }

    private static void bindDefinitions(Session s) throws Throwable {
        if(s.externalRecordNames.contains("CTask") && !s.platformFunctions.containsKey("Fs")) {
            long i64=(long)s.typeInfo.invokeExact(0L,19L), f64=(long)s.typeInfo.invokeExact(0L,18L);
            registerKernelContext(s);
            registerDesktop(s,i64,f64);
            for (var target : KernelExports.automatic(s.guest.getClassLoader(), s.platformFunctions.keySet()))
                registerExport(s,target);
        }
        bindRecords(s);
        for(long entry:s.defines.values()) attachDefine(s,entry);
        var bind=method(s.guest,"PromptBindSymbol",void.class,5);
        long slot=1;
        for(var definition:s.functions) {
            var f=definition.prototype();
            var params=definition.parameters();
            long signature=DataHeap.calloc(Long.BYTES*(3L*params.size()+2L),0);
            if(signature==0) throw new OutOfMemoryError("HolyC prompt function signature");
            try {
                var layout=s.heap.allocation(signature);
                layout.setAtIndex(LONG,0,resolveType(s,definition.returnType()));
                for(int i=0;i<params.size();i++) {
                    layout.setAtIndex(LONG,3L*i+1,resolveType(s,params.get(i)));
                    Long defaultBits=definition.defaults().get(i);
                    if(defaultBits!=null) {
                        layout.setAtIndex(LONG,3L*i+2,1L);
                        layout.setAtIndex(LONG,3L*i+3,defaultBits);
                    }
                }
                layout.setAtIndex(LONG,3L*params.size()+1L,s.variadicTargets.containsKey(f.name())?1L:0L);
                boolean intrinsic=f.name().equals("ToBool") && s.platformFunctions.containsKey(f.name());
                bindSymbol(s,bind,f.name(),intrinsic?0:slot,f.argc(),signature);
                slot++;
            } finally {DataHeap.free(signature);}
        }
        if(!s.reportedExports && Boolean.getBoolean("hcrt.verifyExports")) {
            for(var e:s.platformFunctions.entrySet()) {
                var f=e.getValue();
                StringBuilder defaults=new StringBuilder();
                for(int i=0;i<f.parameters().size();i++) defaults.append(f.defaults().containsKey(i)?'1':'0');
                System.err.printf("hcrt-bound %s %s %s%n",e.getKey(),f.handle().type().descriptorString(),defaults);
            }
            s.reportedExports=true;
        }
        var allGlobals=new ArrayList<>(s.platformGlobals.values());
        allGlobals.addAll(s.globals.values());
        for(var global:allGlobals) {
            var shape=global.shape();
            long signature=DataHeap.calloc(Long.BYTES*(shape.size()+1L),0);
            if(signature==0) throw new OutOfMemoryError("HolyC global shape");
            try {
                var memory=s.heap.allocation(signature);
                memory.setAtIndex(LONG,0,resolveType(s,global.parameter()));
                for(int i=0;i<shape.size();i++) memory.setAtIndex(LONG,i+1,shape.get(i));
                bindSymbol(s,bind,global.name(),global.address(),-1-shape.size(),signature);
            } finally {DataHeap.free(signature);}
        }
    }

    public static long arrayExtent(long cc) throws Throwable {
        Session s=current();
        if(s.cc!=cc || s.pendingGlobal!=null)
            throw new IllegalStateException("Unexpected global array extent context");
        long count=(long)s.count.invokeExact(cc);
        if((long)s.valid.invokeExact(cc,count)==0) throw new IllegalStateException("Invalid global extent CIR");
        var extent=compileBody(s,"$PromptExtent",0,List.of(),List.of(),AirWordClass.Type.I64,count,0).handle();
        return (long)extent.invokeExact();
    }

    public static long allocateGlobal(long nameAddress,long width,long rank,long signature,long f64) throws Throwable {
        Session s=current();
        if(!s.continuous) throw new SourceFailure("Definitions require a continuous terminal");
        if(s.pendingGlobal!=null) throw new IllegalStateException("Another prompt global is being initialized");
        String name=identifier(s,nameAddress);
        if(s.platformFunctions.containsKey(name) || s.definitions.containsKey(name) || s.globals.containsKey(name))
            throw new SourceFailure("Prompt symbol already defined");
        if(s.globals.size()>=256) throw new SourceFailure("Too many globals in the terminal scope");
        if(rank<0 || rank>8) throw new SourceFailure("HolyC array rank exceeds eight dimensions");
        var layout=s.heap.allocation(signature);
        long type=layout.getAtIndex(LONG,0), extent=rank==0?0:1;
        var shape=new ArrayList<Long>();
        for(long i=1;i<=rank;i++) {
            long n=layout.getAtIndex(LONG,i);
            if(n<1 || n>65536 || extent>(1L<<24)/n)
                throw new SourceFailure("HolyC fixed array shape exceeds its dimension or element budget");
            shape.add(n);
            extent*=n;
        }
        var param=parameter(s,type);
        boolean record=param.name()!=null && param.depth()==0;
        if(width<1 || width>65536 || (!record && width!=1 && width!=2 && width!=4 && width!=8) ||
           width*Math.max(1,extent)>(64L<<20))
            throw new SourceFailure("HolyC global object exceeds its supported storage budget");
        var records=new LinkedHashMap<String,RecordType>();
        if(param.name()!=null) recordType(s,param,type,records);
        long address=DataHeap.calloc(width*Math.max(1,extent),s.durableHeap);
        if(address==0) throw new SourceFailure("HolyC global data exceeds the remaining guest heap");
        s.pendingGlobal=new Global(name,address,param,List.copyOf(shape),extent,width,
            f64!=0?AirWordClass.Type.F64:AirWordClass.Type.I64,records);
        return address;
    }

    /** Static storage belongs to the published function, not its temporary compiler.
     * Retire it on a parse error rather than publishing an orphaned allocation. */
    public static long allocateStatic(long cc,long bytes) {
        Session s=current();
        if(s.cc!=cc || !s.continuous || s.pendingGlobal!=null)
            throw new IllegalStateException("Unexpected static declaration context");
        if(bytes<=0 || bytes>(64L<<20)) throw new SourceFailure("Invalid HolyC static storage size");
        long address=DataHeap.calloc(bytes,s.durableHeap);
        if(address==0) throw new SourceFailure("Insufficient memory for HolyC static local");
        s.pendingStatics.add(address);
        return address;
    }

    /** Evaluate one scalar leaf with its destination type, exactly once. */
    public static long initBits(long cc,long floating) throws Throwable {
        Session s=current();
        if(s.cc!=cc) throw new IllegalStateException("Unexpected initializer context");
        long count=(long)s.count.invokeExact(cc);
        if((long)s.valid.invokeExact(cc,count)==0) throw new IllegalStateException("Invalid initializer CIR");
        var type=floating!=0?AirWordClass.Type.F64:AirWordClass.Type.I64;
        var initializer=compileBody(s,"$PromptInitializer",0,List.of(),List.of(),type,count,0).handle();
        return floating!=0 ? Double.doubleToRawLongBits((double)initializer.invokeExact())
                           : (long)initializer.invokeExact();
    }

    public static void installGlobal(long cc) {
        Session s=current();
        if(s.cc!=cc || s.pendingGlobal==null) throw new IllegalStateException("Missing prompt global initializer");
        var global=s.pendingGlobal;
        s.records.putAll(global.records());
        s.globals.put(global.name(),global);
        s.pendingGlobal=null;
    }

    // A module only references calls by ordinal. Keep original identifiers
    // in the HolyC symbol table and only map names at the classfile boundary.
    private static AirWordClass.Function jvmName(AirWordClass.Function fn,String name) {
        if(name.equals(fn.name())) return fn;
        return new AirWordClass.Function(name,fn.argc(),fn.variables(),fn.blocks(),fn.calls(),
            fn.result(),fn.arguments(),fn.locals(),fn.exceptions());
    }

    /** Only callees used in this body become typed imports. Holding every
     * session method handle here would grow retained class data quadratically. */
    private static MethodHandle emit(AirWordClass.Function body,List<Definition> targets) throws Throwable {
        var input=new ArrayList<AirWordClass.Function>();
        var imports=new ArrayList<Integer>();
        var handles=new ArrayList<MethodHandle>();
        if(!body.name().matches("[A-Za-z_$][A-Za-z0-9_$]*"))
            body=jvmName(body,"$HC$"+java.util.HexFormat.of().formatHex(body.name().getBytes(StandardCharsets.ISO_8859_1)));
        input.add(body);
        for(var definition:targets) {
            imports.add(input.size());
            // Imported names are private to this module. This also covers a
            // recursive call through a previously declared extern.
            String alias="$Import"+input.size();
            input.add(jvmName(definition.prototype(),alias.equals(body.name())?alias+"$":alias));
            handles.add(definition.handle());
        }
        // Keep even import-free commands hidden; a new class loader per
        // scalar expression would defeat the small-body fast path.
        var generated=LoopHost.emit("LivePrompt"+NEXT.getAndIncrement(),input,imports,handles,true);
        var parameters=new Class<?>[body.argc()];
        for(int i=0;i<parameters.length;i++)
            parameters[i]=body.arguments().get(i)==AirWordClass.Type.F64 ? double.class : long.class;
        return java.lang.invoke.MethodHandles.publicLookup().findStatic(generated.type(),body.name(),
            java.lang.invoke.MethodType.methodType(body.result()==AirWordClass.Type.F64 ? double.class : long.class,parameters));
    }

    /** Convert the already typed variadic call site to HolyC's trailing
     * argc,argv ABI. Keep the pack alive across nested calls and release it
     * even if the body throws. Floating extras already carry their raw bits. */
    private static Object invokePack(DataHeap heap,MethodHandle body,Object[] fixed,long[] words) throws Throwable {
        long address=DataHeap.calloc(Math.max(1,words.length)*Long.BYTES,0);
        if(address==0) throw new OutOfMemoryError("HolyC variadic arguments");
        try {
            var storage=heap.allocation(address);
            for(int i=0;i<words.length;i++) storage.setAtIndex(LONG,i,words[i]);
            var args=java.util.Arrays.copyOf(fixed,fixed.length+2);
            args[fixed.length]=(long)words.length;
            args[fixed.length+1]=address;
            return body.invokeWithArguments(args);
        } finally {DataHeap.free(address);}
    }

    private static MethodHandle packedTarget(DataHeap heap,MethodHandle body,int fixed)
            throws ReflectiveOperationException {
        var adapter=MethodHandles.lookup().findStatic(PromptHost.class,"invokePack",
            MethodType.methodType(Object.class,DataHeap.class,MethodHandle.class,Object[].class,long[].class));
        var exposed=body.type().dropParameterTypes(fixed,fixed+2).appendParameterTypes(long[].class);
        return MethodHandles.insertArguments(adapter,0,heap,body).asCollector(0,Object[].class,fixed).asType(exposed);
    }

    public static void installFunction(long cc,long nameAddress,long floatTail,long forward) throws Throwable {
        Session s=current();
        if(s.cc!=cc) throw new IllegalStateException("Definition from another compiler context");
        functionSlot(nameAddress);
        String name=identifier(s,nameAddress);
        var signature=method(s.guest,"LoopSignature",long.class,2);
        var variable=method(s.guest,"LoopVariable",long.class,2);
        int nargs=Math.toIntExact((long)signature.invokeExact(cc,0L));
        boolean variadic=(long)signature.invokeExact(cc,7L)!=0;
        int hidden=variadic?2:0;
        if(variadic && (nargs>14 || forward!=0 || s.forwards.containsKey(name)))
            throw new SourceFailure("Invalid or forward-declared variadic signature");
        long nvars=(long)signature.invokeExact(cc,1L)+hidden;
        if(nvars<nargs+hidden || nvars>64) throw new SourceFailure("Invalid prompt function locals");
        var locals=new ArrayList<Long>();
        var types=new ArrayList<AirWordClass.Type>();
        long floatTag=(long)signature.invokeExact(cc,3L);
        for(long i=0;i<nvars;i++) {
            long id=(long)variable.invokeExact(cc,i);
            locals.add(id);
            types.add((-id & 15)==floatTag ? AirWordClass.Type.F64 : AirWordClass.Type.I64);
        }
        var result=(long)signature.invokeExact(cc,2L)!=0 ? AirWordClass.Type.F64 : AirWordClass.Type.I64;
        boolean voidReturn=(long)signature.invokeExact(cc,5L)!=0;
        var prototype=new AirWordClass.Function(name,nargs,0,List.of(),List.of(),result,types.subList(0,nargs),List.of());
        long returnClass=(long)signature.invokeExact(cc,6L);
        var returnType=voidReturn?new Parameter((long)s.typeInfo.invokeExact(0L,17L),null,0):parameter(s,returnClass);
        var parameters=new ArrayList<Parameter>();
        var newRecords=new LinkedHashMap<String,RecordType>();
        var defaults=new LinkedHashMap<Integer,Long>();
        for(int i=0;i<nargs;i++) {
            long cls=(long)signature.invokeExact(cc,16L+i);
            var param=parameter(s,cls);
            if(param.depth()!=0) recordType(s,param,cls,newRecords);
            parameters.add(param);
            if((long)signature.invokeExact(cc,32L+i)!=0)
                defaults.put(i,(long)signature.invokeExact(cc,48L+i));
        }
        if(returnType.depth()!=0) recordType(s,returnType,returnClass,newRecords);
        var prior=s.forwards.get(name);
        if(prior!=null) {
            var declaration=s.functions.get(prior.slot());
            if(forward!=0 || !declaration.parameters().equals(parameters) || !declaration.returnType().equals(returnType))
                throw new SourceFailure("Mismatched or duplicate HolyC extern "+name);
            declaration.defaults().forEach(defaults::putIfAbsent);
        }
        MethodHandle handle;
        long token;
        if(forward!=0) {
            // Callers compiled before the definition retain this exact,
            // typed call site and capability. Never silently call a stub.
            var type=MethodType.methodType(result==AirWordClass.Type.F64?double.class:long.class,
                prototype.arguments().stream().map(t->t==AirWordClass.Type.F64?double.class:long.class).toArray(Class<?>[]::new));
            var missing=MethodHandles.throwException(type.returnType(),SourceFailure.class)
                .bindTo(new SourceFailure("Undefined HolyC extern "+name));
            var site=new java.lang.invoke.VolatileCallSite(MethodHandles.dropArguments(missing,0,type.parameterList()));
            handle=site.dynamicInvoker();
            token=publishCode(s,prototype,handle);
            s.forwards.put(name,new Forward(s.functions.size(),site));
        } else {
            long count=(long)s.count.invokeExact(cc);
            if((long)s.valid.invokeExact(cc,count)==0) throw new IllegalStateException("Invalid function CIR context");
            int frame=Math.toIntExact((long)signature.invokeExact(cc,4L));
            if(floatTail!=0 && (!voidReturn || result!=AirWordClass.Type.I64))
                throw new IllegalStateException("Non-void function with a U0 fallthrough");
            var body=compileBody(s,name,nargs+hidden,locals,types,floatTail!=0?AirWordClass.Type.F64:result,count,frame);
            handle=body.handle();
            if(floatTail!=0) {
                // The final expression executes once as a real double. Both the
                // direct import and the published code token still expose U0's
                // word carrier, including negative zero and NaN payload bits.
                var bits=MethodHandles.publicLookup().findStatic(Double.class,"doubleToRawLongBits",
                    MethodType.methodType(long.class,double.class));
                handle=MethodHandles.filterReturnValue(handle,bits);
            }
            if(variadic) {
                // A code capability is for the lowered ABI, not a Java array.
                var abi=new AirWordClass.Function(name,nargs+hidden,0,List.of(),List.of(),result,
                                                  types.subList(0,nargs+hidden),List.of());
                var target=packedTarget(s.heap,handle,nargs);
                token=publishCode(s,abi,handle);
                s.variadicTargets.put(name,target);
                handle=target.asCollector(long[].class,0);
            } else if(prior==null) token=publishCode(s,prototype,handle);
            else {
                token=s.functions.get(prior.slot()).token();
                prior.site().setTarget(handle);
                s.forwards.remove(name);
            }
        }
        s.records.putAll(newRecords);
        var binding=new Definition(prototype,handle,returnType,List.copyOf(parameters),Map.copyOf(defaults),token);
        s.definitions.put(name,binding);
        if(prior==null) s.functions.add(binding);
        else s.functions.set(prior.slot(),binding);
        s.pendingStatics.clear();
    }

    /** UserTaskCont still owns the queue insertion/removal and repeat decision.
     * The scalar compiler uses an independent guest heap for each context. */
    public static long newContext(long buffer,long flags,long filename) throws Throwable {
        Session s=current();
        if(s.cc!=0 || s.compilerScope!=null || buffer!=0 || filename!=0)
            throw new IllegalStateException("Unexpected prompt compiler context");
        s.compilerHeap=s.heap.registerHeap();
        s.sourceBytes=s.sourceTextBytes=s.sourceFiles=0;
        try {
            s.compilerScope=s.heap.enter(s.compilerHeap);
            s.cc=LoopHost.initialize(s.lexer,s.guest,s.heap,new byte[0]);
            // Bind private scalar tables before the original try body calls Lex.
            method(s.guest,"LoopBind",void.class,1).invokeExact(s.cc);
            s.externalRecordNames=Set.copyOf(KernelTypes.bind(s.guest,s.heap,s.cc).keySet());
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
        for(long address:s.pendingStatics) DataHeap.free(address);
        s.pendingStatics.clear();
        s.sourceAttachments.clear();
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
        long label=(long)s.answer.invokeExact(12L);
        var title=s.heap.allocationTail(label);
        byte[] saved=cString(s,label);
        long titleSource=(long)s.answer.invokeExact(13L);
        try {
            return (long)method(s.guest,"PromptTryBody",long.class,1).invokeExact(cc);
        } catch(SourceFailure | LoopHost.TokenBudget rejected) {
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
        var entry=compileBody(s,symbol,0,List.of(),List.of(),result,count,0).handle();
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
                var session=new Session(data,guest,lexer,program,platform,bitmap,heap,continuous,terminal,environment.registry());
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
                    method(guest,"LoopBind",void.class,1).invokeExact(session.cc);
                    bindDefinitions(session);
                    session.active.invokeExact(session.cc,1L);
                    LoopHost.Lex(session.cc);
                    long result=(long)method(guest,"ExeCmdLine",long.class,1).invokeExact(session.cc);
                    if(session.compiled!=1 || session.pending!=null || session.reads<2)
                        throw new IllegalStateException("Expected one compiled and retired prompt command");
                    return new SessionResult(1,0,session.answer(result),0);
                } finally {
                    session.release();
                    if(session.compilerScope!=null) retireCompiler(session);
                    retireApplications(session);
                    for(var publication:session.code.reversed()) publication.close();
                    ACTIVE.remove();
                    LoopHost.clearCompiler();
                }
            } finally { data.retireHeap(heap); }
        }
    }
}
