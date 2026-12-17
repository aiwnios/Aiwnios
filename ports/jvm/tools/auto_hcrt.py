"""Generate checked HCRT entry points from the pinned native symbol table.

No name allowlist of HolyC functions, raw code/address bridge, or generated
fallback. Closures may use other accepted bodies, pure math, or explicit
host services whose captured ABI and lifetime match the entry contract.
Record compiler/dependency failures per symbol and leave those names unbound.
"""
import argparse
import filecmp
from dataclasses import dataclass
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

# Pure Math functions, distinct from environmental effects. A host-provided
# service is not necessarily a callable prompt dependency: several are private
# to boot, to a display instance, or require a task-lifetime borrow contract.
HOST_MATH = {
    "Sin": "java/lang/Math.sin:(D)D",
    "Cos": "java/lang/Math.cos:(D)D",
    "Tan": "java/lang/Math.tan:(D)D",
    "ASin": "java/lang/Math.asin:(D)D",
    "ACos": "java/lang/Math.acos:(D)D",
    "ATan": "java/lang/Math.atan:(D)D",
    "Exp": "java/lang/Math.exp:(D)D",
    "Ln": "java/lang/Math.log:(D)D",
    "Log10": "java/lang/Math.log10:(D)D",
    "Ceil": "java/lang/Math.ceil:(D)D",
    "Floor": "java/lang/Math.floor:(D)D",
    "Pow": "java/lang/Math.pow:(DD)D",
}

ENVIRONMENT = Path(__file__).resolve().parents[3] / "ports/jvm/runtime/boot/prompt/hcrt_environment.tsv"
HOST_STATES = {"host-provided", "host-required", "virtual-or-out-of-scope"}
# No Java owner, method, descriptor or generated import is read from the TSV.
# Every approved edge must match the captured guest ABI as well as a coherent
# context in every image. tS and other portable callers still come from HCRT.
CLOCK_SERVICES = {
    "__GetTicks":"aiwnios/runtime/GuestHostIO.ticksMillis:()J",
    "__GetTicksHP":"aiwnios/runtime/GuestHostIO.ticksMicros:()J",
}


HEAP_SERVICES = {
    "Free": "aiwnios/runtime/LiveDataMemory$Checked.freeOwned:(J)V",
    "MSize": "aiwnios/runtime/LiveDataMemory$Checked.sizeOwned:(J)J",
}


def heap_service(symbol,status):
    return (status=="host-provided" and symbol.name in HEAP_SERVICES and symbol.code
            and not symbol.qualifiers&0x40800000 and not symbol.attrs&0x7f00
            and symbol.args in (("U8i:1:2:32:0:-",),("U8i:1:2:0:0:-",))
            and symbol.result==("U0:0:-1" if symbol.name=="Free" else "I64i:0:7"))


def environment(path,symbols):
    header,*rows=path.read_text("ascii").splitlines()
    if header!="name\tdisposition\treason":
        raise ValueError("Invalid HCRT environment header")
    policy={}
    for row in rows:
        name,status,reason=row.split("\t")
        if (not name.isascii() or not name.isidentifier() or
                (symbols is not None and name not in symbols) or name in policy or status not in HOST_STATES
                or not reason.strip() or len(row)>1024):
            raise ValueError("Invalid HCRT environment disposition: "+name)
        policy[name]=(status,reason)
    return policy


def service(symbol,status):
    if (status=="host-provided" and symbol.name in CLOCK_SERVICES and symbol.code
            and not symbol.qualifiers&0x40800000 and not symbol.attrs&0x7f00
            and not symbol.args and symbol.result=="I64i:0:7"):
        return CLOCK_SERVICES[symbol.name]
    return None


def memory_service(symbol,status,imports):
    # Cmp emits the exact prototype of each known native STK_ import. A
    # matching JVM descriptor alone would let an I64 impersonate a U8*.
    declared=imports.get(symbol.name)
    return (status=="host-provided" and declared is not None and symbol.code
            and not symbol.qualifiers&0x40800000 and not symbol.attrs&0x7f00
            and declared.code and not declared.attrs&0x7f00
            and symbol.result==declared.result and symbol.args==declared.args)


def allocation_service(symbol,status):
    # The environment owns the allocator implementation. Only its exact
    # guest declaration, not just a (JJ)J carrier, may create an owned lease.
    return (status=="host-provided" and symbol.name in ("CAlloc","MAlloc")
            and symbol.code and not symbol.qualifiers&0x40800000
            and not symbol.attrs&0x7f00 and symbol.result=="U8i:1:2"
            and symbol.args==("I64i:0:7:0:0:-","CTask:1:9:1:1:-"))


