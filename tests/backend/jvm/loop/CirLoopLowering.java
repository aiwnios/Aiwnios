package aiwnios.runtime;

import air.runtime.AirWordClass;
import air.runtime.AirWordClass.Type;
import java.lang.invoke.MethodHandle;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.BitSet;
import java.util.HashMap;
import java.util.List;

import static air.runtime.AirWordClass.Op.*;
import static air.runtime.AirWordClass.Type.*;

final class CirLoopLowering {
    static final int ANY_BUILTIN=24, EXCEPTION_END=26;
    private static final java.lang.constant.ClassDesc EXCEPTION=GuestExceptions.Thrown.class.describeConstable().orElseThrow();
    private static final AirWordClass.Op[] OPS={
        IMM,NEG,BNOT,ZERO,ADD,SUB,MUL,SDIV,SMOD,AND,OR,XOR,SHL,SAR,EQ,NE,SLT,SLE,SGT,SGE
    };
    private record Pending(List<AirWordClass.Value> code, AirWordClass.Exit exit, int value, long label) {}
    // CIR's raw_type nibble matches Src/KernelA.HH. Narrow values use
    // Java long for computation; memory and variable boundaries have a width.
    private static final int WORD=7, PTR=9;
    private static int width(int raw) {
        return raw>=1 && raw<=6 ? 1<<((raw-1)/2) : 8;
    }
    private static boolean unsigned(int raw) {
        return (raw>=2 && raw<=8 && (raw&1)==0) || raw==PTR;
    }
    private static int localRaw(long id) { return (int)(-id&15); }
    private record Operand(int value,int var,int symbol,int memory,Type type,int raw,int baseRaw) {
        Operand(int value,int var,int symbol) {this(value,var,symbol,0,I64,WORD,WORD);}
        Operand(int value,Type type,int raw) {this(value,-1,-1,0,type,raw,raw);}
        Operand(int value,int var,int symbol,int memory,Type type,int raw) {
            this(value,var,symbol,memory,type,raw,raw);
        }
    }
    private static int narrow(ArrayList<AirWordClass.Value> out,int v,int raw) {
        int bytes=width(raw);
        return bytes==8 ? v : add(out,unsigned(raw)?ZEXT:SEXT,v,0,bytes);
    }
    private static AirWordClass.Op integerOp(AirWordClass.Op op,int left,int right) {
        if(op==SAR && unsigned(left)) return SHR;
        if(!unsigned(left) && !unsigned(right)) return op;
        return switch(op) {
        case SDIV -> UDIV; case SMOD -> UMOD;
        case SLT -> ULT; case SLE -> ULE; case SGT -> UGT; case SGE -> UGE;
        default -> op;
        };
    }
    private static int add(ArrayList<AirWordClass.Value> out, AirWordClass.Op op,int a,int b,long imm) {
        int i=out.size();
        out.add(new AirWordClass.Value(op,a,b,imm));
        return i;
    }
    private static int load(ArrayList<AirWordClass.Value> out,Operand v) {
        if(v.symbol()>=0) throw new UnsupportedOperationException("Function value outside a direct call");
        if(v.memory()!=0) return add(out,v.type()==F64?FLOAD:LOAD,v.value(),0,
            v.memory() | (v.type()==I64 && v.memory()<8 && !unsigned(v.raw()) ? 16 : 0));
        if(v.var()<0) return v.value();
        int word=add(out,VGET,0,0,v.var());
        return v.raw()==v.baseRaw() ? word : narrow(out,word,v.raw());
    }
    private static void store(ArrayList<AirWordClass.Value> out,Operand target,int value) {
        if(target.memory()!=0) {
            add(out,target.type()==F64?FSTORE:STORE,target.value(),value,target.memory());
        } else {
            if(width(target.raw())<width(target.baseRaw())) {
                // A shrinking HolyC lvalue view modifies only its low bytes.
                long low=(1L<<(8*width(target.raw())))-1;
                int old=add(out,VGET,0,0,target.var());
                int keep=add(out,AND,old,add(out,IMM,0,0,~low),0);
                value=add(out,OR,keep,add(out,AND,value,add(out,IMM,0,0,low),0),0);
            }
            add(out,VSET,narrow(out,value,target.baseRaw()),0,target.var());
        }
    }

