#!/usr/bin/env python3
"""Build a native x64 HCRT, identify its actual first IET_MAIN records, and run their AIR on Java."""
from . import BOOT, NATIVE, ROOT
import argparse
from bisect import bisect_left, bisect_right
from collections import Counter
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile


HDR = struct.Struct("<4x4sqqq")
PREFIX = [("sys_os_version", 0), ("target_fps", 0)] + [("cnts", i * 8) for i in range(9)]

def inventory(file, limit=len(PREFIX)+4):
    image = file.read_bytes()
    signature, _, pos, size = HDR.unpack_from(image)
    if signature not in (b"X86\0", b"ARM\0", b"RV64") or size != len(image) or not HDR.size <= pos < size:
        raise ValueError(f"This probe needs a native HCRT2.BIN (got signature {signature!r})")
    end_code = pos - HDR.size
    mains, exports, relocs, last_name = [], [], [], None
    counts = Counter()

    def take(fmt):
        nonlocal pos
        value, = struct.unpack_from(fmt, image, pos)
        pos += struct.calcsize(fmt)
        return value

    def skip(n):
        nonlocal pos
        if n < 0 or n > size - pos:
            raise ValueError("truncated HCRT heap or relocation record")
        pos += n

    while True:
        kind = take("<B")
        if kind == 0:
            break
        value = take("<I")
        counts[kind] += 1
        addend = take("<i") if 2 <= kind <= 12 else 0
        nul = image.index(0, pos)
        name = image[pos:nul].decode("ascii")
        pos = nul+1
        if 2 <= kind <= 14 or kind in (26, 27, 28):
            last_name = name or last_name
            if not last_name or value >= end_code:
                raise ValueError("bad native HCRT symbol reference")
            relocs.append((value, last_name, addend, kind))
            continue
        last_name = None
        if kind == 25:
            if value >= end_code:
                raise ValueError("entry outside code")
            mains.append(value)
        elif 16 <= kind <= 19:
            exports.append((value, name))
        elif kind == 20:
            skip(value*4)
        elif kind in (23, 24):
            skip(take("<Q") + value*8)
        elif kind in (21, 22):
            skip(4 + value*8)
        else:
            raise ValueError(f"unknown native HCRT record {kind}")
    if len(mains) < limit:
        raise ValueError("not a full HCRT startup image")
    boundaries = sorted(set(mains) | {v for v, _ in exports} | {end_code})
    relocs.sort()
    sites = [r[0] for r in relocs]
    first = []
    for entry in mains[:limit]:
        end = boundaries[bisect_right(boundaries, entry)]
        first.append((entry, sorted({(n, o, k) for _,n,o,k in relocs[bisect_left(sites, entry):bisect_left(sites, end)]})))
    return counts, len(exports), len({n for _,n,_,_ in relocs}), len(relocs), first

def validate(data):
    first = data[-1]
    for (entry, refs), (name, off) in zip(first, PREFIX):
        if refs != [(name, off, 11)]:
            raise ValueError(f"startup layout changed at {entry:#x}: {refs!r}")
    # Never skip a record when extending the ordered prefix.
    if first[11][1] != [("SetGs",0,11), ("cpu_structs",0,11)]:
        raise ValueError(f"unexpected twelfth initializer: {first[11]}")
    if first[12][1] != [("__CAlloc",0,11), ("aiwnios_boot_task",0,11)]:
        raise ValueError(f"unexpected thirteenth initializer: {first[12]}")
    if first[13][1] != [("local_time_offset",0,11)]:
        raise ValueError(f"unexpected fourteenth initializer: {first[13]}")


def describe(data):
    counts, exported, names, nrelocs, first = data
    print(f"Native image inventory: {counts[25]} IET_MAIN, {exported} export records, "
          f"{nrelocs} symbol references across {names} distinct names", flush=True)
    for i, (entry, refs) in enumerate(first):
        print(f"  {i+1:2d} {entry:#08x}: " + ", ".join(f"{n}+{off}" for n,off,_ in refs), flush=True)

def source(name):
    text = re.sub(r"//[^\n]*|/\*[\s\S]*?\*/", "", (ROOT/"Src"/name).read_text(encoding="utf-8", errors="surrogateescape"))
    # JVM guest memory is little-endian; strip big-endian-only preprocessor
    # branches (preserving any #else body) so the source oracle matches AIR.
    text = re.sub(r"(?m)^\s*#ifdef\s+TARGET_BIG_ENDIAN\b[\s\S]*?^\s*#else\b([\s\S]*?)^\s*#endif\b", r"\1", text)
    text = re.sub(r"(?m)^\s*#ifdef\s+TARGET_BIG_ENDIAN\b[\s\S]*?^\s*#endif\b", "", text)
    return text