WORDS = {1:1, 2:1, 3:2, 4:2, 5:4, 6:4, 7:8, 8:8, 10:8}


def checked_records(path):
    """Plain data keeps the original operand-only contract. A fixed record
    with data pointers gets a separate contract: the runtime can lend a
    target only after a generated read of a declared pointer field. Zero
    sized U0 layout markers (e.g. CDirEntry.start) carry no authority.
    """
    header,*rows=path.read_text("ascii").splitlines()
    if header!="AIWNIOS-KERNEL-TYPES-1":
        raise ValueError("Unsupported native layout manifest")
    layouts, fields, embedded, targets = {}, {}, {}, {}
    last=None
    for row in rows:
        kind,*f=row.split("\t")
        if kind=="record":
            name,size,_,count,base=f
            layouts[name]=(int(size),int(count),base)
            last=None
        elif kind=="member":
            name,member,typ,stars,offset,width,raw,total,flags,n=f
            dims=[(int(n),int(total))]
            last=(name,member)
            targets.setdefault(name,[]).append(typ)
            if stars=="0" and raw=="9" and total=="1" and n=="0":
                embedded.setdefault(name,[]).append((typ,int(width),dims))
            fields.setdefault(name,[]).append((int(stars),int(offset),int(width),int(raw),int(flags),dims))
        elif kind=="dim":
            name,member,n,total=f
            if (name,member)!=last:
                raise ValueError("Invalid native array dimension")
            dims.append((int(n),int(total)))

    def fixed(size,stars,off,width,raw,flags,dims):
        if not (0<=off<=size-width and (width>0 or width==0 and raw in (-1,-2))):
            return False
        # MLF_FUN occupies a word but never supplies a data link. Do not
        # mistake the compiler's I64i* carrier for an integer pointer.
        if flags&8:
            return flags==8 and stars==1 and raw==7 and width==8 and dims==[(0,1)]
        if flags&30: return False
        if not stars: return True
        if not 1<=stars<=2 or width%8 or not width: return False
        count=width//8
        return (dims==[(0,1)] and count==1 or
                stars==1 and dims==[(0,count),(count,1)])

    records,graphs={},set()
    for name,(size,count,base) in layouts.items():
        members=fields.get(name,())
        if not (0<size<=65536 and len(members)==count>0):
            continue
        if all(fixed(size,*m) for m in members):
            records[name]=size
            if any(row[0] for row in members):
                graphs.add(name)
    # Inherited fields are not repeated in a derived Cmp record. A valid
    # parent occupies an unmodified prefix, never a union or overlapping
    # child field. Visit by size so opaque bases and cycles fail closed.
    for name in sorted(records,key=records.__getitem__):
        base=layouts[name][2]
        if base=="-": continue
        if (base not in records or records[base]>=records[name] or
                any(width and off<records[base] for _,off,width,*_ in fields[name])):
            del records[name]
            graphs.discard(name)
        else:
            embedded.setdefault(name,[]).append((base,records[base],[(0,1)]))
    while True:
        extra={name for name,children in embedded.items() if name in records and name not in graphs and
               any(t in graphs and w==records[t] and len(dims)==1 for t,w,dims in children)}
        if not extra: break
        graphs.update(extra)
    # Large values are never granted as one general-purpose span. Prove a
    # packed sequence of individually bounded operands, without crossing
    # arrays, unions or code fields. Only admitted for direct arguments.
    def segments(name,children):
        size,count,base=layouts[name]
        members=fields.get(name,())
        if not (base=="-" and 0<len(members)==count<=256 and 0<size<=1<<20):
            return False
        end=0
        for typ,(stars,off,width,raw,flags,dims) in zip(targets[name],members):
            if (off!=end or not 0<width<=65536 or flags or stars not in (0,1)
                    or not fixed(size,stars,off,width,raw,flags,dims)):
                return False
            if raw==9:
                if typ not in children or not stars and not children[typ]: return False
                unit=8 if stars else children[typ]
            elif raw in WORDS: unit=8 if stars else WORDS[raw]
            else: return False
            n=width//unit
            if width!=n*unit or not (dims==[(0,1)] and n==1 or dims==[(0,n),(n,1)]):
                return False
            end+=width
        return end==size
    # A nested element is one regular record, not another segmented object.
    # Leaf records may only refer to other records by a pointer.
    plain=dict.fromkeys(records,0)
    children={n:s for n,s in records.items() if segments(n,plain)}
    for name,(size,*_) in layouts.items():
        if size>65536 and segments(name,children):
            records[name]=size
            graphs.add(name)
    return records,graphs