    private static int convert(ArrayList<AirWordClass.Value> out, int v, Type from, int sourceRaw, Type to, int destRaw) {
        if(from==to) return v;
        var op=to==F64?(unsigned(sourceRaw)?U2F:I2F):(unsigned(destRaw)?F2U:F2I);
        return add(out,op,v,0,0);
    }
    private static AirWordClass.Op floatOp(AirWordClass.Op op) {
        return switch(op) {
        case ADD -> FADD; case SUB -> FSUB; case MUL -> FMUL; case SDIV -> FDIV;
        case EQ -> FEQ; case NE -> FNE; case SLT -> FLT; case SLE -> FLE;
        case SGT -> FGT; case SGE -> FGE;
        default -> throw new UnsupportedOperationException("Unsupported F64 CIR operator: "+op);
        };
    }

    static AirWordClass.Function lower(String name,int argc,List<Long> variables,
                                       long cc,long count,MethodHandle opCode,MethodHandle node,
                                       MethodHandle control,MethodHandle detail)
            throws Throwable {
        return lower(name,argc,variables,java.util.Collections.nCopies(variables.size(),I64),
                     I64,cc,count,opCode,node,control,detail,false,0);
    }

    static AirWordClass.Function lower(String name,int argc,List<Long> variables,List<Type> types,Type returnType,
                                       long cc,long count,MethodHandle opCode,MethodHandle node,
                                       MethodHandle control,MethodHandle detail,int frameBytes)
            throws Throwable {
        return lower(name,argc,variables,types,returnType,cc,count,opCode,node,control,detail,true,frameBytes);
    }