def integer(token):
    if not re.fullmatch(r"[0-9]+|0[xX][0-9a-fA-F]+", token):
        raise ValueError(f"not an integer literal: {token}")
    return int(token, 16 if token.lower().startswith("0x") else 10)


def array_literals(declarations, width, convert=integer):
    rows = []
    for name, count, elements in declarations:
        words = [token.strip() for token in elements.split(",")]
        if len(words) != int(count) or not words:
            raise ValueError(f"bad initializer count on {name}")
        for i, word in enumerate(words):
            bits = convert(word)
            if not 0 <= bits < (1 << (width*8)):
                raise ValueError(f"{name}[{i}] does not fit its element")
            rows.append((name, i*width, width, bits, int(count)*width))
    return rows


ARRAY = r"([a-zA-Z0-9_]+)\s*\[([^\]]+)\]\s*=\s*\{([^{}]*)\}"


def table_literals(strings):
    # Oracle independent of the captured AIR: decode the relevant closed
    # subset of literal or declared-layout values from the shipped sources.
    dates = re.findall(r"\bU16\s+"+ARRAY, source("KDate.HC"))
    bitmaps = re.findall(ARRAY, source("StrA.HC").split(";",1)[0])
    if len(dates) != 2 or len(bitmaps) != 17:
        raise ValueError("could not find the HolyC startup table declarations")
    bits = array_literals(bitmaps, 4)
    rows = array_literals(dates, 2) + bits
    if not strings:
        return rows

    def blob(name, body):
        match = re.search(r"\b"+name+r'\s*=\s*"([^"\n]*)"', body)
        if not match:
            raise ValueError(f"missing HolyC string initializer {name}")
        lexeme = match.group(1).replace(r"\0", "\x00")
        if "\\" in lexeme:
            raise ValueError(f"only the NUL escape is supported for {name}")
        return name, 0, 8, lexeme.encode("utf-8", errors="surrogateescape") + b"\x00", 8

    rows.extend(blob(name, source("StrPrint.HC")) for name in
                ("sys_pos_pows_lets", "sys_neg_pows_lets", "sys_pos_pows_lst", "sys_neg_pows_lst"))
    rows.extend(bits)  # FULL_PACKAGE includes StrA twice; the export addresses agree.

    def scalar(name, file):
        match = re.search(r"\b"+name+r"\s*=\s*([^;]+);", source(file))
        if not match:
            raise ValueError(f"missing HolyC scalar initializer {name}")
        return name, 0, 8, integer(match.group(1).strip()), 8

    rows.append(scalar("SYS_CTRL_ALT_FLAGS", "Sched.HC"))
    rows.append(blob("str2color_lst", source("KDefine.HC")))
    rows.append(scalar("dsk_cache_lock", "DskCache.HC"))
    kernel = source("KernelA.HH")
    numbers = {name: int(value) for name, value in re.findall(
        r"^#define\s+(\w+)\s+(\d+)[ \t]*$", kernel, re.M)}
    attrs = [row for row in re.findall(ARRAY, source("DskDrv.HC"))
             if row[0] in ("blkdev_text_attr", "drv_text_attr")]
    rows.extend(array_literals([(n, numbers.get(c, c), v) for n,c,v in attrs], 1,
                               lambda token: numbers[token]))

    # The FAT long directory entry is a packed 32-byte on-disk structure.
    # Derive member offsets from its declarations rather than AIR immediates.
    match = re.search(r"\bclass\s+CFAT32DirEntryLong\s*\{([^{}]+)\}", kernel)
    fields = {}
    offset = 0
    for declaration in match.group(1).split(";") if match else []:
        if not declaration.strip():
            continue
        kind, names = declaration.strip().split(None, 1)
        for name in names.split(","):
            m = re.fullmatch(r"\s*(\w+)(?:\[(\d+)\])?\s*", name)
            if not m or kind not in ("U8","U16"):
                raise ValueError("unsupported FAT32 directory entry layout")
            fields[m[1]] = offset
            offset += (1 if kind == "U8" else 2) * int(m[2] or 1)
    if offset != 32:
        raise ValueError("FAT32 directory entries are not 32 bytes")
    def fat_offset(token):
        m = re.fullmatch(r"offset\(CFAT32DirEntryLong\.(\w+)\)(?:\+(\d+))?", token)
        if not m:
            raise ValueError("unsupported FAT32 directory offset expression")
        return fields[m[1]] + int(m[2] or 0)
    fat = [row for row in re.findall(ARRAY, source("FileSysFAT.HC")) if row[0]=="fat_long_name_map"]
    rows.extend(array_literals(fat, 1, fat_offset))
    return rows


