#!/usr/bin/env python3
"""Experimental LLVM IR -> AIR bridge for a stock whole-TinyCC build.

Uses Clang only up to LLVM IR. No unsupported LLVM function is silently
compiled by LLVM's native backend. --inventory can report partial coverage.
"""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import re
import subprocess as sp
import tempfile
from llvmlite import binding as llvm
from llvm_float import FLOAT_TYPES, SIZES, UNHANDLED, FloatLowering, constant as float_constant, is_f80, is_float

def normalize(s):
    # LLVM 23's printer can be read by llvmlite/LLVM 22 after these spelling
    # changes. The optimizer has already consumed memory() annotations.
    s=re.sub(r', target_mem: (?:none|read|write|readwrite)','',s)
    s=re.sub(r'\bf0x([0-9A-Fa-f]{20})\b',r'0xK\1',s)
    s=re.sub(r'(?m)^([ \t]*%[^\n]*?= [^\n]*?\bx86_fp80\b[^\n]*?)0\.000000e\+00',
             r'\g<1>0xK00000000000000000000',s)
    s=re.sub(r'(?m)^([ \t]*%[^\n]*?= fcmp [^\n]*?\bdouble\b[^\n]*?)\+inf',
             r'\g<1>0x7FF0000000000000',s)
    return s

def module(path, native=None):
    if native:
        from llvm_snapshot import snapshot
        return snapshot(native,path)
    m=llvm.parse_assembly(normalize(Path(path).read_text()))
    m.verify()
    return m

def fail(reason): raise NotImplementedError(reason)
class SlotLimit(NotImplementedError):
    pass
def width(t):
    s=str(t)
    if s in {"ptr","double"}: return 64
    if s=="float": return 32
    if re.fullmatch(r"i[0-9]+",s) and 1<=int(s[1:])<=64:return int(s[1:])
    fail("LLVM value type "+s)