def pointee(arg, records):
    name,depth,raw,*attrs=arg.split(":")
    if attrs and int(attrs[0])&8: return 0 # Code tokens grant no data access.
    if depth not in ("1","2"): return 0
    size=WORDS.get(int(raw),0) or (records.get(name,0) if raw=="9" else 0)
    if size>65536 and (not attrs or depth!="1"): return 0
    return 8 if size and depth=="2" else size


@dataclass(frozen=True)
class Symbol:
    name: str
    qualifiers: int
    attrs: int
    code: bool
    result: str
    args: tuple

    @property
    def variadic(self):
        return bool(self.attrs & 0x4000)

    def reject(self, records):
        if not self.code or self.qualifiers&0x40800000:
            return "not-exportable-native"
        if self.attrs&0x3f00 or len(self.args)+2*self.variadic>16:
            return "native-intrinsic-or-oversized-abi"
        _,depth,raw=self.result.split(":")
        if depth=="1":
            if not pointee(self.result,records):
                return "requires-result-pointee-layout"
        elif depth!="0" or int(raw) not in (*WORDS,-1,-2):
            return "requires-result-lifetime-or-aggregate-abi"
        for arg in self.args:
            _,depth,raw,flags,zero,default=arg.split(":")
            if flags=="8" and depth=="1" and raw=="7": continue
            if int(flags)&30 or (int(flags)&1 and zero=="0" and default=="-"):
                return "requires-specialized-parameter-abi"
            if depth=="0" and int(raw) in WORDS: continue
            if not pointee(arg,records): return "requires-pointer-graph-or-opaque-layout"
        return ""


def inventory(path):
    version,*rows=path.read_text("ascii").splitlines()
    if version!="AIWNIOS-HCRT-FUNCTIONS-2":
        raise ValueError("Unsupported native ABI manifest")
    out={}
    for row in rows:
        name,flags,attrs,arity,code,result,*args=row.split("\t")
        if name in out or int(arity)!=len(args):
            raise ValueError("Invalid native ABI manifest")
        out[name]=Symbol(name,int(flags),int(attrs),code=="1",result,tuple(args))
    return out


def image_env(output):
    """Options for the *original* -db compilation, before Cmp starts."""
    policy=environment(ENVIRONMENT,None)
    supplied=HOST_MATH | {n:binding for n,binding in (CLOCK_SERVICES | HEAP_SERVICES).items()
                          if policy.get(n,(None,))[0]=="host-provided"}
    output.mkdir()
    return {
        "AIWN_AIR_JVM_IMAGE": str(output.resolve()),
        "AIWN_AIR_JVM_EXCLUDE": ",".join(sorted(policy)),
        "AIWN_AIR_JVM_MODULE_IMPORTS": ",".join(
            f"{n}={binding}" for n,binding in sorted(supplied.items())),
    }


def _symbol(fields):
    name, flags, attrs, arity, code, result, *args = fields
    if (not name.isascii() or not name.isidentifier() or len(name)>240 or
            int(arity)!=len(args) or code not in ("0","1") or
            not re.fullmatch(r"[a-zA-Z_]\w*:\d+:-?\d+",result,re.ASCII) or
            not all(re.fullmatch(r"[a-zA-Z_]\w*:\d+:-?\d+:\d+:[01]:(?:-?\d+|-)",a,re.ASCII) for a in args)):
        raise ValueError("Invalid AOT function ABI: "+name)
    return Symbol(name,int(flags),int(attrs),code=="1",result,tuple(args))


def _descriptor(symbol):
    def carrier(field):
        _,depth,raw,*_ = field.split(":")
        if depth!="0": return "J"
        if raw=="10": return "D"
        return "V" if raw in ("-1","-2") else "J"
    tail="JJ" if symbol.variadic else ""
    return "("+''.join(map(carrier,symbol.args))+tail+")"+carrier(symbol.result)