def bootstrap(binary, root, env):
    p = subprocess.run([binary, "-db"], cwd=root, env=env, stdin=subprocess.DEVNULL,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
    log = p.stdout.decode(errors="replace")
    if p.returncode or not re.search(r"^Errs:0\b", log, re.M):
        raise ValueError("native cross-compilation failed:\n"+log[-2500:])
    return log

def run(binary, jdks, managed, air, heap_source, capture_only, tables, strings, task_init=False,
        second_task=False, live=None, compiler_tables=False, compiler_init=False, bundle=None, keyboard=False, mouse=False, kmain=False, prompt=False, terminal=False, graphics=False, doldoc=False, welcome=False, guest_shell=False):
    binary = binary.resolve(strict=True)
    env = {k:v for k,v in os.environ.items() if not k.startswith("AIWN_")}
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy", AIWN_BLOCK_BACKEND="1",
               AIWN_BLOCK_STRICT="1", AIWN_CIR_LEGACY_OPT="0", AIWN_CIR_TYPED_LOCALS="1",
               AIWN_CIR_VALUE_ARGS="1")
    with tempfile.TemporaryDirectory(prefix="hcrt-jvm-probe-") as tmp:
        root = Path(tmp)
        shutil.copytree(ROOT/"Src", root/"Src")  # -db writes STAGE1.HC
        for name in ("Doc", "God"):
            (root/name).symlink_to(ROOT/name)
        wanted_tables = table_literals(strings) if tables else []
        task_records = 2 if strings else 0
        from .boot_tables import literals as compiler_data, keyboard_literals
        after_task = compiler_data(source, ARRAY, array_literals) if compiler_tables else []
        after_compiler = keyboard_literals(source) if compiler_init else []
        if (len(wanted_tables)+len(after_task)+len(after_compiler)+len(PREFIX)
                +4+task_records+int(task_init)+3 > 32768):
            raise ValueError("startup tables exceed the bounded capture request")
        baseline_limit = len(PREFIX)+4+len(wanted_tables)+task_records+int(task_init)+len(after_task)
        baseline_limit += 3 + len(after_compiler) if compiler_init else 0
        if keyboard:
            baseline_limit += 2
            env["AIWN_HCRT_KEYBOARD_RECORD"] = "1"
        if mouse:
            baseline_limit += 5
            env["AIWN_HCRT_MOUSE_RECORD"] = "1"
        if prompt or guest_shell:
            # The projected methods need exception metadata. Keep it out of
            # the native boot-record oracle and the shipped HCRT storage image.
            from .auto_hcrt import image_env
            from .compiler import annotate_aot_exceptions
            stmt = root/"Src/PrsStmt.HC"
            original = stmt.read_bytes()
            try:
                annotate_aot_exceptions(root)
                bootstrap(binary, root, dict(env, **image_env(root/"air-image")))
            finally:
                stmt.write_bytes(original)
        bootstrap(binary, root, env)
        initial = inventory(root/"HCRT2.BIN", baseline_limit)
        validate(initial)
        describe((*initial[:-1], initial[-1][:len(PREFIX)+4]))
        out = root/"classes"
        out.mkdir()
        n_extra = 3 if heap_source or capture_only else int(managed)
        entries = initial[-1][:len(PREFIX) + n_extra + len(wanted_tables) + task_records]
        # Request the first unhandled record too, solely for a controlled diagnosis.
        capture = initial[-1] if compiler_tables else initial[-1][:-1] if task_init else initial[-1] if strings else entries
        if mouse: capture = capture[:-1]  # following opcode record is data, not a call
        (out/"request.txt").write_text("".join(f"{entry:x}\n" for entry,_ in capture))
        env["AIWN_HCRT_JVM_PROBE_DIR"] = str(out)
        if compiler_init:
            env["AIWN_HCRT_COMPILER_RECORDS"] = "1"
        boot_opts = []
        if task_init:
            env["AIWN_HCRT_TASK_RECORD"] = "1"
        log = bootstrap(binary, root, env)
        check = inventory(root/"HCRT2.BIN", baseline_limit)
        validate(check)
        if capture != check[-1][:len(capture)]:
            raise ValueError("startup records changed between capture and baseline")
        expected = [f"{entry:x} {name} {off}" for (entry, _), (name, off) in zip(entries, PREFIX)]
        args = [row.replace(" ", ":") for row in expected]
        args = ["HcrtInit"+row for row in args]
        if n_extra >= 1:
            entry, _ = entries[len(PREFIX)]
            expected.append(f"{entry:x} SetGs 0 cpu_structs 0")
            args.append(f"HcrtInit{entry:x}")
        if n_extra == 3:
            alloc_entry, _ = entries[len(PREFIX)+1]
            time_entry, _ = entries[len(PREFIX)+2]
            expected.extend((f"{alloc_entry:x} aiwnios_boot_task 0 __CAlloc 0",
                             f"{time_entry:x} local_time_offset 0"))
            args.extend((f"HcrtInit{alloc_entry:x}", f"HcrtInit{time_entry:x}"))
        if tables:
            manifest = out/"tables.txt"
            literals = {}
            blobs = {}
            rows = []
            def append_tables(records, specs):
                for (entry, refs),(name, offset, width, bits, size) in zip(records, specs, strict=True):
                    # Coarse native ranges can include later private (non-exported)
                    # code; live AIR capture must have just the expected reference.
                    if (name, offset, 11) not in refs:
                        raise ValueError(f"no matching native array relocation at {entry:#x} ({name}+{offset})")
                    expected.append(f"{entry:x} {name} {offset}")
                    if isinstance(bits, bytes):
                        blobs[f"{entry:x}"] = bits.hex()
                        oracle = "@"+bits.hex()
                    else:
                        literals[f"{entry:x}"] = (width, bits)
                        oracle = f"{bits:x}"
                    rows.append(f"HcrtInit{entry:x} {name} {offset} {width} {oracle} {size}\n")

            append_tables(entries[14:14+len(wanted_tables)], wanted_tables)
            args.append(str(manifest))
            count = len(entries)
            next_entry, refs = initial[-1][count]
            if strings:
                for (entry, recorded), names in zip(entries[-2:],
                        (("adam_task", "aiwnios_boot_task"), ("SetFs", "adam_task"))):
                    if not {(name, 0, 11) for name in names}.issubset(recorded):
                        raise ValueError(f"missing task initializer relocations at {entry:#x}: {recorded!r}")
                    expected.append(f"{entry:x} {names[0]} 0 {names[1]} 0")
                    args.append(f"HcrtInit{entry:x}")
                task_line = (rf"^hcrt-jvm: task-record {next_entry:x} adam_task 0 TaskInit \(JJ\)J$"
                             if task_init else rf"^hcrt-jvm: task-init {next_entry:x}$")
                if ("adam_task", 0, 11) not in refs or not re.search(task_line, log, re.M):
                    raise ValueError(f"unexpected next startup record {count+1}: {refs!r}")
                if task_init:
                    name = f"HcrtInit{next_entry:x}"
                    if not (out / f"{name}.class").is_file():
                        raise ValueError("the real TaskInit startup record was not emitted")
                    args.append(name)
                    from .taskinit import emit_module
                    module_env = {k: v for k, v in env.items() if not k.startswith("AIWN_HCRT_")}
                    emit_module(binary, root, out / "HcrtCompiledTask.class", module_env,
                                "aiwnios/runtime/HcrtTaskRuntime", scheduler=second_task or graphics)
                    if second_task:
                        args.append("second-task")
                        for case in (BOOT / "TaskSecond.HC", BOOT / "DynamicSpawn.HC",
                                     NATIVE / "TaskScheduleNative.HC"):
                            shutil.copyfile(case, root / case.name)
                        reference = subprocess.run([binary, "-F", "-dc", "TaskScheduleNative.HC"],
                                                   cwd=root, env=module_env, stdin=subprocess.DEVNULL,
                                                   capture_output=True, text=True, timeout=60, check=True)
                        native_task = re.findall(r"^task-(?:second|yield|spawn) [^\r\n]+$", reference.stdout, re.M)
                        if len(native_task) != 3 or len(set(native_task)) != 3:
                            raise ValueError(f"Native scheduler oracle failed:\n{reference.stdout[-3000:]}")
                    count += 1
                    if compiler_tables:
                        rows.append("#task-init\n")
                        append_tables(initial[-1][count:count+len(after_task)], after_task)
                        count += len(after_task)
                        if compiler_init:
                            records = initial[-1][count:count+3]
                            expected_calls = [(f"{entry:x}",name) for (entry,refs),name in
                                              zip(records,("CmpLoadDefines","CmpFillTables","CMiscInit"),strict=True)]
                            if re.findall(r"^hcrt-jvm: boot-call (\w+) (\w+)$", log, re.M) != expected_calls:
                                raise ValueError(f"Original compiler thunks not captured: {expected_calls}")
                            from .compiler_start import prepare
                            native_compiler = prepare(binary, root, out, module_env)
                            boot_opts = ["-Dhcrt.compilerRecords="+",".join("HcrtInit"+rip for rip,name in expected_calls)]
                            count += 3
                            rows.append("#compiler-init\n")
                            append_tables(initial[-1][count:count+len(after_compiler)], after_compiler)
                            count += len(after_compiler)
                            if keyboard:
                                kb_entry, kb_refs = initial[-1][count]
                                if ("SetKBCallback",0,11) not in kb_refs:
                                    raise ValueError(f"No native keyboard registration at {kb_entry:#x}")
                                expected.append(f"{kb_entry:x} SetKBCallback 0 KBCb 0")
                                boot_opts.append(f"-Dhcrt.keyboardRecord=HcrtInit{kb_entry:x}")
                                from .keyboard_start import prepare
                                native_keyboard = prepare(binary, root, out, module_env)
                                rows.append("#keyboard\n")
                                if not re.search(r"\bI64\s+ms_mtx\s*=\s*0;", source("Mouse.HC")):
                                    raise ValueError("Unexpected mouse mutex initializer")
                                append_tables(initial[-1][count+1:count+2], [("ms_mtx",0,8,0,8)])
                                count += 2
                                if mouse:
                                    ms_entry, ms_refs = initial[-1][count]
                                    if ("SetMSCallback",0,11) not in ms_refs:
                                        raise ValueError(f"No native mouse registration at {ms_entry:#x}")
                                    expected.append(f"{ms_entry:x} SetMSCallback 0 HMSSet4 0")
                                    boot_opts.append(f"-Dhcrt.mouseRecord=HcrtInit{ms_entry:x}")
                                    from .mouse_start import prepare
                                    native_mouse = prepare(binary, root, out, module_env)
                                    rows.append("#mouse\n")
                                    pf = ("pf_array","pf_cpu","pf_buf_in_ptr","pf_prof_active")
                                    for n in pf:
                                        if not re.search(rf"\b{n}\s*=\s*(?:NULL|0)\s*[,;]", source("Profiler.HC")):
                                            raise ValueError(f"Unexpected {n} initializer")
                                    append_tables(initial[-1][count+1:count+5], [(n,0,8,0,8) for n in pf])
                                    count += 5
                    next_entry, refs = initial[-1][count]
            elif ("sys_pos_pows_lets", 0, 11) not in refs:
                raise ValueError(f"unexpected next startup record {count+1}: {refs!r}")
            if kmain:
                from .kernel_start import prepare
                native_kernel = prepare(binary, root, out, module_env)
                boot_opts.append("-Dhcrt.kmain=true")
            elif prompt:
                from .kernel_start import export_disk_layout
                export_disk_layout(binary, root, out, module_env)
            if graphics:
                from .graphics_start import prepare, reference
                prepare(binary,root,out,module_env)
                native_frames = reference(binary,root,module_env)
                boot_opts.append("-Dhcrt.graphics=true")
            if doldoc:
                from .doldoc_start import export, reference as doc_reference
                export(binary,root,out,module_env,markup=welcome)
                native_doc=doc_reference(binary,root,module_env)
                boot_opts.append("-Dhcrt.doldoc=true")
                if welcome:
                    from .doldoc_start import welcome_reference
                    native_welcome=welcome_reference(binary,root,module_env)
                    boot_opts.append("-Dhcrt.doldocWelcomeProof=true")
            manifest.write_text("".join(rows))
            if compiler_tables and not compiler_init:
                boundary = re.findall(rf"^hcrt-jvm: unresolved-startup-call {next_entry:x} (\w+)$", log, re.M)
                if boundary != ["CmpLoadDefines"]:
                    raise ValueError(f"Unknown boundary after compiler tables: {count+1}, {boundary}")
            blob_rows = re.findall(r"^hcrt-jvm: static-data ([0-9a-f]+) ([0-9a-f]+)$", log, re.M)
            if len(blob_rows) != len(blobs) or dict(blob_rows) != blobs:
                raise ValueError(f"AIR static bytes disagree with the original HolyC source: {blob_rows!r}")
            got_literals = {}
            for entry, width, bits in re.findall(r"^hcrt-jvm: literal ([0-9a-f]+) (\d+) ([0-9a-f]{16})$", log, re.M):
                if entry in literals:
                    if entry in got_literals:
                        raise ValueError(f"duplicate literal at {entry}")
                    got_literals[entry] = (int(width), int(bits, 16))
            if got_literals != literals:
                errors = [(k, literals[k], got_literals.get(k)) for k in literals if got_literals.get(k) != literals[k]]
                raise ValueError(f"AIR literal width or bits disagree with HolyC source: {errors[:8]}")
        got = re.findall(r"^hcrt-jvm: emitted ([^\r\n]+)$", log, re.M)
        if sorted(got) != sorted(expected) or "duplicate or unwritable" in log:
            missing = list((Counter(expected)-Counter(got)).elements())
            extra = list((Counter(got)-Counter(expected)).elements())
            raise ValueError(f"missing, ambiguous or different capture; build with -DAIWN_JVM_HCRT_PROBE=ON; "
                             f"missing {missing[:8]}, unexpected {extra[:8]}")
        if capture_only:
            print("Captured AIR bytecode for all 14 records. No JVM execution requested.")
            return
        if not jdks:
            javac = shutil.which("javac")
            if not javac: raise ValueError("javac missing from PATH")
            jdks = [Path(javac).resolve().parents[1]]
        for jdk in jdks:
            javac, java = jdk/"bin/javac", jdk/"bin/java"
            sources = [air/"runtime/java/air/runtime/NativeMemory.java",
                       BOOT/"HcrtStartupPrefix.java"]
            main = "HcrtStartupPrefix"
            if n_extra >= 1:
                sources += [air/"runtime/java/air/runtime/TaskContext.java",
                            air/"runtime/java22/air/runtime/NativeCalls.java",
                            BOOT/"HcrtManagedStartup.java"]
                main = "HcrtManagedStartup"
            if heap_source:
                main = "HcrtHeapStartup"
                sources += [heap_source, BOOT/"HcrtHeapStartup.java"]
            if tables:
                main = "HcrtLiteralStartup"
                sources.append(BOOT/"HcrtLiteralStartup.java")
            if strings:
                main = "HcrtStaticStartup"
                sources.extend((air/"runtime/java/air/runtime/StaticData.java",
                                air/"runtime/java/air/runtime/ModuleBlobs.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/HeapBootstrap.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestStrings.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/TaskDispatch.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/ProgramLinker.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestScheduler.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestJobs.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestDisplay.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestSpeaker.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestWindow.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestExceptions.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestTerminal.java",
                                BOOT/"HcrtTaskRuntime.java",
                                BOOT/"HcrtCompilerStartup.java",
                                BOOT/"HcrtKeyboard.java",
                                BOOT/"HcrtMouse.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestHostIO.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestEnvironment.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/JvmDisassembler.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestNet.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/GuestMultiCore.java",
                                ROOT/"ports/jvm/runtime/aiwnios/runtime/HcrtDisk.java",
                                BOOT/"HcrtKernel.java",
                                BOOT/"HcrtGraphics.java",BOOT/"HcrtDolDoc.java",
                                BOOT/"HcrtComplete.java",BOOT/"HcrtTraining.java",
                                BOOT/"HcrtMatrix.java",
                                BOOT/"HcrtRaster.java",
                                BOOT/"HcrtDevices.java",
                                BOOT/"HcrtSprite.java",
                                BOOT/"lexer"/"HolyCLexHost.java",
                                BOOT/"HcrtTerminal.java",
                                BOOT/"HcrtSecondScheduler.java",
                                BOOT/"HcrtDynamicSpawn.java",
                                BOOT/"HcrtStaticStartup.java"))
            if bundle:
                sources.append(BOOT/"HcrtImageMain.java")
            if live:
                sources.extend((ROOT/"ports/jvm/examples/embedded/HolyCCompiler.java",
                                BOOT/"HcrtLiveCompiler.java"))
            subprocess.run([javac, "--release", "24", "-d", out, *sources], check=True, timeout=45)
            input_command = None
            if prompt or guest_shell:
                from .prompt_start import SMOKE_COMMAND, prepare, verify_smoke
                prepare(binary, root, out, air, jdk)
                if prompt:
                    input_command = SMOKE_COMMAND
                    boot_opts.append("-Dhcrt.prompt=true")
                if guest_shell:
                    boot_opts.append("-Dhcrt.guestShellBundled=true")
            if welcome:
                from .doldoc_start import prepare_welcome_media
                prepare_welcome_media(binary,root,out,jdk,prompt or guest_shell)
            if terminal:
                boot_opts.append("-Dhcrt.terminal=headless")
                input_command = None
            # Native access is off unless the live-compiler experiment explicitly requests it.
            if second_task or compiler_init:
                access = ["--enable-native-access=ALL-UNNAMED", "-Xcheck:jni"] if live else ["--illegal-native-access=deny"]
                if not live and subprocess.run([java, *access, "-version"], capture_output=True, timeout=10).returncode:
                    access = []
                extra = [p.resolve(strict=True) for p in live] if live else []
                runtime_env = {k: v for k, v in env.items() if not k.startswith("AIWN_HCRT_")}
                started = subprocess.run([java, *boot_opts, *access, "-Xverify:all", "-cp", out, main, *args, *extra],
                                         capture_output=True, text=True, timeout=45, env=runtime_env,
                                         input=input_command)
                if started.returncode:
                    raise ValueError(f"JVM second task failed:\n{started.stdout}{started.stderr}")
                print(started.stdout, end="")
                jvm_task = re.findall(r"^task-(?:second|yield|spawn) [^\r\n]+$", started.stdout, re.M)
                if compiler_init:
                    states = re.findall(r"^boot-(?:def|cmp|misc) [^\r\n]+$", started.stdout, re.M)
                    if states != native_compiler:
                        raise ValueError(f"Native/JVM definition or token table mismatch: {states!r} != {native_compiler!r}")
                if keyboard:
                    keys = re.findall(r"^boot-key(?:board)? [^\r\n]+$", started.stdout, re.M)
                    if keys != native_keyboard:
                        raise ValueError(f"Native/JVM keyboard FIFO mismatch: {native_keyboard!r} != {keys!r}")
                if mouse:
                    observed = re.findall(r"^boot-mouse(?:-sdl)? [^\r\n]+$", started.stdout, re.M)
                    if observed != native_mouse:
                        raise ValueError(f"Native SDL and JVM mouse mismatch: {native_mouse!r} != {observed!r}")
                if kmain:
                    kernel = re.findall(r"^boot-kmain [^\r\n]+$", started.stdout, re.M)
                    if kernel != native_kernel:
                        raise ValueError(f"Native/JVM KMain mismatch: {native_kernel!r} != {kernel!r}")
                if graphics:
                    rendered = re.findall(r"^boot-graphics(?:-frame|-jobs|-menu|-circle|-random|-settings|-math|-matrix|-raster3d|-sprite|-mesh|-device)? [^\r\n]+$",started.stdout,re.M)
                    if rendered != native_frames:
                        raise ValueError(f"Native/JVM graphics mismatch:\n{native_frames!r} != {rendered!r}")
                if doldoc and re.findall(r"^boot-doldoc-(?:write|key|style|controls) [^\r\n]+$",started.stdout,re.M)!=native_doc:
                    raise ValueError("Native/JVM plain DolDoc write mismatch")
                if welcome and re.findall(r"^boot-doldoc-open [^\r\n]+$",started.stdout,re.M)!=[native_welcome]:
                    raise ValueError(f"Native/JVM Start.DD mismatch: {native_welcome}")
                if terminal and re.findall(r"^boot-terminal [^\r\n]+$", started.stdout, re.M) != ["boot-terminal 20 2 1 85"]:
                    raise ValueError("The live focused terminal did not receive its physical keyboard command")
                if prompt and not terminal:
                    verify_smoke(started.stdout)
                if second_task and sorted(jvm_task) != sorted(native_task):
                    raise ValueError(f"Native/JVM child task mismatch: {native_task!r} != {jvm_task!r}")
                if live and not re.search(r"^live-child: ", started.stdout, re.M):
                    raise ValueError("No proof of a live-compiled child entry")
                if bundle:
                    from .boot_image import emit
                    emit(java, bundle, out, args, boot_opts, started.stdout)
            else:
                subprocess.run([java, "-Xverify:all", "-cp", out, main, *args], check=True, timeout=45)
        if mouse:
            if not refs:
                raise ValueError(f"Expected first post-profiler initializer at {next_entry:#x}: {refs!r}")
            print(f"Stopped before record {count+1} ({next_entry:#x}): post-profiler boundary ({refs[0][0]}).")
        elif compiler_init:
            callbacks = re.findall(rf"^hcrt-jvm: unresolved-callback {next_entry:x} (\w+) (\w+)$", log, re.M)
            service, method = ("SetMSCallback","HMSSet4") if keyboard else ("SetKBCallback","KBCb")
            if callbacks != [(service,method)] or (service,0,11) not in refs:
                raise ValueError(f"Unknown boundary after input tables at {next_entry:#x}: {refs!r}, {callbacks!r}")
            print(f"Stopped before record {count+1} ({next_entry:#x}): {service}(&{method}) needs a live input callback.")
        elif compiler_tables:
            print(f"Stopped before record {count+1} ({next_entry:#x}): {boundary[0]}() must install definitions in Adam's existing hash table.")
        elif task_init:
            mode = "native compiler only in the opt-in child test" if live else "no native fallback"
            print(f"Stopped before record {count+1} ({next_entry:#x}): relocations {refs!r}; {mode}.")
        elif strings:
            print(f"Stopped before record {count+1} ({next_entry:#x}): TaskInit(adam_task,0) needs the real task runtime and both heaps; no native fallback.")
        elif tables:
            print(f"Stopped before record {count+1} ({next_entry:#x}): sys_pos_pows_lets needs a static string address; no native fallback.")
        elif heap_source:
            print("Stopped before record 15 (first mon_start_days1 element); no native fallback.")
        elif managed:
            print("Stopped before record 13: aiwnios_boot_task=__CAlloc(sizeof CTask); no native fallback.")
        else:
            print("Stopped before record 12: SetGs(&cpu_structs[0]); no native fallback.")

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    g=parser.add_mutually_exclusive_group(required=True)
    g.add_argument("--inventory", type=Path, help="read the native patch table only")
    g.add_argument("--run", type=Path, help="native Aiwnios binary built with AIWN_JVM_HCRT_PROBE=ON")
    parser.add_argument("--jdk", action="append", type=Path, help="JDK home (repeatable)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--managed", action="store_true", help="also run real SetGs (JDK 22+)")
    heap_default = ROOT/"ports/jvm/runtime/aiwnios/runtime/DataHeap.java"
    mode.add_argument("--heap", action="store_const", const=heap_default, dest="heap_source",
                      help="run SetGs, __CAlloc and local_time_offset using the in-tree heap (JDK 22+)")
    mode.add_argument("--heap-source", type=Path, help="run --heap using the specified DataHeap.java")
    mode.add_argument("--capture-heap", action="store_true", help="compile records 1 through 14 without launching Java")
    parser.add_argument("--air-runtime", type=Path, default=ROOT/"vendor/air",
                        help="AIR source tree providing the Java runtime")
    parser.add_argument("--tables", action="store_true", help="extend the ordered heap run through compiled date/charset tables")
    parser.add_argument("--strings", action="store_true", help="bind the real static data and continue through the later scalar tables")
    parser.add_argument("--task-init", action="store_true", help="run the actual TaskInit boot record")
    parser.add_argument("--compiler-init", action="store_true", help="run CmpLoadDefines and CmpFillTables in Adam and compare guest data against native")
    parser.add_argument("--compiler-tables", action="store_true", help="continue on the same live task through both fonts and the compiler metadata tables")
    parser.add_argument("--second-task", action="store_true", help="schedule a second real HolyC task after the boot TaskInit")
    parser.add_argument("--live-compiler", type=Path, nargs=2, metavar=("LIB", "BOOT"),
                        help="also compile a child entry with the opt-in native compiler inside this JVM process")
    parser.add_argument("--mouse", action="store_true", help="bind the original HMSSet4 callback and validate native SDL event translation")
    parser.add_argument("--keyboard", action="store_true", help="bind the original KBCb guest callback and verify live guest FIFO input")
    parser.add_argument("--bundle", type=Path, help="write the verified JVM-only boot to a new executable .jar")
    parser.add_argument("--kmain", action="store_true", help="execute original KMain against Java platform services")
    parser.add_argument("--prompt", action="store_true", help="run the live HolyC terminal session after --kmain")
    parser.add_argument("--terminal", action="store_true", help="run a focused terminal task launched via the original guest key callback")
    parser.add_argument("--graphics", action="store_true", help="run the original HolyC graphics frame path")
    parser.add_argument("--doldoc", action="store_true", help="edit and save plain DolDoc on a temporary guest drive")
    parser.add_argument("--welcome", action="store_true", help="decode and open original formatted Doc/Start.DD")
    parser.add_argument("--guest-shell", action="store_true", help="bundle the original shell for the guest graphics desktop")
    args=parser.parse_args()
    if args.welcome and not args.doldoc:
        parser.error("--welcome requires --doldoc")
    if args.guest_shell and (not args.doldoc or not args.bundle):
        parser.error("--guest-shell requires --doldoc and --bundle")
    if args.doldoc and not args.graphics:
        parser.error("--doldoc requires --graphics")
    if args.graphics and (not args.kmain or args.prompt or args.terminal):
        parser.error("--graphics requires --kmain, without --prompt or --terminal")
    if args.terminal and not args.prompt:
        parser.error("--terminal requires --prompt")
    if args.prompt and (not args.kmain or args.live_compiler or len(args.jdk or []) > 1):
        parser.error("--prompt requires --kmain and at most one --jdk, without --live-compiler")
    if args.kmain and not args.mouse:
        parser.error("--kmain needs --mouse")
    if args.mouse and not args.keyboard:
        parser.error("--mouse needs --keyboard")
    if args.keyboard and not args.compiler_init:
        parser.error("--keyboard needs --compiler-init")
    if args.bundle and (not args.compiler_init or args.live_compiler or len(args.jdk or []) > 1):
        parser.error("--bundle needs --compiler-init, no --live-compiler, and at most one --jdk")
    if args.compiler_init and not args.compiler_tables:
        parser.error("--compiler-init needs --compiler-tables")
    if args.compiler_tables and not args.task_init:
        parser.error("--compiler-tables needs --task-init")
    if args.live_compiler and not args.second_task:
        parser.error("--live-compiler needs --second-task")
    if args.second_task and not args.task_init:
        parser.error("--second-task needs --task-init")
    if args.task_init and not args.strings:
        parser.error("--task-init needs --strings")
    if args.strings and not args.tables:
        parser.error("--strings needs --tables")
    if args.tables and (not args.run or not args.heap_source):
        parser.error("--tables needs --run and --heap (or --heap-source)")
    try:
        if args.inventory:
            data=inventory(args.inventory)
            describe(data)
        else:
            heap_source = args.heap_source.resolve(strict=True) if args.heap_source else None
            run(args.run,args.jdk,args.managed,args.air_runtime.resolve(strict=True),
                heap_source,args.capture_heap,args.tables,args.strings,args.task_init,args.second_task,args.live_compiler,args.compiler_tables,args.compiler_init,args.bundle,args.keyboard,args.mouse,args.kmain,args.prompt,args.terminal,args.graphics,args.doldoc,args.welcome,args.guest_shell)
    except (OSError,ValueError,struct.error,subprocess.SubprocessError) as e:
        raise SystemExit(str(e))
