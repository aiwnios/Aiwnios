"""Generate checked HCRT entry points from the pinned native symbol table.

No name allowlist of HolyC functions, raw code/address bridge, or generated
fallback. Routines may call other accepted source bodies or pure Java math.
Record compiler/dependency failures per symbol and leave those names unbound.
"""
import argparse
import filecmp
from dataclasses import dataclass
from pathlib import Path
import os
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

ENVIRONMENT = Path(__file__).with_name("hcrt_environment.tsv")
HOST_STATES = {"host-provided", "host-required", "virtual-or-out-of-scope"}
# No Java owner, method, descriptor or generated import is read from the TSV.
# Every approved edge must match the captured guest ABI as well as a coherent
# context in every image. tS and other portable callers still come from HCRT.
CLOCK_SERVICES = {
    "__GetTicks":"aiwnios/runtime/GuestHostIO.ticksMillis:()J",
    "__GetTicksHP":"aiwnios/runtime/GuestHostIO.ticksMicros:()J",
}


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
    layouts, fields = {}, {}
    for row in rows:
        kind,*f=row.split("\t")
        if kind=="record":
            name,size,_,count,base=f
            layouts[name]=(int(size),int(count),base)
        elif kind=="member":
            name,_,member,stars,offset,width,raw,_,flags,_=f
            fields.setdefault(name,[]).append((member,int(stars),int(offset),int(width),int(raw),int(flags)))
    records,graphs={},set()
    for name,(size,count,base) in layouts.items():
        members=fields.get(name,())
        if not (0<size<=65536 and len(members)==count>0):
            continue
        if all(0<=off<=size-width and (width>0 or width==0 and raw in (-1,-2)) and
               not flags&30 and (not stars or stars<=2 and width==8)
               for typ,stars,off,width,raw,flags in members):
            records[name]=size
            if any(row[1] for row in members):
                graphs.add(name)
    return records,graphs


def pointee(arg, records):
    name,depth,raw,*_=arg.split(":")
    if depth not in ("1","2"): return 0
    size=WORDS.get(int(raw),0) or (records.get(name,0) if raw=="9" else 0)
    return 8 if size and depth=="2" else size


@dataclass(frozen=True)
class Symbol:
    name: str
    qualifiers: int
    attrs: int
    code: bool
    result: str
    args: tuple

    def reject(self, records):
        if not self.code or self.qualifiers&0x40800000:
            return "not-exportable-native"
        if self.attrs&0x7f00 or len(self.args)>16:
            return "native-intrinsic-or-variadic-abi"
        _,depth,raw=self.result.split(":")
        if depth!="0" or int(raw) not in (*WORDS,-1,-2):
            return "requires-result-lifetime-or-aggregate-abi"
        for arg in self.args:
            _,depth,raw,flags,zero,default=arg.split(":")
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
    supplied=HOST_MATH | {n:binding for n,binding in CLOCK_SERVICES.items()
                          if policy.get(n,(None,))[0]=="host-provided"}
    output.mkdir()
    return {
        "AIWN_AIR_JVM_IMAGE": str(output.resolve()),
        "AIWN_AIR_JVM_EXCLUDE": ",".join(sorted(policy)),
        "AIWN_AIR_JVM_MODULE_IMPORTS": ",".join(
            f"{n}={binding}" for n,binding in sorted(supplied.items())),
    }


def package(image,out):
    """Filter the compiler's sealed class set against the loaded HCRT ABI.
    There is no source lookup, reparse, token scan, or synthetic module.
    """
    symbols=inventory(out/"hcrt-functions.tsv")
    policy=environment(ENVIRONMENT,symbols)
    records,graphs=checked_records(out/"kernel-types.tsv")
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
        for dep in direct:
            if dep in policy or dep not in symbols:
                return name,"-","blocked-dependency","non-guest dependency: "+dep
            bad=symbols[dep].reject(records)
            if bad:
                return name,"-","blocked-dependency","dependency "+dep+": "+bad
        for dep in imports:
            if dep in HOST_MATH and dep not in policy: continue
            if (checked or dep not in policy or
                    not service(symbols[dep],policy[dep][0])):
                raise ValueError("Incompatible external ABI: "+dep)
        widths=[pointee(a,records) for a in symbols[name].args]
        if bool(checked)!=any(widths):
            raise ValueError("AOT pointer ABI does not match the live HCRT: "+name)
        graph=any(depth=="2" or (depth=="1" and raw=="9" and typ in graphs)
                  for typ,depth,raw,*_ in (arg.split(":") for arg in symbols[name].args))
        cursor=any(arg.split(":")[1]=="2" for arg in symbols[name].args)
        if cursor!=(checked==2) or (cursor and (widths!=[8] or direct!=[name] or imports)):
            raise ValueError("Unverified pointer cursor: "+name)
        kind="cursor:" if cursor else "graph:" if graph else "checked:"
        shape=kind+",".join(map(str,widths))+";" if checked else ""
        owner="HcrtAuto_"+name
        source=image/(owner+".class")
        with source.open("rb") as src, (out/source.name).open("xb") as dst:
            shutil.copyfileobj(src,dst)
        return name,owner,"emitted",shape+",".join(direct)

    report=[row(name) for name in sorted(symbols)]
    (out/"hcrt-auto.tsv").write_text("AIWNIOS-HCRT-AUTO-1\n" +
        "".join("\t".join(r)+"\n" for r in report),encoding="ascii")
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