def complete_forwards(path,rows,abi):
    """Only complete existing opaque class declarations. Cmp retained the
    identity of the actual signature types, not just their textual names.
    Missing/ambiguous definitions stay opaque, including inline parents.
    """
    header,*source=path.read_text("ascii").splitlines()
    current={}
    for line in source:
        if line.startswith("record\t"):
            _,name,size,raw,count,base=line.split("\t")
            if name in current: raise ValueError("Duplicate native HCRT record: "+name)
            current[name]=(int(size),int(raw),int(count),base)
    if header!="AIWNIOS-KERNEL-TYPES-1": raise ValueError("Invalid kernel type table")
    declarations,fields={},{}
    for tag,name,*args in rows:
        if tag=="record" and name not in declarations and len(args)==2:
            size,count=map(int,args)
            if not (0<size<=65536 and 0<count<=512): raise ValueError("Invalid Cmp record: "+name)
            declarations[name]=(size,count)
            fields[name]=[]
        elif tag=="field" and name in declarations and len(args)==7:
            key,typ,*info=args
            if not (key.isidentifier() and typ.isidentifier()):
                raise ValueError("Invalid Cmp field: "+name)
            fields[name].append((key,typ,*map(int,info)))
        else:
            raise ValueError("Invalid or duplicate Cmp record: "+name)
    opaque={name for name,layout in current.items() if layout==(0,9,0,"-")}
    candidates=opaque & declarations.keys()
    raw_types={name:layout[1] for name,layout in current.items()}
    for index,name in enumerate(("I8i","U8i","I16i","U16i","I32i","U32i","I64i","U64i"),1):
        raw_types[name]=index
    raw_types.update({"I0":-2,"U0":-1,"F64":10})
    for name,(size,count) in declarations.items():
        if len(fields[name])!=count: raise ValueError("Incomplete Cmp record: "+name)
        if name not in candidates: continue
        seen=set()
        end=0
        for key,typ,stars,off,width,raw,n in fields[name]:
            if (key in seen or not 0<=stars<=2 or not 0<=n<=65536 or off!=end or off>size or
                    not 0<=width<=size-off or raw not in (*WORDS,-1,-2,9) or stars==2 and n):
                raise ValueError("Invalid Cmp member: "+name+"."+key)
            seen.add(key)
            end=off+width
            if raw_types.get(typ)!=raw:
                raise ValueError("Incompatible Cmp field type: "+name+"."+key)
            unit=8 if stars else WORDS.get(raw,0)
            if raw==9 and not stars:
                unit=(declarations[typ][0] if typ in candidates else current[typ][0])
                if not unit: continue   # unresolved inline dependency, pruned below
            if width!=unit*(n or 1) or not unit and n:
                raise ValueError("Incompatible Cmp extent: "+name+"."+key)
        if end!=size: raise ValueError("Incomplete Cmp extent: "+name)
    # Pointers may refer to an opaque type (which cannot grant a link).
    # Inline members require a known, exact size. A by-value cycle cannot
    # supply one; no amount of pointer metadata makes that an actual layout.
    ready={name for name,(size,*_) in current.items() if size}
    while True:
        valid={name for name in candidates-ready if all(
            stars or raw!=9 or typ in ready for _,typ,stars,_,_,raw,_ in fields[name])}
        if not valid: break
        ready.update(valid)
    roots={part.split(":")[0] for fn in abi.values() for part in (fn.result,*fn.args)
           if part.split(":")[2]=="9"}
    todo=list(roots & candidates & ready)
    filled={}
    while todo:
        name=todo.pop()
        if name in filled: continue
        size,count=declarations[name]
        filled[name]=[f"record\t{name}\t{size}\t9\t{count}\t-"]
        for key,typ,stars,off,width,raw,n in fields[name]:
            if typ in candidates and typ in ready: todo.append(typ)
            filled[name].append(f"member\t{name}\t{key}\t{typ}\t{stars}\t{off}\t{width}\t{raw}\t{n or 1}\t0\t0")
            if n: filled[name].append(f"dim\t{name}\t{key}\t{n}\t1")
    if filled:
        result=[header]
        for line in source:
            tag,name,*_=line.split("\t")
            if tag=="record" and name in filled: result.extend(filled[name])
            else: result.append(line)
        if len(result)>16385: raise ValueError("Oversized kernel type table")
        return result
    return [header,*source]