    private static AirWordClass.Function lower(String name,int argc,List<Long> variables,List<Type> types,Type returnType,
                                               long cc,long count,MethodHandle opCode,MethodHandle node,
                                               MethodHandle control,MethodHandle detail,boolean typedAbi,int frameBytes)
            throws Throwable {
        if(frameBytes<0 || frameBytes>65536)
            throw new IllegalArgumentException("Invalid live HolyC frame size: "+frameBytes);
        var ops=new HashMap<Long,AirWordClass.Op>();
        for(int i=0;i<OPS.length;i++) ops.put((long)opCode.invokeExact((long)i),OPS[i]);
        // The legacy prompt adapter still publishes ()J and reports RT_I64.
        // Never silently truncate floating expressions passed through it.
        if(typedAbi) {
            ops.put((long)control.invokeExact(15L),FIMM);
            ops.put((long)control.invokeExact(16L),I2F);
            ops.put((long)control.invokeExact(17L),F2I);
        }
        long label=(long)control.invokeExact(0L), jump=(long)control.invokeExact(1L),
             branch=(long)control.invokeExact(2L), ret=(long)control.invokeExact(3L),
             base=(long)control.invokeExact(4L), set=(long)control.invokeExact(5L),
             deref=(long)control.invokeExact(6L), call=(long)control.invokeExact(7L),
             addressOf=(long)control.invokeExact(18L), cast=(long)control.invokeExact(19L);
        var compound=new HashMap<Long,AirWordClass.Op>();
        compound.put((long)control.invokeExact(8L),ADD);
        compound.put((long)control.invokeExact(9L),SUB);
        compound.put((long)control.invokeExact(10L),MUL);
        var update=new HashMap<Long,AirWordClass.Op>();
        update.put((long)control.invokeExact(11L),ADD);
        update.put((long)control.invokeExact(12L),ADD);
        update.put((long)control.invokeExact(13L),SUB);
        update.put((long)control.invokeExact(14L),SUB);
        long postInc=(long)control.invokeExact(12L), postDec=(long)control.invokeExact(14L);
        var labels=new HashMap<Long,Integer>();
        var handlers=new HashMap<Long,Long>();
        var excluded=new BitSet();
        int returnStart=-1;
        var expr=new ArrayDeque<Operand>();
        var pending=new ArrayList<Pending>();
        var values=new ArrayList<AirWordClass.Value>();
        var calls=new ArrayList<AirWordClass.Call>();
        // Copy user arguments into their mutable virtual variables.
        for(int i=0;i<argc;i++) {
            int arg=add(values,ARG,0,0,i);
            add(values,VSET,narrow(values,arg,localRaw(variables.get(i))),0,i);
        }
        for(long i=1;i<=count;i++) {
            long op=(long)node.invokeExact(cc,i,0L);
            long bits=(long)node.invokeExact(cc,i,1L);
            int raw=(int)(long)detail.invokeExact(cc,i,12L);
            if(op==label) {
                if(!values.isEmpty()) pending.add(new Pending(values,AirWordClass.Exit.JUMP,0,bits));
                if(labels.put(bits,pending.size())!=null) throw new IllegalArgumentException("duplicate CIR label");
                values=new ArrayList<>();
                expr.clear();
                long kind=(long)detail.invokeExact(cc,i,10L);
                if(kind==1) handlers.put(bits,(long)detail.invokeExact(cc,i,11L));
                if(kind==2) {
                    add(values,CALL,0,0,calls.size());
                    calls.add(new AirWordClass.Call(EXCEPTION_END,List.of()));
                }
                if(kind==3) {
                    if(returnStart>=0) throw new IllegalArgumentException("Unfinished HolyC return");
                    returnStart=pending.size();
                }
            } else if(op==jump || op==branch || op==ret) {
                int value=0;
                if(op!=jump) {
                    var item=expr.pop();
                    value=load(values,item);
                    if(op==branch && item.type()==F64)
                        value=add(values,FNE,value,add(values,FIMM,0,0,0),0);
                    if(op==ret) value=convert(values,value,item.type(),item.raw(),returnType,raw);
                }
                var exit=op==jump?AirWordClass.Exit.JUMP:op==branch?AirWordClass.Exit.JNZ:AirWordClass.Exit.RET;
                pending.add(new Pending(values,exit,value,bits));
                if(op==ret && returnStart>=0) {
                    excluded.set(returnStart,pending.size());
                    returnStart=-1;
                }
                values=new ArrayList<>();
                expr.clear();
            } else if(op==base) {
                long local=(long)detail.invokeExact(cc,i,3L);
                int var=variables.indexOf(local);
                if(local==0 && frameBytes>0 && bits>=-frameBytes && bits<0 &&
                   (long)detail.invokeExact(cc,i,9L)!=0) {
                    expr.push(new Operand(add(values,FRAME_ADDR,frameBytes,0,frameBytes+bits),-1,-1));
                } else {
                    if(local==0 || var<0 || (long)detail.invokeExact(cc,i,4L)==0)
                        throw new UnsupportedOperationException("Unsupported frame-backed CIR local: "+local+"/"+bits);
                    expr.push(new Operand(-1,var,-1,0,types.get(var),localRaw(local)));
                }
            } else if(op==addressOf) {
                var operand=expr.pop();
                if(operand.memory()!=0) {
                    expr.push(new Operand(operand.value(),-1,-1));
                } else if(operand.value()>=0 && values.get(operand.value()).op()==FRAME_ADDR) {
                    expr.push(operand);
                } else throw new UnsupportedOperationException("Unsupported address of a virtual local");
            } else if(op==deref) {
                int width=Math.toIntExact((long)detail.invokeExact(cc,i,7L));
                if(width==0) throw new UnsupportedOperationException("Unsupported CIR memory shape");
                var address=expr.pop();
                if(address.type()!=I64) throw new UnsupportedOperationException("Non-integer pointer");
                Type cell=(long)detail.invokeExact(cc,i,8L)!=0 ? F64 : I64;
                expr.push(new Operand(load(values,address),-1,-1,width,cell,raw));
            } else if(op==cast) {
                var operand=expr.pop();
                if(operand.symbol()>=0 || operand.type()==F64 || (long)detail.invokeExact(cc,i,13L)==0)
                    throw new UnsupportedOperationException("Only integer/pointer casts are bound");
                if(operand.var()>=0 && width(raw)>width(operand.baseRaw()))
                    throw new UnsupportedOperationException("Wider views of virtual locals require a native frame slot");
                if(operand.var()>=0 && width(raw)!=width(operand.baseRaw()) &&
                   java.nio.ByteOrder.nativeOrder()!=java.nio.ByteOrder.LITTLE_ENDIAN)
                    throw new UnsupportedOperationException("Narrow virtual-local casts require little-endian host layout");
                int memory=operand.memory()==0 ? 0 : width(raw);
                expr.push(new Operand(operand.value(),operand.var(),-1,memory,I64,raw,operand.baseRaw()));
            } else if(op==set || compound.containsKey(op)) {
                if(expr.size()!=2)
                    throw new UnsupportedOperationException("Only a complete assignment statement is bound");
                var source=expr.pop();
                int value=load(values,source);
                var target=expr.pop();
                int variable=target.var();
                if(variable<0 && target.memory()==0) throw new UnsupportedOperationException("CIR assignment needs a virtual variable");
                Type valueType=source.type();
                if(op!=set) {
                    var mathOp=compound.get(op);
                    int old=load(values,target);
                    if(target.type()==F64 || valueType==F64) {
                        mathOp=floatOp(mathOp);
                        old=convert(values,old,target.type(),target.raw(),F64,0);
                        value=convert(values,value,valueType,source.raw(),F64,0);
                        valueType=F64;
                    }
                    value=add(values,integerOp(mathOp,target.raw(),source.raw()),old,value,0);
                }
                value=convert(values,value,valueType,source.raw(),target.type(),target.raw());
                store(values,target,value);
                // The native terminal appends a RET to the top-level
                // assignment CIR. Ordinary statements still discard it.
                if(i<count && (long)node.invokeExact(cc,i+1,0L)==ret)
                    expr.push(new Operand(value,target.type(),target.raw()));
            } else if(update.containsKey(op)) {
                if(expr.size()!=1 || bits!=1)
                    throw new UnsupportedOperationException("Only a complete word increment/decrement is bound");
                var target=expr.pop();
                if(target.var()<0 && target.memory()==0)
                    throw new UnsupportedOperationException("CIR update needs an lvalue");
                int old=load(values,target);
                var mathOp=update.get(op);
                int one=target.type()==F64 ? add(values,FIMM,0,0,Double.doubleToRawLongBits(1.0))
                                           : add(values,IMM,0,0,1);
                int updated=add(values,target.type()==F64?floatOp(mathOp):mathOp,old,one,0);
                store(values,target,updated);
                if(i<count && (long)node.invokeExact(cc,i+1,0L)==ret)
                    expr.push(new Operand(op==postInc || op==postDec ? old : updated,target.type(),target.raw()));
            } else if(op==call) {
                int n=Math.toIntExact((long)detail.invokeExact(cc,i,6L));
                if(n<0 || n>16 || expr.size()<n+1)
                    throw new UnsupportedOperationException("Unsupported CIR call arity");
                Operand[] args=new Operand[n];
                for(int j=n-1;j>=0;j--) args[j]=expr.pop();
                int target=expr.pop().symbol();
                if(target<0) throw new UnsupportedOperationException("Only a bound direct call is supported");
                var inputs=new ArrayList<Integer>();
                for(Operand arg:args) inputs.add(load(values,arg));
                var resultType=(long)detail.invokeExact(cc,i,8L)!=0 ? F64 : I64;
                if(!typedAbi && resultType==F64)
                    throw new UnsupportedOperationException("The legacy prompt does not publish an F64 ABI");
                int result=add(values,CALL,0,0,calls.size());
                if(target<ANY_BUILTIN) expr.push(new Operand(result,resultType,raw));
                calls.add(new AirWordClass.Call(target,inputs));
            } else {
                AirWordClass.Op air=ops.get(op);
                if(air==null) throw new UnsupportedOperationException("Unsupported word CIR opcode: "+op);
                int a=0,b=0;
                Type resultType=I64;
                switch(air) {
                case IMM -> {
                    long meta=(long)detail.invokeExact(cc,i,6L);
                    if(meta==0x4B43414CL) { // HolyC KCAL: this is a bound function reference.
                        if(bits==0 || bits>24 || bits< -2) throw new IllegalArgumentException("Invalid function slot");
                        int target=bits>0 ? (int)bits-1 : ANY_BUILTIN-(int)bits-1;
                        expr.push(new Operand(-1,-1,target));
                        continue;
                    }
                }
                case FIMM -> resultType=F64;
                case I2F,F2I -> {
                    var v=expr.pop();
                    expr.push(new Operand(convert(values,load(values,v),v.type(),v.raw(),air==I2F?F64:I64,raw),
                                          air==I2F?F64:I64,raw));
                    continue;
                }
                case NEG,BNOT,ZERO -> {
                    var v=expr.pop();
                    a=load(values,v);
                    if(v.type()==F64) {
                        if(air==NEG) {air=FNEG; resultType=F64;}
                        else if(air==ZERO) {air=FEQ; b=add(values,FIMM,0,0,0);}
                        else throw new UnsupportedOperationException("Unsupported F64 unary operator");
                    }
                }
                default -> {
                    var r=expr.pop(); var l=expr.pop();
                    a=load(values,l); b=load(values,r);
                    if(CirWordLowering.relational(air) && relational(values.get(a).op()))
                        throw new UnsupportedOperationException("Chained HolyC comparisons need CIR chain lowering");
                    if(l.type()==F64 || r.type()==F64) {
                        air=floatOp(air);
                        a=convert(values,a,l.type(),l.raw(),F64,0);
                        b=convert(values,b,r.type(),r.raw(),F64,0);
                        if(air==FADD || air==FSUB || air==FMUL || air==FDIV) resultType=F64;
                    } else air=integerOp(air,l.raw(),r.raw());
                }
                }
                expr.push(new Operand(add(values,air,a,b,bits),resultType,raw));
            }
        }
        if(!values.isEmpty() || returnStart>=0) throw new UnsupportedOperationException("unterminated CIR block");
        var blocks=new ArrayList<AirWordClass.Block>();
        for(int i=0;i<pending.size();i++) {
            Pending p=pending.get(i);
            int target=0;
            if(p.exit()!=AirWordClass.Exit.RET) {
                Integer t=labels.get(p.label());
                if(t==null) throw new IllegalArgumentException("unknown CIR label");
                target=t;
            }
            blocks.add(new AirWordClass.Block(p.code(),p.exit(),p.value(),target,i+1));
        }
        var ranges=new ArrayList<AirWordClass.ExceptionRegion>();
        for(var e:handlers.entrySet()) {
            int begin=labels.get(e.getKey()), landing=labels.get(e.getValue());
            // Original HolyC executes SysUntry before the return expression,
            // so exceptions in it bypass this function's handlers, not callers'.
            for(int start=excluded.nextClearBit(begin);start<landing;) {
                int stop=excluded.nextSetBit(start);
                if(stop<0 || stop>landing) stop=landing;
                ranges.add(new AirWordClass.ExceptionRegion(start,stop,landing,EXCEPTION));
                start=excluded.nextClearBit(stop);
            }
        }
        verifyInitialized(blocks,variables.size(),ranges);
        return new AirWordClass.Function(name,argc,variables.size(),blocks,calls,
                                         returnType,types.subList(0,argc),types,ranges);
    }

