"""Generate and package the optional JVM terminal session after KMain."""

import re
import shutil
from pathlib import Path
from loop import probe as compiler

SMOKE_COMMAND = "21*2+9;\n1 + ;\n5*17;\n"
SMOKE_PROOF = "boot-prompt 85"


def verify_smoke(stdout):
    proof = re.findall(r"^boot-prompt [^\r\n]+$", stdout, re.M)
    states = re.findall(r"^>(?:[0-9.]+s ans=0x[0-9A-F]+=(-?[0-9]+)|(Compiler: .+))$", stdout, re.M)
    if proof != [SMOKE_PROOF] or states != [("51",""),("","Compiler: HolyC parser rejected source"),("85","")]:
        raise ValueError("The live JVM prompt did not recover and execute the next HolyC command")

RESOURCES = ("expression-argc.bin", "prompt-bitmap.bin")
CLASSES = {
    "HolyCLex", "HolyCLoop", "AirWordClass", "PromptHost", "LoopHost",
    "LiveDataMemory", "LoopUnavailable", "GuestExceptions", "LexUnavailable", "HolyCLexHost", "CirLoopLowering", "CirWordLowering",
}


def resources(root):
    yield from (root / name for name in RESOURCES)
    yield from sorted((root / "lex-tables").glob("*.bin"))


def prepare(binary, root, out, air, jdk):
    work = root / "jvm-command-classes"
    work.mkdir(exist_ok=True)
    compiler.AIR_ROOT = air
    compiler.build(work, binary, root, jdk, prompt=True)
    classes = [path for path in work.rglob("*.class")
               if path.stem.split("$", 1)[0] in CLASSES]
    if {path.stem.split("$", 1)[0] for path in classes} != CLASSES:
        raise ValueError("Incomplete JVM prompt class set")
    for path in (*classes, *resources(work)):
        dest = out / path.relative_to(work)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, dest)