def relocations(path,out,symbols,emitted,callbacks=None,memory=None):
    """Join the compiler's typed relocations, never HCRT process addresses.
    A raw HTT_EXPORT_SYS_SYM can be absent from the final native type table:
    only the matching, complete Cmp prototype may add that declaration.
    """
    header,*body=path.read_text("ascii").splitlines()
    if header!="AIWNIOS-AIR-SYMBOLS-1" or not body or body.pop()!="end":
        raise ValueError("Incomplete AOT symbol table")
    if callbacks is None: callbacks={}
    if memory is None: memory={}
    data,dims,uses,calls,abi,initial={},{},{},{},{},{}
    literals={}
    class_rows=[]
    for line in body:
        tag,name,*args=line.split("\t")
        # A compiler literal is a private relocation, never a HolyC identifier.
        if tag=="literal":
            if (not re.fullmatch(r"\$(?:0|[1-9][0-9]{0,9})",name) or name in literals or
                    len(args)!=2 or not args[0].isdecimal() or not 1<=int(args[0])<=1<<20 or
                    len(args[1])!=2*int(args[0]) or not args[1].endswith("00") or
                    not re.fullmatch("[0-9a-f]+",args[1])):
                raise ValueError("Invalid AOT literal: "+name)
            literals[name]=(int(args[0]),args[1])
            continue
        if not name.isascii() or not name.isidentifier() or len(name)>240 or len(line)>4096:
            raise ValueError("Invalid AOT symbol")
        if tag in ("record","field"):
            class_rows.append((tag,name,*args))
        elif tag=="abi" and name not in abi and name in emitted:
            abi[name]=_symbol([name,*args])
        elif tag=="memory" and name not in memory and name in symbols and name not in emitted:
            memory[name]=_symbol([name,*args])
            if not memory_service(symbols[name],"host-provided",memory):
                raise ValueError("AOT memory import ABI mismatch: "+name)
        elif tag=="callback" and len(args)==2 and name in emitted:
            index,key=args
            fields=callbacks.setdefault(name,{})
            if (not emitted[name][0] or not index.isdecimal() or not 0<=int(index)<16 or
                    int(index) in fields or
                    not re.fullmatch(r"callback_(?:v|[1-8]|10)(?:(?:_p?(?:[1-8]|10)){0,16}|(?:_(?:[1-8]|10)){0,14}_va)",key)):
                raise ValueError("Invalid AOT callback: "+name)
            fields[int(index)]=key
        elif tag=="data" and len(args)==6 and name not in data:
            typ,stars,raw,size,kind,bits=args
            if (not typ.isascii() or not typ.isidentifier() or kind not in
                    ("bits","zero","external","unsupported") or not 0<=int(bits)<2**64 or
                    (kind!="bits" and int(bits))):
                raise ValueError("Invalid AOT initializer: "+name)
            data[name]=(typ,int(stars),int(raw),int(size),kind,int(bits))
        elif tag=="init" and len(args)==3 and name in data:
            offset,width,bits=map(int,args)
            buf=initial.setdefault(name,bytearray())
            if (data[name][4]!="zero" or data[name][1] or width not in (1,2,4,8) or
                    offset!=len(buf) or offset+width>data[name][3] or not 0<=bits<1<<(width*8)):
                raise ValueError("Invalid AOT initializer slot: "+name)
            buf.extend(bits.to_bytes(width,"little"))
        elif tag=="dim" and len(args)==2 and name in data:
            dims.setdefault(name,[]).append(tuple(map(int,args)))
        elif tag=="use" and len(args)==1 and name in emitted and args[0] not in uses.setdefault(name,set()):
            uses[name].add(args[0])
        elif tag=="call" and len(args)==2 and args[0] not in calls.setdefault(name,{}):
            calls[name][args[0]]=args[1]
        else:
            raise ValueError("Invalid or duplicate AOT relocation: "+line)
    if abi.keys()!=emitted.keys():
        raise ValueError("Incomplete AOT definition ABI")
    # JVM descriptors alone cannot distinguish T* and I64. Compare the
    # HolyC declarations before admitting the compiled implementation.
    extra={}
    for name,fn in abi.items():
        expected={i for i,a in enumerate(fn.args) if int(a.split(":")[3])&8}
        if callbacks.get(name,{}).keys()!=expected:
            raise ValueError("Incomplete AOT callback ABI: "+name)
        native=symbols.get(name)
        if native is None:
            extra[name]=fn
        elif fn.result!=native.result or fn.args!=native.args or fn.variadic!=native.variadic:
            raise ValueError("AOT definition ABI mismatch: "+name)
    joined=symbols | extra
    declared=data.keys() | literals.keys()
    if not literals.keys()<=set().union(*uses.values()):
        raise ValueError("Unreferenced AOT literal")
    for root,deps in uses.items():
        if not deps<=declared or not emitted[root][0]:
            raise ValueError("Unresolved or unchecked AOT data: "+root)
    for caller,edges in calls.items():
        if caller not in emitted:
            raise ValueError("Unknown AOT caller: "+caller)
        for callee,desc in edges.items():
            _,closure,imports=emitted[caller]
            if (callee not in joined or callee not in closure and callee not in imports or
                    desc!=_descriptor(joined[callee])):
                raise ValueError("Unresolved or incompatible AOT call: "+caller+" -> "+callee)
    path=out/"kernel-types.tsv"
    rows=complete_forwards(path,class_rows,abi) if class_rows else path.read_text("ascii").splitlines()
    layouts={}
    for line in rows[1:]:
        row=line.split("\t")
        if row[0]=="record":
            layouts[row[1]]=int(row[2])
    available=dict(literals)
    for name,(typ,stars,raw,size,kind,bits) in data.items():
        shape=dims.get(name,[])
        if (kind=="unsupported" or not 0<=stars<=4 or len(shape)>8 or
                (raw==9 and typ not in layouts) or not 0<size<=64<<20):
            continue
        width=8 if stars else layouts.get(typ,0) if raw==9 else WORDS.get(raw,0)
        if not 0<width<=65536: continue
        count=1
        for n,stride in reversed(shape):
            if stride!=count or not 0<n<=65536:
                raise ValueError("AOT array ABI mismatch: "+name)
            count*=n
        if width*count!=size or (kind=="bits" and (shape or stars or raw not in WORDS or bits>=1<<(8*width))):
            raise ValueError("AOT data ABI mismatch: "+name)
        if name in initial:
            if len(initial[name])!=size:
                raise ValueError("Incomplete AOT initializer: "+name)
            kind,bits="bytes",initial[name].hex()
        if name in joined:
            raise ValueError("AOT function/data collision: "+name)
        available[name]=(typ,stars,raw,width,kind,bits,*(n for n,_ in shape))
    if class_rows: path.write_text("\n".join(rows)+"\n",encoding="ascii")
    if extra:
        with (out/"hcrt-functions.tsv").open("a",encoding="ascii") as f:
            for name in sorted(extra):
                fn=extra[name]
                print(name,fn.qualifiers,fn.attrs,len(fn.args),int(fn.code),fn.result,*fn.args,sep="\t",file=f)
        symbols.update(extra)
    return available,uses