    private static boolean relational(AirWordClass.Op op) {
        return CirWordLowering.relational(op) || op==FLT || op==FLE || op==FGT || op==FGE || op==ULT || op==ULE || op==UGT || op==UGE;
    }
    /** A local must have been set along every reachable path before its read.
     * AIR variables start at zero but an uninitialized HolyC local doesn't. */
    private static void verifyInitialized(List<AirWordClass.Block> blocks,int variables,
                                          List<AirWordClass.ExceptionRegion> ranges) {
        if(blocks.isEmpty()) throw new IllegalArgumentException("Empty CIR control flow");
        var in=new BitSet[blocks.size()];
        var work=new ArrayDeque<Integer>();
        in[0]=new BitSet(variables);
        work.push(0);
        while(!work.isEmpty()) {
            int id=work.pop();
            var out=(BitSet)in[id].clone();
            var block=blocks.get(id);
            // Only a call can throw the declared guest exception type. At
            // each call use locals assigned before the potentially taken edge.
            int landing=-1, span=Integer.MAX_VALUE;
            for(var r:ranges) if(r.first()<=id && id<r.end() && r.end()-r.first()<span) {
                landing=r.target();
                span=r.end()-r.first();
            }
            for(var v:block.code()) {
                if(v.op()==CALL && landing>=0) join(landing,out,in,work);
                if(v.op()==VSET) out.set(Math.toIntExact(v.imm()));
            }
            switch(block.exit()) {
            case RET -> {}
            case JUMP -> join(block.target(),out,in,work);
            case JZ,JNZ -> {
                join(block.target(),out,in,work);
                join(block.other(),out,in,work);
            }
            }
        }
        for(int i=0;i<blocks.size();i++) if(in[i]!=null) {
            var set=(BitSet)in[i].clone();
            for(var v:blocks.get(i).code()) {
                if(v.op()==VSET) set.set(Math.toIntExact(v.imm()));
                if(v.op()==VGET && !set.get(Math.toIntExact(v.imm())))
                    throw new UnsupportedOperationException("Read of potentially uninitialized HolyC local");
            }
        }
    }

    private static void join(int next,BitSet out,BitSet[] in,ArrayDeque<Integer> work) {
        if(next<0 || next>=in.length) throw new IllegalArgumentException("Reachable fallthrough without return");
        var updated=(BitSet)out.clone();
        if(in[next]!=null) updated.and(in[next]);
        if(!updated.equals(in[next])) {
            in[next]=updated;
            work.push(next);
        }
    }

}
