#!/usr/bin/env python3
"""Export HolyC functions through AIR as public static Java methods."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("aiwnios", type=Path, help="native AIR-capable Aiwnios binary")
    parser.add_argument("boot_dir", type=Path, help="matching self-hosted HCRT and boot files")
    parser.add_argument("source", type=Path, help="standalone HolyC source")
    parser.add_argument("function", help="HolyC function name (comma-separated names with --module)")
    parser.add_argument("output", type=Path, help="new .class file (basename is the class name)")
    parser.add_argument("--unsafe", action="store_true",
                        help="allow native pointers and scalar memory access; requires NativeMemory")
    parser.add_argument("--checked-memory", action="store_true",
                        help="route scalar accesses and local frames through scoped guest-memory checks")
    parser.add_argument("--frame-only", action="store_true",
                        help="allow bounded local frame spills, but no raw guest memory or pointers")
    parser.add_argument("--module", action="store_true", help="link the named HolyC functions into one class")
    parser.add_argument("--globals", default="", help="comma-separated I64/U64 globals for --module")
    parser.add_argument("--initialize",
                        help="ordered comma-separated zero-argument module methods run once on class initialization")
    parser.add_argument("--import", "--imports", action="append", default=[], dest="imports",
                        metavar="HOLYC=PACKAGE/OWNER.METHOD:DESCRIPTOR",
                        help="map an external HolyC function to a Java static method (repeatable, --module only); append @HEX to allow explicitly bounded frame-word arguments")
    parser.add_argument("--data-import", action="append", default=[],
                        metavar="HOLYC=PACKAGE/OWNER.METHOD:()J",
                        help="map an external HolyC global to a Java address provider (repeatable, requires --module --unsafe)")
    parser.add_argument("--code-address", action="append", default=[],
                        metavar="HOLYC=PACKAGE/OWNER.METHOD:()J",
                        help="bind a selected guest function's address to a managed handle provider; direct calls stay linked")
    parser.add_argument("--managed-indirect", default="", metavar="METHOD[,METHOD...]",
                        help="allow selected module methods to call registered JVM handles indirectly")
    args = parser.parse_args()
    if args.checked_memory and (not args.module or args.unsafe or args.frame_only or args.globals
                                or args.initialize or args.data_import or args.code_address or args.managed_indirect):
        parser.error("--checked-memory requires --module without other memory/global/indirect options")
    if args.frame_only and (not args.module or args.unsafe or args.globals or args.data_import
                            or args.code_address or args.managed_indirect):
        parser.error("--frame-only requires --module and cannot enable external memory or indirect calls")
    output = args.output.absolute()
    methods = args.function.split(",") if args.module else [args.function]
    globals_ = args.globals.split(",") if args.globals else []
    initializers = args.initialize.split(",") if args.initialize is not None else []
    if globals_ and not args.module:
        parser.error("--globals requires --module")
    if initializers and not args.module:
        parser.error("--initialize requires --module")
    if args.imports and not args.module:
        parser.error("--import requires --module")
    if args.code_address and not (args.module and args.unsafe):
        parser.error("--code-address requires --module and --unsafe")
    if args.data_import and not (args.module and args.unsafe):
        parser.error("--data-import requires --module and --unsafe")
    for names in (methods, globals_):
        if (len(names) > 128 or len(names) != len(set(names))
                or any(not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name) for name in names)):
            parser.error("expected a list of distinct HolyC identifiers (at most 128)")
    if len(initializers) > 128 or any(name not in methods for name in initializers):
        parser.error("--initialize expects at most 128 selected module method names")
    managed = args.managed_indirect.split(",") if args.managed_indirect else []
    if managed and (not args.module or len(managed) != len(set(managed))
                    or any(name not in methods for name in managed)):
        parser.error("--managed-indirect expects distinct selected module methods")
    mapped = set()
    if len(args.imports) + len(args.data_import) + len(args.code_address) > 128:
        parser.error("expected at most 128 JVM import mappings")
    for entries, data in ((args.imports, 0), (args.data_import, 1), (args.code_address, 2)):
        for entry in entries:
            name, _, target = entry.partition("=")
            if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name) or not target or "," in target:
                parser.error("expected HolyCName=package/Owner.method:descriptor")
            if "@" in target:
                if data or not args.unsafe or not re.fullmatch(r"[^@]+@[1-9a-f][0-9a-f]{0,15}",target):
                    parser.error("trusted frame-borrow masks require --module --unsafe and a nonzero hex mask")
            if name in mapped:
                parser.error(f"duplicate JVM import mapping: {name}")
            if data == 2 and (name not in methods or not target.endswith(":()J")):
                parser.error("--code-address needs a selected method and a ()J provider")
            if data != 2 and name in methods:
                parser.error(f"JVM import cannot replace a selected HolyC method: {name}")
            if data == 1 and name in globals_:
                parser.error(f"JVM data import cannot replace a selected HolyC global: {name}")
            mapped.add(name)
    if output.suffix != ".class" or not re.fullmatch(r"[A-Za-z_$][A-Za-z0-9_$]*", output.stem):
        parser.error("output must be ClassName.class")
    if output.exists() or output.is_symlink():
        parser.error(f"output already exists: {output}")
    if not output.parent.is_dir():
        parser.error(f"output directory does not exist: {output.parent}")

    binary = args.aiwnios.resolve(strict=True)
    env = dict(os.environ, SDL_AUDIODRIVER="dummy", SDL_VIDEODRIVER="dummy",
               AIWN_BLOCK_BACKEND="1", AIWN_BLOCK_STRICT="1",
               AIWN_CIR_LEGACY_OPT="0", AIWN_CIR_TYPED_LOCALS="1",
               AIWN_CIR_VALUE_ARGS="1")
    for name in ("AIWN_BOOT_OVERRIDE", "AIWN_AIR_JVM_MODULE_METHODS", "AIWN_AIR_JVM_MODULE_GLOBALS",
                 "AIWN_AIR_JVM_MODULE_INITIALIZERS", "AIWN_AIR_JVM_MODULE_IMPORTS",
                 "AIWN_AIR_JVM_MODULE_DATA_IMPORTS", "AIWN_AIR_JVM_MODULE_CODE_ADDRESSES", "AIWN_AIR_JVM_MANAGED_INDIRECT"):
        env.pop(name, None)
    if args.module:
        env.update(AIWN_AIR_JVM_MODULE_METHODS=",".join(methods),
                   AIWN_AIR_JVM_MODULE_GLOBALS=",".join(globals_),
                   AIWN_AIR_JVM_MODULE_INITIALIZERS=",".join(initializers),
                   AIWN_AIR_JVM_MODULE_IMPORTS=",".join(args.imports),
                   AIWN_AIR_JVM_MODULE_DATA_IMPORTS=",".join(args.data_import),
                   AIWN_AIR_JVM_MODULE_CODE_ADDRESSES=",".join(args.code_address),
                   AIWN_AIR_JVM_MANAGED_INDIRECT=",".join(managed))
    with tempfile.TemporaryDirectory(prefix="holyc-jvm-") as name:
        work = Path(name)
        for file in ("Src", "Doc", "God", "HCRT2.BIN", "HCRT2.DBG.Z"):
            (work / file).symlink_to((args.boot_dir / file).resolve(strict=True))
        (work / "Input.HC").write_bytes(args.source.read_bytes())
        # Cmp starts a fresh preprocessor. Use the *running HCRT's* target
        # rather than Python's host; KernelA.HH uses it for ABI layouts and
        # to declare Fs/Gs as intrinsics instead of external native calls.
        targets = ("TARGET_X86", "TARGET_AARCH64", "TARGET_AARCH64_APPLE",
                   "TARGET_RISCV")
        target_text = "".join(f'#ifdef {t}\n"#define {t} 1\\n"\n#endif\n' for t in targets)
        (work / "Module.HC").write_text(
            '#include "JvmTarget.HH"\n#include "Src/KernelA.HH"\n#include "Input.HC"\n')
        (work / "Export.HC").write_text(
            'U8 *jvm_target=""\n' + target_text +
            ';\nFileWrite("JvmTarget.HH",jvm_target,StrLen(jvm_target));\n'
            'Cmp("Module.HC",NULL,NULL);\nExitAiwnios(0);\n')
        staged = work / "Export.class"
        env.update(AIWN_AIR_JVM_FUNCTION=args.function, AIWN_AIR_JVM_CLASS=output.stem,
                   AIWN_AIR_JVM_OUTPUT=str(staged), AIWN_AIR_JVM_UNSAFE=str(int(args.unsafe)),
                   AIWN_AIR_JVM_CHECKED=str(int(args.checked_memory)),
                   AIWN_AIR_JVM_FRAME_ONLY=str(int(args.frame_only)))
        try:
            result = subprocess.run([binary, "-F", "-dc", "Export.HC"], env=env, cwd=work,
                                    stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, timeout=30)
        except subprocess.TimeoutExpired as exc:
            raise SystemExit("Aiwnios timed out compiling HolyC") from exc
        log = result.stdout.decode(errors="replace")
        if not staged.is_file():
            diagnostic = next((line for line in log.splitlines() if line.startswith("air-jvm: ")), None)
            if diagnostic:
                raise SystemExit(diagnostic)
        if result.returncode or not re.search(r"^Errs:0\b", log, re.M):
            raise SystemExit(f"Aiwnios failed to compile source:\n{log[-3000:]}")
        if not staged.is_file():
            hint = " (rebuild the matching HCRT for module export)" if args.module else ""
            raise SystemExit(f"HolyC function{'s' if args.module else ''} not exported: {args.function}{hint}")
        data = staged.read_bytes()
        if not data.startswith(bytes.fromhex("cafebabe")):
            raise SystemExit("AIR did not produce a valid classfile header")
        if args.checked_memory and any(owner in data for owner in
                (b"air/runtime/NativeMemory", b"air/runtime/NativeCalls", b"air/runtime/TaskContext",
                 b"air/runtime/ModuleBlobs")):
            raise SystemExit("Native helper in checked JVM module")
        # Publish only a complete file and don't clobber any destination
        # created while the compiler was running.
        with tempfile.TemporaryDirectory(prefix=".holyc-jvm-", dir=output.parent) as dest:
            ready = Path(dest) / "ready.class"
            ready.write_bytes(data)
            os.link(ready, output)
    if args.module:
        print(f"{output}: {len(methods)} methods, {len(globals_)} shared globals ({len(data)} bytes)")
    else:
        print(f"{output}: {output.stem}.{args.function} ({len(data)} bytes)")


if __name__ == "__main__":
    try:
        main()
    except OSError as exc:
        raise SystemExit(str(exc)) from exc