def write_relocations(out,data,uses,report,callbacks,memory,records):
    # The generated provider is pure indirection. A class has no global state,
    # including no addresses: different guests and invocations stay isolated.
    used=set().union(*(uses[root] for root,_,state,_ in report if state=="emitted" and root in uses))
    entries=sorted(name for name in data if not name.startswith("$") or name in used)
    with (out/"HcrtSymbols.java").open("w",encoding="ascii") as java:
        print("package aiwnios.runtime;\npublic final class HcrtSymbols {",file=java)
        print("    private HcrtSymbols() {}",file=java)
        # Only the native compiler's sealed STK imports may become public
        # service roots. Keep their owner fixed in KernelExports, just as
        # direct calls in the AIR module have a fixed checked-memory owner.
        memory_entries=[]
        for name,fn in sorted(memory.items()):
            widths=[pointee(a,records) for a in fn.args]
            size=pointee(fn.result,records)
            if fn.reject(records) or not any(widths):
                raise ValueError("Unsupported memory service layout: "+name)
            shape="checked:"+",".join(map(str,widths))+";"
            if size: shape+=f"borrow:{size};"
            memory_entries.append(f'java.util.Map.entry("{name}","{shape}{name}")')
        print("    static final java.util.Map<String,String> MEMORY=java.util.Map.ofEntries("+
              ",".join(memory_entries)+");",file=java)
        for name in entries:
            print(f'    public static long global_{name}() {{return LiveDataMemory.Checked.global("{name}");}}',file=java)
        for key in sorted({key for fields in callbacks.values() for key in fields.values()}):
            # "_va" contributes two hidden words (argc, argv).
            arity=key.count("_")-1+int(key.endswith("_va"))
            args=[f"a{i}" for i in range(arity)]
            params="".join(",long "+arg for arg in args)
            print(f'    public static long {key}(long token{params}) {{'
                  f'return LiveDataMemory.Checked.invokeCallback(token,"{key}",new long[]{{{",".join(args)}}});}}',file=java)
        print("}",file=java)
    with (out/"hcrt-symbols.tsv").open("w",encoding="ascii") as f:
        print("AIWNIOS-HCRT-SYMBOLS-1",file=f)
        for name in entries:
            print("literal" if name.startswith("$") else "data",name,*data[name],sep="\t",file=f)
        for root,_,state,_ in report:
            if state=="emitted" and root in uses:
                print("use",root,*sorted(uses[root]),sep="\t",file=f)
        print("end",file=f)


