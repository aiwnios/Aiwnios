"""Export the unchanged compiler startup bodies and prepare their native oracle."""
import re
import subprocess
import sys
from pathlib import Path
from taskinit_full import ROOT, body

HOST = "aiwnios/runtime/HcrtCompilerStartup"


def prepare(binary, root, out, env):
    code = body("CInit.HC", b"U0 CmpLoadDefines(")
    types = body("CInit.HC", b"class CInternalType", b" internal_types_table")
    names = list(dict.fromkeys(re.findall(rb'DefineLstLoad\("(\w+)"', code)))
    keywords = re.findall(rb'CmpAddKw\(cmp.asm_hash,"(\w+)",(\w+)\);', code)
    if not keywords or code.count(b'CmpAddKw(cmp.asm_hash,') != len(keywords):
        raise ValueError("Incomplete compiler keyword oracle")

    def selection(typ, function, options, default):
        return typ + b' ' + function + b'(I64 i) { switch(i) {\n' + b"".join(
            b'case %d: return %s;\n' % (i,n) for i,n in enumerate(options)) + b'default: return '+default+b'; } }\n'
    checks = selection(b'U8 *', b'DefName', [b'"'+n+b'"' for n in names], b'NULL')
    checks += b'I64 DefTotal() {return %d;}\n' % len(names)
    checks += selection(b'U8 *', b'KwName', [b'"'+n+b'"' for n,_ in keywords], b'NULL')
    checks += selection(b'I64', b'KwExpected', [n for _,n in keywords], b'-1')
    checks += b'I64 KwTotal() {return %d;}\n' % len(keywords)
    checks += Path(__file__).with_name("CompilerChecks.HC").read_bytes()
    source = out/"HcrtCompiledDefines.HC"
    hasher = body("KHashA.HC", b"I64 HashStr(", b"CHash *HashFind(")
    source.write_bytes(b"\n".join([
        b"extern CCmpGlbls cmp;", types+b";\nextern CInternalType internal_types_table[INTERNAL_TYPES_NUM];",
        hasher, body("KHashA.HC", b"U0 HashAdd(", b"extern U0 HashDel("),
        body("KHashB.HC", b"CHashTable *HashTableNew(", b"\nU0 HashDel("),
        body("PrsLib.HC", b"CHashClass *PrsClassNew(", b"CHashFun *PrsFunNew("),
        body("KDefine.HC", b"CHashDefineStr *DefineLstLoad(", b"U0 UndefinedDefine("),
        body("CInit.HC", b"U0 CmpAddKw(", b"U0 CmpLoadDefines("), code, checks]))
    methods = ("CmpLoadDefines,DefineLstLoad,HashStr,HashMix,HashIdx,HashAdd,CmpFillTables,"
               "DefEntry,DefDigest,DefName,DefTotal,DefLink,CmpBytes,CmpDigest,"
               "CMiscInit,CmpAddKw,HashTableNew,PrsClassNew,MiscLookup,MiscDigest,KwName,KwExpected,KwTotal")
    imports = {"Caller":f"{HOST}.caller:(J)J", "MStrPrint":f"{HOST}.format:(J[J)J",
               "MemCpy":f"{HOST}.memcpy:(JJJ)J", "MAlloc":"aiwnios/runtime/DataHeap.malloc:(JJ)J",
               "CAlloc":"aiwnios/runtime/DataHeap.calloc:(JJ)J", "StrNew":"aiwnios/runtime/GuestStrings.strNew:(JJ)J"}
    opts = [arg for n,v in imports.items() for arg in ("--import", f"{n}={v}")]
    subprocess.run([sys.executable, ROOT/"tools/holyc-to-jvm.py", "--unsafe", "--module", *opts,
                    "--data-import", f"cmp={HOST}.cmp:()J",
                    "--data-import", f"adam_task={HOST}.adamField:()J",
                    "--data-import", f"internal_types_table={HOST}.internalTypes:()J", binary, root, source, methods,
                    out/"HcrtCompiledDefines.class"], check=True, timeout=60, env=env)
    (root/"CompilerOracle.HC").write_bytes(types+b";\nextern CInternalType internal_types_table[INTERNAL_TYPES_NUM];\n"+
                                            hasher+checks+b'''
I64 i;
CmpLoadDefines;
CmpFillTables;
CMiscInit;
for(i=0;i<DefTotal;i++) "boot-def %s %016X\\n",DefName(i),DefDigest(DefName(i));
"boot-cmp %016X\\n",CmpDigest;
"boot-misc %016X\\n",MiscDigest;
ExitAiwnios(0);
''')
    run = subprocess.run([binary, "-F", "-dc", "CompilerOracle.HC"], cwd=root, env=env,
                         capture_output=True, check=True, text=True, timeout=60)
    records = re.findall(r"^boot-(?:def|cmp|misc) [^\r\n]+$", run.stdout, re.M)
    if (len(records) != len(names)+2
            or any(row.endswith(" 0000000000000000") or " 00000000BAD00" in row for row in records)):
        raise ValueError(f"Native compiler-state oracle failed: {run.stdout[-1000:]}")
    return records