class Lower:
    def __init__(self,m,fn,spill_slots=False):
        self.m=m; self.fn=fn
        self.td=m.target_layout if hasattr(m,"target_layout") else llvm.create_target_data(m.data_layout)
        self.types={x.name:x for x in m.struct_types}
        self.global_refs={x.name:x for x in m.global_variables}
        self.blocks=list(fn.blocks)
        self.where={i:b for b in self.blocks for i in b.instructions}
        self.block_refs={b:b for b in self.blocks}
        self.ir=[]; self.now=None
        self.v=0
        self.frame=0
        self.slots={}
        self.spill_slots=spill_slots
        self.local={}
        self.wide={}
        self.fp=FloatLowering(self)
        self.args=[]
        self.ids={}
        self.cx=[]
        self.callargs=[]
        self.calls=[]
        self.asm=[]
        self.switchmaps=[]
        self.nedge=0
        self.keys={b:f"llvm{k}" for k,b in enumerate(self.blocks)}
        self.ret=fn.global_value_type.get_function_return()
        if str(self.ret) in FLOAT_TYPES or any(is_float(a) and str(a.type)!="double"
                                               for a in fn.arguments):
            fail("unmodeled FP function-entry ABI")
        if str(self.ret)!="void": width(self.ret)
        fn_text=str(fn)
        decl=fn_text.splitlines()[0]
        self.cas_defs=({i for i in self.where if i.opcode=="cmpxchg"}
                       if hasattr(m,"target_layout") or "cmpxchg" in fn_text else set())
        self.variadic=fn.global_value_type.is_function_vararg
        self.va_input=object()
        if self.variadic and (
            not re.fullmatch(r"x86_64-[^-]+-linux-(?:gnu|musl)",m.triple)
            or len(list(fn.arguments))>5 or any(map(is_float,fn.arguments))
            or re.search(r"\b(?:fastcc|coldcc|swiftcc|tailcc|preserve_\w+cc|win64cc|cc \d+)\b",decl)
        ):
            fail("unsupported variadic callee ABI")
        if re.search(r"\b(?:sret|byval|inalloca|preallocated|nest|swiftself|swifterror)(?:\(|\s)",decl):
            fail("aggregate ABI attributes")

    def block(self,label):
        if self.now is not None and self.now[2] is None: fail("unterminated block")
        self.now=[label,[],None]
        self.ir.append(self.now)
        self.local={}
        self.wide={}
    def term(self,op,v=None,label=None):
        self.now[2]=(op,v,label)
    def emit(self,op,a=0,b=0,c=0,aux=0,imm=0,ty="u64"):
        k=self.v;self.v+=1
        self.now[1].append(f"{k} = {op} {ty} {a} {b} {c} {aux} {imm}")
        return k
    def imm(self,n):
        return self.emit("imm",imm=n & ((1<<64)-1))
    def slot(self,key):
        if key not in self.slots:
            if self.spill_slots:
                self.frame=(self.frame+15)&-8
                self.slots[key]=-self.frame
            else:self.slots[key]=len(self.slots)
        return self.slots[key]
    def slot_get(self,slot):
        if not self.spill_slots:return self.emit("vget",imm=slot)
        return self.emit("load",self.emit("frame_addr",imm=slot),aux=8)
    def slot_put(self,slot,value):
        if not self.spill_slots:return self.emit("vset",value,imm=slot)
        return self.emit("store",self.emit("frame_addr",imm=slot),value,aux=8)
    def f80_slots(self,x):
        return self.slot((x,0)),self.slot((x,1))
    def reserve_slots(self,x):
        return self.f80_slots(x) if x in self.cas_defs or is_f80(x) else (self.slot(x),)
    def f80_value(self,x):
        if x in self.local:return self.local[x]
        k=x.value_kind.name
        if k=="constant_fp":return tuple(map(self.imm,float_constant(x)))
        if k in {"undef_value","poison_value"}:return self.imm(0),self.imm(0)
        if k!="instruction":fail("unsupported extended operand "+k)
        return tuple(self.slot_get(s) for s in self.f80_slots(x))
    def norm(self,v,n):
        if n==64:return v
        if n not in (8,16,32):return self.emit("and",v,self.imm((1<<n)-1))
        return self.emit("zext",v,aux=n//8)
    def signed(self,v,n):
        if n==64:return v
        if n==1:return self.emit("neg",v)
        if n not in (8,16,32):
            shift=self.imm(64-n)
            return self.emit("sar",self.emit("shl",v,shift),shift)
        return self.emit("sext",v,aux=n//8)
    def symbol(self,name):
        if not re.fullmatch(r"[a-zA-Z0-9_.$]+",name):fail("unencodable symbol name")
        if name not in self.ids:self.ids[name]=len(self.ids)
        return self.emit("data_addr",aux=self.ids[name])
    def value(self,x):
        if x in self.local:return self.local[x]
        k=x.value_kind.name
        n=width(x.type)
        if k=="constant_int":return self.imm(int(x.get_constant_value()))
        if k=="constant_fp":return self.imm(float_constant(x))
        if k in {"constant_pointer_null","undef_value","poison_value"}:return self.imm(0)
        if k in {"function","global_variable"}:
            if k=="global_variable" and "thread_local" in str(x).split("global",1)[0]:
                fail("thread-local global address")
            return self.symbol(x.name)
        if k=="constant_expr":return self.constant_address(str(x).strip(),n)
        if k not in {"argument","instruction"}:fail("LLVM operand "+k)
        return self.slot_get(self.slot(x))
    def wide_value(self,x):
        if x in self.wide:return self.wide[x]
        if x.value_kind.name=="constant_int":
            p=int(x.get_constant_value())
            return self.imm(p),self.imm(p>>64)
        fail("i128 value escapes its block or needs unsupported ops")

    def key(self,t):
        x=str(t).strip()
        if x.startswith("%"):
            x=x.split(" = type ",1)[0][1:].strip('"')
            if x not in self.types:fail("unknown LLVM struct "+x)
            return self.types[x]
        return x
    def arr(self,t):
        if isinstance(t,str):
            m=re.fullmatch(r"\[(\d+) x (.+)\]",t)
            if m:return int(m[1]),self.key(m[2])
        return None
    def size(self,t):
        ar=self.arr(t)
        if ar:return ar[0]*self.size(ar[1])
        if not isinstance(t,str):return self.td.get_abi_size(t)
        if t=="ptr":return 8
        if t in SIZES:return SIZES[t]
        if re.fullmatch(r"i(?:1|8|16|32|64)",t):
            return max(1,int(t[1:])//8)
        fail("layout type "+t)
    def constant_address(self,text,n):
        convert=re.fullmatch(r"i(1|8|16|32|64) ptrtoint \((ptr .+) to i\1\)",text)
        if convert:
            return self.norm(self.constant_address(convert[2],64),n)
        direct=re.fullmatch(r"ptr @([a-zA-Z0-9_.$]+)",text)
        gep=re.fullmatch(r"ptr getelementptr(?: (?:inbounds|nuw|nusw))* "
                         r"\((.+?), ptr @([a-zA-Z0-9_.$]+)((?:, i(?:1|8|16|32|64) -?\d+)+)\)",text)
        if not (direct or gep):
            fail("unsupported LLVM constant expression: "+text[:120])
        name=direct[1] if direct else gep[2]
        if name not in self.global_refs:fail("unsupported constant GEP base")
        glob=self.global_refs[name]
        if re.search(r"\bthread_local\b",str(glob).split("global",1)[0]):
            fail("thread-local constant address")
        if direct:return self.symbol(name)
        t=self.key(gep[1])
        offset=0
        for j,(bits,index) in enumerate(re.findall(r", i(\d+) (-?\d+)",gep[3])):
            bits,index=int(bits),int(index)
            index=(index+(1<<(bits-1)))%(1<<bits)-(1<<(bits-1))
            if j:
                ar=self.arr(t)
                if ar:t=ar[1]
                elif not isinstance(t,str) and t.is_struct:
                    fields=list(t.elements)
                    if not 0<=index<len(fields):fail("constant GEP field out of range")
                    offset+=self.td.get_element_offset(t,index)
                    t=self.key(fields[index])
                    continue
                else:fail("unsupported constant GEP aggregate")
            offset+=self.size(t)*index
        base=self.symbol(name)
        return self.emit("add",base,self.imm(offset)) if offset else base
    def addr(self,base,elem,ix):
        t=self.key(elem)
        for j,o in enumerate(ix):
            if j:
                ar=self.arr(t)
                if ar: t=ar[1]
                elif not isinstance(t,str) and t.is_struct and o.value_kind.name=="constant_int":
                    field=int(o.get_constant_value())
                    base=self.emit("add",base,self.imm(self.td.get_element_offset(t,field)))
                    t=self.key(list(t.elements)[field])
                    continue
                else: fail("aggregate GEP "+str(t)[:80])
            scale=self.size(t)
            v=self.signed(self.value(o),width(o.type))
            if scale!=1:v=self.emit("mul",v,self.imm(scale))
            base=self.emit("add",base,v)
        return base
    def integer_intrinsic(self,i,name,argv):
        match=re.fullmatch(r"llvm\.(ctpop|cttz|bswap|abs|fshl|fshr)\.i(8|16|32|64)",name)
        if not match:return None
        op,n=match[1],int(match[2])
        argc={"ctpop":1,"cttz":2,"bswap":1,"abs":2,"fshl":3,"fshr":3}[op]
        if len(argv)!=argc or width(i.type)!=n:
            fail("malformed LLVM integer intrinsic")
        x=self.norm(self.value(argv[0]),n)
        em,c=self.emit,self.imm
        if op=="cttz":
            x=self.norm(em("sub",em("and",x,em("neg",x)),c(1)),n)
        if op in ("ctpop","cttz"):
            x=em("sub",x,em("and",em("shr",x,c(1)),c(0x5555555555555555)))
            x=em("add",em("and",x,c(0x3333333333333333)),
                   em("and",em("shr",x,c(2)),c(0x3333333333333333)))
            x=em("and",em("add",x,em("shr",x,c(4))),c(0x0F0F0F0F0F0F0F0F))
            return em("shr",em("mul",x,c(0x0101010101010101)),c(56))
        if op=="bswap":
            if n==8:fail("invalid bswap width")
            r=c(0)
            for byte in range(n//8):
                b=em("and",em("shr",x,c(8*byte)),c(255))
                r=em("or",r,em("shl",b,c(n-8*(byte+1))))
            return r
        if op=="abs":
            negative=em("icmp",self.signed(x,n),c(0),aux=2)
            return self.norm(em("select",negative,em("neg",x),x),n)
        y=self.norm(self.value(argv[1]),n)
        k=em("and",self.value(argv[2]),c(n-1))
        inv=em("and",em("neg",k),c(n-1))
        if op=="fshl":
            mixed=em("or",em("shl",x,k),em("shr",y,inv))
            full=x
        else:
            mixed=em("or",em("shl",x,inv),em("shr",y,k))
            full=y
        return self.norm(em("select",k,mixed,full),n)
    def instruction(self,i):
        op=i.opcode; o=list(i.operands)
        v=self.value
        w=lambda x:width(x.type)
        text=str(i)
        if op=="cmpxchg":
            n=w(o[1])
            if (n not in (8,16,32,64) or str(o[0].type)!="ptr" or
                str(o[1].type) not in {"ptr",f"i{n}"} or
                re.search(r'\b(?:volatile|syncscope)\b',text)):
                fail("unsupported LLVM compare-exchange type or scope")
            align=re.search(r",\s*align\s+(\d+)",text)
            if align and int(align[1])<n//8:
                fail("unaligned LLVM compare-exchange")
            # A strong system/seq_cst CAS is a valid implementation of a
            # weak or more relaxed LLVM CAS. Compare the truncated old value.
            expected=self.norm(v(o[1]),n)
            old=self.emit("atomic_cas",v(o[0]),expected,v(o[2]),aux=n//8)
            return old,self.emit("icmp",old,expected,aux=0)
        if op=="extractvalue" and o[0] in self.cas_defs:
            index=re.search(r",\s*([01])(?:\s*,\s*!|\s*$)",text)
            if not index:
                fail("unsupported compare-exchange result extraction")
            field=int(index[1])
            if o[0] in self.local:return self.local[o[0]][field]
            return self.slot_get(self.f80_slots(o[0])[field])
        fp=self.fp.instruction(i,v,self.f80_value)
        if fp is not UNHANDLED:return fp
        if op in {"add","sub","mul","and","or","xor","shl","lshr","ashr","udiv","sdiv","urem","srem"}:
            x,y=v(o[0]),v(o[1]); n=w(i)
            if op in {"ashr","sdiv","srem"}: x=self.signed(x,n)
            if op in {"sdiv","srem"}:y=self.signed(y,n)
            op={"lshr":"shr","ashr":"sar","urem":"umod","srem":"smod"}.get(op,op)
            if n in (8,16,32):
                return self.emit(op,x,y,ty=f"u{n}")
            return self.norm(self.emit(op,x,y),n)
        if op in {"trunc","zext","sext","ptrtoint","inttoptr","freeze","bitcast"}:
            x=v(o[0]); n=w(i)
            if op=="sext":x=self.signed(x,w(o[0]))
            return self.norm(x,n)
        if op=="icmp":
            cc=re.search(r"\bicmp(?:\s+samesign)?\s+(\w+)",text)[1]
            k={"eq":0,"ne":1,"slt":2,"sle":3,"sgt":4,"sge":5,"ult":6,"ule":7,"ugt":8,"uge":9}[cc]
            if str(o[0].type)=="i128":
                if k not in (0,1):fail("ordered i128 comparison")
                al,ah=self.wide_value(o[0]); bl,bh=self.wide_value(o[1])
                lo=self.emit("icmp",al,bl,aux=k)
                hi=self.emit("icmp",ah,bh,aux=k)
                return self.emit("and" if k==0 else "or",lo,hi)
            x,y=v(o[0]),v(o[1])
            if 2<=k<=5:x,y=self.signed(x,w(o[0])),self.signed(y,w(o[1]))
            return self.emit("icmp",x,y,aux=k)
        if op=="select":
            w(i);return self.emit("select",v(o[0]),v(o[1]),v(o[2]))
        if op=="getelementptr":
            m=re.search(r"getelementptr\s+(?:(?:inbounds|nuw|nusw)\s+)*(.+?), ptr\s",text)
            if not m:fail("unhandled GEP syntax")
            return self.addr(v(o[0]),m[1],o[1:])
        if op=="alloca":
            m=re.search(r"\balloca\s+(.*?)(?:,\s+i[0-9]+\s+\d+)?(?:,\s+align\s+(\d+))?\s*$",text.split(", !",1)[0])
            if not m or o[0].value_kind.name!="constant_int":fail("dynamic alloca")
            align=int(m[2] or 1)
            if align>16:fail("overaligned stack storage")
            self.frame=(self.frame+self.size(self.key(m[1]))*int(o[0].get_constant_value())+align-1)&-align
            return self.emit("frame_addr",imm=-self.frame)
        if op in {"load","store"}:
            if re.search(r"\b(?:load|store) atomic\b",text):fail("atomic LLVM memory instruction")
            x=i if op=="load" else o[0]
            if str(x.type)=="i128":
                if "volatile" in text:fail("volatile i128 load/store")
                addr=v(o[0] if op=="load" else o[1]); hi=self.emit("add",addr,self.imm(8))
                if op=="load":
                    self.wide[i]=(self.emit("load",addr,aux=8),self.emit("load",hi,aux=8))
                else:
                    l,h=self.wide_value(o[0]);self.emit("store",addr,l,aux=8);self.emit("store",hi,h,aux=8)
                return None
            n=w(x)
            if n not in (1,8,16,32,64):fail("nonstandard integer memory width")
            size=max(1,n//8)
            if op=="load":return self.norm(self.emit("load",v(o[0]),aux=size),n) if n==1 else self.emit("load",v(o[0]),aux=size)
            self.emit("store",v(o[1]),v(o[0]),aux=size);return None
        if op=="call":
            dest=o[-1]; name=dest.name
            if dest.value_kind.name=="inline_asm":fail("inline assembly constraints")
            argv=o[:-1]
            if name in {"setjmp","_setjmp","sigsetjmp","__sigsetjmp"}:
                # AIR emits a genuine non-tail machine call. Its x64 allocator
                # spills values live across calls; libc owns the jump buffer.
                named=2 if name in {"sigsetjmp","__sigsetjmp"} else 1
                if (not re.fullmatch(r"x86_64-[^-]+-linux-(?:gnu|musl)",self.m.triple)
                    or str(i.type)!="i32" or len(argv)!=named
                    or [str(a.type) for a in argv]!=["ptr"]+(["i32"] if named==2 else [])):
                    fail("unsupported setjmp ABI")
            elif "returns_twice" in text:
                fail("unknown returns-twice ABI")
            if name.startswith(("llvm.lifetime.","llvm.dbg.")):return None
            if name=="llvm.assume":return None
            if re.fullmatch(r"llvm\.load\.relative\.i(?:8|16|32|64)",name):
                base=v(argv[0])
                addr=self.emit("add",base,self.signed(v(argv[1]),w(argv[1])))
                rel=self.emit("load",addr,aux=4)
                return self.emit("add",base,self.signed(rel,32))
            compare=re.fullmatch(r"llvm\.([us])cmp\.i\d+\.i\d+",name)
            if compare:
                prepare=self.signed if compare[1]=="s" else self.norm
                a,b=(prepare(v(arg),w(arg)) for arg in argv)
                lo=self.emit("icmp",a,b,aux=2 if compare[1]=="s" else 6)
                hi=self.emit("icmp",a,b,aux=4 if compare[1]=="s" else 8)
                return self.norm(self.emit("sub",hi,lo),w(i))
            if re.fullmatch(r"llvm\.usub\.sat\.i(?:8|16|32|64)",name):
                n=w(i)
                a,b=(self.norm(v(arg),n) for arg in argv)
                less=self.emit("icmp",a,b,aux=6)
                return self.norm(self.emit("select",less,self.imm(0),self.emit("sub",a,b)),n)
            integer=self.integer_intrinsic(i,name,argv)
            if integer is not None:return integer
            if name in {"llvm.va_start","llvm.va_start.p0","llvm.va_copy","llvm.va_copy.p0",
                        "llvm.va_end","llvm.va_end.p0"}:
                opname=name.split(".")[1]
                if not re.fullmatch(r"x86_64-[^-]+-linux-(?:gnu|musl)",self.m.triple):
                    fail("va_list requires x86-64 Linux SysV")
                if opname=="va_end":return None
                dst=v(argv[0])
                if opname=="va_start":
                    if not self.variadic:fail("va_start outside variadic function")
                    src=self.slot_get(self.slot(self.va_input))
                else:src=v(argv[1])
                # Read the complete va_list first, before touching the destination.
                words=[]
                for off in (0,8,16):
                    base=self.emit("add",src,self.imm(off)) if off else src
                    words.append(self.emit("load",base,aux=8))
                for off,word in zip((0,8,16),words):
                    base=self.emit("add",dst,self.imm(off)) if off else dst
                    self.emit("store",base,word,aux=8)
                return None
            minmax=re.fullmatch(r"llvm\.([su])(min|max)\.i(1|8|16|32|64)",name)
            if minmax:
                sign,kind,bits=minmax.groups()
                n=int(bits)
                if len(argv)!=2 or w(i)!=n or any(w(arg)!=n for arg in argv):
                    fail("malformed LLVM integer min/max")
                a,b=(self.norm(v(arg),n) for arg in argv)
                x,y=(self.signed(a,n),self.signed(b,n)) if sign=="s" else (a,b)
                cc={("s","min"):2,("s","max"):4,("u","min"):6,("u","max"):8}
                cmp=self.emit("icmp",x,y,aux=cc[(sign,kind)])
                return self.emit("select",cmp,a,b)
            if name.startswith(("llvm.memcpy.","llvm.memmove.","llvm.memset.")):
                if argv[-1].value_kind.name!="constant_int" or int(argv[-1].get_constant_value()):
                    fail("volatile LLVM memory intrinsic")
                callee=self.symbol(name.split(".")[1]); argv=argv[:3]
            elif name.startswith("llvm."):fail("LLVM intrinsic "+name)
            else:callee=v(dest)
            if re.search(r"\b(?:sret|byval|inalloca|preallocated|musttail)\b",text):
                fail("call aggregate or musttail ABI")
            first=len(self.callargs)
            for x in argv:self.callargs.append(v(x))
            vararg=int(bool(re.search(r"\(.*\.\.\.\).*[@%]",text.split(" call ",1)[-1])))
            k=len(self.calls);self.calls.append((first,len(argv),vararg))
            r=self.emit("call",callee,aux=k)
            return None if str(i.type)=="void" else self.norm(r,w(i))
        fail("LLVM opcode "+op)

    def transfer(self,prev,dest):
        dest=self.block_refs[dest]
        # Phi operands are read in parallel on predecessor edges.
        pairs=[]
        for i in dest.instructions:
            if i.opcode!="phi":break
            pred=list(i.incoming_blocks).index(prev)
            src=list(i.operands)[pred]
            vals=self.f80_value(src) if is_f80(i) else (self.value(src),)
            pairs.extend(zip(self.reserve_slots(i),vals))
        for slot,v in pairs:self.slot_put(slot,v)
        self.term("jmp",label=self.keys[dest])

    def control(self,b,i):
        o=list(i.operands)
        if i.opcode=="ret":
            self.term("ret",self.value(o[0]) if o else self.imm(0))
        elif i.opcode=="unreachable": self.term("trap")
        elif i.opcode=="br":
            if len(o)==1:self.transfer(b,o[0])
            else:
                # ValueRef lists false target first, then true.
                f,fl=o[1],f"edge{self.nedge}f"
                t,tl=o[2],f"edge{self.nedge}t"
                self.nedge+=1
                self.term("jnz",self.value(o[0]),tl)
                self.block(fl);self.transfer(b,f)
                self.block(tl);self.transfer(b,t)
        elif i.opcode=="switch":
            # LLVM's operand iterator exposes case blocks but omits their
            # constant keys (GetSwitchCases has a distinct representation).
            keys=re.findall(r"(?m)^\s+i\d+ (-?\d+|true|false), label ",str(i))
            if len(keys)!=len(o)-2: fail("unrecognized LLVM switch case spelling")
            # Keep the switch intact so AIR can pick the dispatch strategy.
            # Outgoing edges still run LLVM's parallel phi copies.
            edges = {}
            for dest in o[1:]:
                if dest not in edges: edges[dest] = f"edge{self.nedge}s{len(edges)}"
            self.nedge += 1
            bits = width(o[0].type)
            cases = []
            for key, dest in zip(keys, o[2:]):
                number = 1 if key=="true" else 0 if key=="false" else int(key)
                number &= (1 << bits) - 1
                if dest != o[1]: cases.append((number,edges[dest]))
            cases.sort(key=lambda c: c[0] ^ (1 << 63))
            sw = len(self.switchmaps)
            self.switchmaps.append((cases,edges[o[1]]))
            self.term("switch",self.norm(self.value(o[0]),bits),sw)
            for dest, edge in edges.items():
                self.block(edge)
                self.transfer(b,dest)
        else:fail("LLVM terminator "+i.opcode)

    def vector_memory_group(self,group):
        """Fuse contiguous single-use LLVM vector loads, a bitop, and a store."""
        left,right,compute,store=group
        modes={"and":0,"or":1,"xor":2}
        if right.opcode!="load" or compute.opcode not in modes or store.opcode!="store":
            return False
        ty=str(left.type)
        if ty not in {"<16 x i8>","<8 x i16>","<4 x i32>","<2 x i64>"} or str(right.type)!=ty:
            return False
        if any(re.search(r"\b(?:load|store)\s+(?:atomic|volatile)\b",str(i))
               for i in (left,right,store)):
            return False
        lop=list(left.operands)[0]
        rop=list(right.operands)[0]
        val,dst=list(store.operands)
        if set(compute.operands)!={left,right} or val!=compute or any(
                str(p.type)!="ptr" for p in (lop,rop,dst)):
            return False
        if not hasattr(self,"vector_uses"):
            self.vector_uses={}
            for inst in self.where:
                for o in inst.operands:
                    if o.value_kind.name=="instruction":
                        self.vector_uses[o]=self.vector_uses.get(o,0)+1
        if any(self.vector_uses.get(i)!=1 for i in (left,right,compute)):
            return False
        self.emit("v128_bin_mem",self.value(dst),self.value(lop),self.value(rop),
                  aux=modes[compute.opcode])
        return True

    def finish(self):
        # Only export SSA values actually referenced from another AIR block.
        for b in self.blocks:
            for i in b.instructions:
                for o in i.operands:
                    if o.value_kind.name=="instruction" and (self.where[o]!=b or i.opcode=="phi"):
                        self.reserve_slots(o)
        self.block("args")
        for a in self.fn.arguments:
            n=width(a.type);self.args.append(a)
            if str(a.type)=="double":
                x=self.emit("bitcast_f2i",self.emit("arg",imm=len(self.args)-1,ty="f64"))
            else:x=self.norm(self.emit("arg",imm=len(self.args)-1),n)
            self.slot_put(self.slot(a),x)
        if self.variadic:
            x=self.emit("arg",imm=len(self.args))
            self.args.append(self.va_input)
            self.slot_put(self.slot(self.va_input),x)
        self.term("next")
        for b in self.blocks:
            self.block(self.keys[b])
            instructions=list(b.instructions)
            skip=0
            limit=len(instructions)-1
            for j in range(limit):
                if skip:
                    skip-=1
                    continue
                i=instructions[j]
                if i.opcode=="phi":self.reserve_slots(i);continue
                if i.opcode=="load" and j+3<limit and self.vector_memory_group(instructions[j:j+4]):
                    skip=3
                    continue
                idx=self.instruction(i)
                if idx is not None:
                    self.local[i]=idx
                    if (i in self.cas_defs or is_f80(i)) and (i,0) in self.slots:
                        for slot,half in zip(self.f80_slots(i),idx):
                            self.slot_put(slot,half)
                    elif i in self.slots:self.slot_put(self.slots[i],idx)
            self.control(b,instructions[-1])
        if not self.spill_slots and len(self.slots)>64:
            raise SlotLimit(f"AIR text slot limit ({len(self.slots)}>64)")
        if len(self.ir)>4096:fail(f"AIR text block limit ({len(self.ir)}>4096)")
        blocks={name:k for k,(name,_,_) in enumerate(self.ir)}
        sig=["f64" if str(a.type)=="double" else "u64" for a in self.fn.arguments]
        if self.variadic:sig.append("u64")
        lines=["air 3"," ".join(["fn","translated","u64",*sig]),
               f"frame {self.frame} 0 0",
               *["slot u64" for _ in self.slots if not self.spill_slots]]
        lines.extend(f"callarg {i} 0" for i in self.callargs)
        lines.extend(f"call {i} {n} 0 {va} 0 0 0 -1 0 0" for i,n,va in self.calls)
        first = 0
        for cases, default in self.switchmaps:
            lines.extend(f"switchcase {key} {blocks[label]}" for key, label in cases)
            lines.append(f"switchmap {first} {len(cases)} {blocks[default]}")
            first += len(cases)
        for k,(_,vs,(op,v,label)) in enumerate(self.ir):
            lines.append(f"block {k}");lines.extend(vs)
            tail = f" {label}" if op == "switch" else f" {blocks[label]}" if label else ""
            lines.append(op+(f" {v}" if v is not None else "")+tail)
        return "\n".join(lines)+"\n",dict((i,s) for s,i in self.ids.items())

def variadic_entry(name,nargs):
    """SysV GP/XMM register save area and initial va_list for an AIR body."""
    regs=("%rdi","%rsi","%rdx","%rcx","%r8","%r9")
    # 176 register-save bytes + 24 va_list bytes + padding for call alignment.
    lines=["subq $216, %rsp"]
    lines.extend(f"movq {reg}, {8*j}(%rsp)" for j,reg in enumerate(regs))
    lines.extend(f"movups %xmm{j}, {48+16*j}(%rsp)" for j in range(8))
    lines.extend([f"movl ${8*nargs}, 176(%rsp)", "movl $48, 180(%rsp)",
                  "leaq 224(%rsp), %rax", "movq %rax, 184(%rsp)",
                  "movq %rsp, 192(%rsp)", f"leaq 176(%rsp), {regs[nargs]}",
                  f"call .Lair_va_body_{name}", "addq $216, %rsp", "ret",
                  f".Lair_va_body_{name}:"])
    return lines

def to_asm(name,linkage,raw,fixups,symbols,local_symbols,variadic_nargs=None):
    lines=[".text",".p2align 4",
           (".local " if linkage in {"internal","private"} else ".weak " if linkage=="weak_any" else ".globl ")+name,
           f".type {name}, @function",f"{name}:"]
    if variadic_nargs is not None:
        lines.extend(variadic_entry(name,variadic_nargs))
    j=0
    def chunk(data):
        for i in range(0,len(data),16):
            lines.append(".byte "+",".join(str(x) for x in data[i:i+16]))
    for kind,site,num,offset,count in fixups:
        if kind!="x64-data":fail("unexpected relocation "+kind)
        site,num,offset=map(int,(site,num,offset))
        symbol=symbols[num]
        if symbol in local_symbols:
            chunk(raw[j:site])
            lines.append(f".long {symbol} + ({offset}) - . - 4")
        else:
            # AIR emits lea disp32(%rip), reg. External addresses need a GOT
            # lookup in ELF PIC/PIE, so keep the register encoding and use mov.
            if (offset or site<j+3 or raw[site-2]!=0x8d
                or raw[site-3]&0xf8!=0x48 or raw[site-1]&0xc7!=0x05):
                fail("unsupported external address relocation encoding")
            chunk(raw[j:site-2]+b'\x8b'+raw[site-1:site])
            lines.append(f".long {symbol}@GOTPCREL - 4")
        j=site+4
    chunk(raw[j:])
    lines.append(f".size {name}, .-{name}")
    return "\n".join(lines)+"\n"

def main():
    q=argparse.ArgumentParser(description=__doc__)
    q.add_argument("input",type=Path);q.add_argument("output",nargs="?",type=Path)
    q.add_argument("--inventory",action="store_true");q.add_argument("--function")
    q.add_argument("--airc",default=os.getenv("AIRC","airc"))
    q.add_argument("--llvm-snapshot",default=os.getenv("LLVM_SNAPSHOT"))
    a=q.parse_args()
    m=module(a.input,a.llvm_snapshot)
    local_symbols={x.name for x in (*m.functions,*m.global_variables)
                   if x.linkage.name in {"internal","private"}}
    errors={}; results=[]
    for f in m.functions:
        if f.is_declaration or a.function and f.name!=a.function:continue
        try:
            try:air,symbols=Lower(m,f).finish()
            except SlotLimit:air,symbols=Lower(m,f,spill_slots=True).finish()
            with tempfile.TemporaryDirectory() as td:
                p=Path(td); src=p/"in.air";bin=p/"out.bin";rel=p/"out.rel"
                src.write_text(air)
                c=sp.run([a.airc,"emit-reloc","x64-sysv",src,bin,rel],capture_output=True,text=True)
                if c.returncode: fail("AIR rejected: "+c.stderr.strip().split(": ")[-1])
                va=len(list(f.arguments)) if f.global_value_type.is_function_vararg else None
                asm=to_asm(f.name,f.linkage.name,bin.read_bytes(),
                           [l.split() for l in rel.read_text().splitlines()[1:]],
                           symbols,local_symbols,va)
            results.append((f.name,asm))
        except (NotImplementedError,ValueError,KeyError,IndexError,AttributeError) as e:
            errors[f.name]=str(e)
    print(json.dumps({"input":str(a.input),"emitted":[x[0] for x in results],"unsupported":errors},indent=2))
    if a.inventory:return
    if errors or not results or not a.output: raise SystemExit(1)
    if any(not g.is_declaration for g in m.global_variables) and not a.function:
        with tempfile.TemporaryDirectory() as td:
            out=Path(td)/"const.S"
            sp.run(["python3",Path(__file__).with_name("whole_data.py"),a.input,"-o",out],check=True)
            data=out.read_text()
    else:
        data=""
    asm=data+"\n"+"".join(s for _,s in results)
    if ".note.GNU-stack" not in data:
        asm+='.section .note.GNU-stack,"",@progbits\n'
    if a.output.suffix==".S":a.output.write_text(asm)
    else:
        sp.run(["as","-o",a.output,"-"],input=asm.encode(),check=True)
if __name__=="__main__":main()