def package(image,out):
    """Filter the compiler's sealed class set against the loaded HCRT ABI.
    There is no source lookup, reparse, token scan, or synthetic module.
    """
    symbols=inventory(out/"hcrt-functions.tsv")
    policy=environment(ENVIRONMENT,symbols)
    header,*body=(image/"image.tsv").read_text("ascii").splitlines()
    if header!="AIWNIOS-AIR-IMAGE-1" or not body:
        raise ValueError("Missing native AOT image")
    end,seen,written=body.pop().split("\t")
    if end!="end":
        raise ValueError("Native AOT image did not finish")
    emitted,errors={},{}
    for line in body:
        tag,name,*args=line.split("\t")
        if tag=="ref" and len(args)==1:
            continue
        if name in emitted or name in errors:
            raise ValueError("Rebound image symbol: "+name)
        if tag=="emit" and len(args)==3:
            is_checked,closure,imports=args
            direct=closure.split(",")
            if (is_checked not in ("0","1","2") or direct[-1]!=name or
                    len(direct)!=len(set(direct)) or
                    not all(x.isascii() and x.isidentifier() for x in direct)):
                raise ValueError("Malformed AOT closure: "+name)
            emitted[name]=(int(is_checked), direct, imports.split(",") if imports else [])
        elif tag=="skip" and len(args)==2:
            errors[name]=tuple(args)
        else:
            raise ValueError("Invalid native AOT row: "+line)
    if int(written)!=len(emitted) or int(seen)!=len(emitted)+len(errors):
        raise ValueError("Incomplete native AOT image")
    if policy.keys() & emitted.keys():
        raise ValueError("A platform service was compiled into the guest image")

    callbacks,memory={},{}
    data,uses=relocations(image/"symbols.tsv",out,symbols,emitted,callbacks,memory)
    if any(policy.get(n,(None,))[0]!="host-provided" for n in memory):
        raise ValueError("Undeclared AOT memory service")

    records,graphs=checked_records(out/"kernel-types.tsv")

    def row(name):
        if name in policy:
            return name,"-",*policy[name]
        bad=symbols[name].reject(records)
        if bad:
            return name,"-","not-emitted",bad
        if name in errors:
            dep,reason=errors[name]
            if dep not in (name,"-"):
                return name,"-","blocked-dependency","dependency "+dep+": "+reason
            return name,"-","compiler-rejected",reason
        if name not in emitted:
            return name,"-","not-emitted","no definition in compiled image"
        checked,direct,imports=emitted[name]
        for dep in uses.get(name,()):
            if dep not in data:
                return name,"-","blocked-dependency","unsupported global: "+dep
        for dep in direct:
            if dep in policy or dep not in symbols:
                return name,"-","blocked-dependency","non-guest dependency: "+dep
            bad=symbols[dep].reject(records)
            if bad:
                return name,"-","blocked-dependency","dependency "+dep+": "+bad
        owned=False
        heap=[]
        for dep in imports:
            if dep in policy and heap_service(symbols[dep],policy[dep][0]):
                heap.append(dep)
                continue
            if (dep in policy and allocation_service(symbols[dep],policy[dep][0])):
                owned=True
                continue
            if (checked==1 and dep in policy and memory_service(symbols[dep],policy[dep][0],memory)):
                continue
            if dep in HOST_MATH and dep not in policy: continue
            if (checked or dep not in policy or
                    not service(symbols[dep],policy[dep][0])):
                raise ValueError("Incompatible external ABI: "+dep)
        widths=[pointee(a,records) for a in symbols[name].args]
        result_width=pointee(symbols[name].result,records)
        has_vectors=any(symbols[dep].variadic for dep in direct)
        if bool(checked)!=(any(widths) or name in callbacks or name in uses or bool(result_width) or has_vectors):
            raise ValueError("AOT pointer ABI does not match the live HCRT: "+name)
        graph=any(depth=="2" or (depth=="1" and raw=="9" and typ in graphs)
                  for typ,depth,raw,*_ in (arg.split(":") for arg in symbols[name].args))
        cursor=any(arg.split(":")[1]=="2" for arg in symbols[name].args)
        if cursor!=(checked==2) or (cursor and (widths!=[8] or direct!=[name] or imports!=heap or len(heap)>1 or name in uses)):
            raise ValueError("Unverified pointer cursor: "+name)
        kind="cursor:" if cursor else "graph:" if graph else "checked:"
        shape=kind+",".join(map(str,widths))+";" if checked else ""
        if symbols[name].variadic: shape+="argv;"
        if owned and (checked!=1 or any(widths) or name in uses or name in callbacks or has_vectors or not result_width or
                      direct!=[name] or len(imports)!=1):
            raise ValueError("Unverified allocating leaf: "+name)
        if result_width: shape+=("owned:" if owned else "borrow:")+f"{result_width};"
        if name in callbacks:
            shape+="callback:"+",".join(f"{i}={key}" for i,key in sorted(callbacks[name].items()))+";"
        if heap:
            if not checked or not any(widths) or owned:
                raise ValueError("Unverified guest heap import: "+name)
            shape+="heap:"+",".join(sorted(heap))+";"
        if name in uses: shape="data:"+shape
        owner="HcrtAuto_"+name
        source=image/(owner+".class")
        with source.open("rb") as src, (out/source.name).open("xb") as dst:
            shutil.copyfileobj(src,dst)
        return name,owner,"emitted",shape+",".join(direct)

    report=[row(name) for name in sorted(symbols)]
    write_relocations(out,data,uses,report,callbacks,memory,records)
    (out/"hcrt-auto.tsv").write_text("AIWNIOS-HCRT-AUTO-1\n" +
        "".join("\t".join(r)+"\n" for r in report),encoding="ascii")
    kernel_manifest=image/"kernel.tsv"
    if kernel_manifest.is_file():
        header,*rows=kernel_manifest.read_text("ascii").splitlines()
        if header!="AIWNIOS-AIR-KERNEL-1":
            raise ValueError("Invalid projected HCRT manifest")
        leaked=policy.keys() & {row.split("\t",1)[0] for row in rows}
        if leaked:
            raise ValueError("A platform service was compiled into a projected HCRT module: "+
                             ", ".join(sorted(leaked)))
        shutil.copyfile(kernel_manifest,out/"hcrt-kernel.tsv")
        for cls in sorted(image.glob("HcrtKernel_*.class")):
            shutil.copyfile(cls,out/cls.name)
    print(f"Automatic HCRT: {seen} Cmp definitions, {written} AIR classes, "
          f"{sum(r[2]=='emitted' for r in report)}/{len(symbols)} public ABI exports",flush=True)


def compile_inventory(binary,boot,out):
    image=boot/"air-image"
    if image.exists():
        return package(image,out)
    # Standalone builds may receive a prebuilt native BIN with no AOT side
    # output. Recreate it once through the same -db compiler, never by
    # extracting definitions from Src or compiling one process per symbol.
    with tempfile.TemporaryDirectory(prefix="native-aot-",dir=out) as directory:
        stage=Path(directory)
        shutil.copytree(boot/"Src",stage/"Src")
        for d in ("Doc","God"):
            (stage/d).symlink_to((boot/d).resolve())
        env={k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
        env.update(SDL_VIDEODRIVER="dummy",SDL_AUDIODRIVER="dummy",
                   AIWN_BLOCK_STRICT="1",AIWN_BLOCK_BACKEND="1",AIWN_CIR_LEGACY_OPT="0",
                   AIWN_CIR_TYPED_LOCALS="1",AIWN_CIR_VALUE_ARGS="1")
        image=stage/"air-image"
        env.update(image_env(image))
        result=subprocess.run([binary,"-db"],cwd=stage,env=env,stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=140)
        if result.returncode or b"Errs:0 " not in result.stdout:
            raise ValueError("Native HCRT image capture failed: "+repr(result.stdout[-750:]))
        if not filecmp.cmp(boot/"HCRT2.BIN",stage/"HCRT2.BIN",shallow=False):
            raise ValueError("AOT emitted for a different native HCRT build")
        package(image,out)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary",type=Path)
    parser.add_argument("boot",type=Path)
    parser.add_argument("output",type=Path)
    args=parser.parse_args()
    compile_inventory(args.binary.resolve(),args.boot.resolve(),args.output.resolve())


if __name__=="__main__":
    main()
