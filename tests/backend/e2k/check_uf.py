#!/usr/bin/env python3
"""Check the real e2k Uf, Un and DisasOpc against native code and fixed SDK packets.

Run after -db: python3 check_uf.py /path/to/aiwnios --hcrt /path/to/HCRT2.BIN
Optional AIWN_TEST_RUNNER supplies a command prefix for cross-toolchain testing.
No code from the MCST packet oracle is executed.
"""
import argparse
import os
from pathlib import Path
import re
import resource
import shlex
import shutil
import struct
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
PACKET = re.compile(r"^  \+0x([0-9A-F]+) 0x([0-9A-F]+) \{ ; (\d+) bytes "
                    r"HS=([0-9A-F]{8}) ALS=([0-9A-F]{2}).*?\n(.*?)^  \}$",
                    re.M | re.S)


def check(ok, message, text=""):
    if not ok:
        raise SystemExit(f"{message}\n{text[-2500:]}")


def require(text, *tokens):
    for token in tokens:
        check(token in text, f"missing {token!r}", text)


def part(output, name):
    marker = f"BEGIN:{name}\n"
    require(output, marker)
    return output.split(marker, 1)[1].split("BEGIN:", 1)[0]


def listing(text, name=None, oracle=None):
    """Check every decoded length, channel mask, printed PC and branch label."""
    if name:
        require(text, f"{name}:\n", ".L0000:\n")
    check("malformed" not in text and "unrecognized" not in text and
          ".word" not in text, f"unrecognized syllable in {name}", text)
    packets = PACKET.findall(text)
    check(packets and len(packets) == text.count(" bytes HS="),
          f"unbalanced issue groups in {name}", text)
    base = int(packets[0][1], 16)
    pos = 0
    starts = set()
    for off, pc, length, hs, channels, body in packets:
        starts.add(pos)
        size = int(length)
        word = int(hs, 16)
        check(int(off, 16) == pos and int(pc, 16) == base + pos and
              size == 8 * (1 + ((word >> 4) & 7)), "wrong packet PC or size", text)
        if oracle is not None:
            check(struct.unpack_from("<I", oracle, pos)[0] == word,
                  f"HS differs from MCST at {pos:x}", text)
        expected = [str(i) for i in range(6) if word & (1 << (26 + i))]
        check(int(channels, 16) == word >> 26 and
              re.findall(r"; ALS([0-5])=", body) == expected,
              "missing, reordered or invented channel", body)
        pos += size
    labels = [int(x, 16) for x in re.findall(r"^\.L([0-9A-F]+):", text, re.M)]
    refs = {int(x, 16) for x in re.findall(r" \.L([0-9A-F]+)", text)}
    check(len(labels) == len(set(labels)) and refs <= set(labels) <= starts,
          f"non-packet or dangling label in {name}", text)
    if name:
        require(text, f"Code Size:{pos:04X}\n")
    if oracle is not None:
        check(pos == len(oracle), "trailing SDK packets dropped", text)
    return pos


def source_names(out, hcrt, module=None):
    """Only materialized source labels belong on actual public packet entries."""
    for name, live in (("UfNamedGoto", {"Again", "Advance", "OddValue", "TooSmall"}),
                       ("UfSumDo", {"RepeatSum", "Done"}), ("HashFind", {"pass"})):
        text = part(out, name)
        offsets = {}
        image = hcrt if name == "HashFind" else module
        code = None
        if image is not None:
            patch = struct.unpack_from("<Q", image, 16)[0]
            key = name.encode() + b"\0"
            header = image.index(key, patch)
            kind, start, size = struct.unpack_from("<BII", image, header - 9)
            check(kind == 37 and start + size <= patch - 32,
                  f"invalid labelled export for {name}")
            code = image[32 + start:32 + start + size]
            cur = header + len(key)
            limit = cur + 4 + struct.unpack_from("<I", image, cur)[0]
            check(cur + 4 < limit <= len(image), f"invalid label table for {name}")
            cur += 4
            while cur < limit:
                offset = struct.unpack_from("<I", image, cur)[0]
                end = image.index(b"\0", cur + 4, limit)
                label = image[cur + 4:end].decode()
                check(label and label not in offsets and offset < size and not offset % 8,
                      f"invalid {name} label {label!r}")
                offsets[label] = offset
                cur = end + 1
            check(offsets.keys() == live, f"wrong source labels in {name}: {offsets}")
        listing(text, name, code)
        matches = re.findall(r"^(\w+):\n\.L([0-9A-F]+):\n", text, re.M)
        shown = {label: int(off, 16) for label, off in matches if label != name}
        check(shown.keys() == live and (not offsets or offsets == shown) and
              "Gone" not in text and "DeadAfterReturn" not in text,
              f"wrong surviving labels for {name}: {shown}, packed={offsets}", text)
        for label, offset in shown.items():
            require(text, f".L{offset:04X} <{name}::{label}>")
        for off, label in re.findall(r"\.L([0-9A-F]+) <" + name + r"::(\w+)>", text):
            check(shown.get(label) == int(off, 16), f"misdirected {name}::{label}", text)


def check_jit(out, hcrt):
    require(out, "UF_PROBE=30", "PASS: JIT e2k Uf")
    names = ("UfProbe", "UfBranchLoop", "UfExternal", "UfPooledText",
             "SqrI64", "tS", "__GetTicksHP")
    for name in names:
        listing(part(out, name), name)
    probe = part(out, "UfProbe")
    require(probe, "<UfNamedCallee>", "%ctpr1", "setwd", "%pred", "ipd ")
    check("<UfProbe+0x" in probe or " ? %pred" in probe or " ? ~%pred" in probe,
          "expected branch target or predicated if-conversion in UfProbe", probe)
    loop = part(out, "UfBranchLoop")
    require(loop, "ibranch .L", " ? %pred", "<UfBranchLoop+0x")
    require(part(out, "UfExternal"), "<__GetTicksHP>", "<uf_global>")
    require(part(out, "tS"), "<__GetTicksHP@slot>")
    require(part(out, "__GetTicksHP"), "; native __GetTicksHP at ",
            "<air_e2k_native_thunk>", "<__GetTicksHP>")
    require(part(out, "Handwritten"), "; native AIWNIOS_SetJmp at ")
    require(part(out, "Missing"), "no text extent for 'MissingFunctionOfE2k'")
    check(" bytes HS=" not in part(out, "Handwritten") + part(out, "Missing"),
          "guest bytes guessed from an unknown extent", out)
    source_names(out, hcrt)
    print("PASS: JIT source labels, HCRT imports, globals and native thunks", flush=True)


def check_aot(out, image, hcrt):
    require(out, "UF_AOT_PROBE=30", "PASS: AOT e2k Uf")
    patch = struct.unpack_from("<Q", image, 16)[0]
    for name in ("UfAotProbe", "UfAotImport", "UfAotPool"):
        text = part(out, name)
        end = image.index(name.encode() + b"\0", patch)
        kind, start, size = struct.unpack_from("<BII", image, end - 9)
        check(kind == 36 and start + size <= patch - 32,
              f"invalid sized text export for {name}")
        # Relocations may change literals but cannot move packet headers.
        listing(text, name, image[32 + start:32 + start + size])
    aot_probe = part(out, "UfAotProbe")
    require(aot_probe, "<UfAotCallee@slot>")
    check("<UfAotProbe+0x" in aot_probe or " ? %pred" in aot_probe or " ? ~%pred" in aot_probe,
          "expected branch target or predicated if-conversion in UfAotProbe", aot_probe)
    require(part(out, "UfAotImport"), "<__GetTicksHP@slot>")
    source_names(out, hcrt, image)
    print("PASS: fresh AOT labels, named slots, HCRT with no debug file", flush=True)


def check_oracle(out, data, packed=False):
    text = part(out, "oracle")
    listing(text, oracle=data)
    require(text, "setwd wsz=50, nfx=0, dbl=1", "setbn rbs=32, rsz=17, rcur=0",
            "getsp,0 _f16s,_lts1hi 0xFFF0, %dr8", "return %ctpr3", "ipd 2",
            "disp %ctpr1, .L0070", "movtd,0 %dr1, %ctpr2",
            "ct %ctpr2 ? %pred4", "ibranch .L0030 ? ~%pred7",
            "sdisp %ctpr2, 0x1F", "nop 4", "ibranch .L0080 ? %MLOCK",
            "ldd,0,sm [%dr13 + 0x0], mas=0x3, %dr16",
            "std,2 %dr17, [%dr13 + 0x0], mas=0x2",
            "addd,0,sm %dr0, %dr1, %dr3 ? %pred5",
            "subd,1 %dr2, 0x7, %dr0 ? ~%pred5",
            "merged,3 %dr1, %dr2, %dr0, ~%pred2",
            "cmpedb,0 %dr0, %dr1, %pred3", "rrd,0 %ip, %dr1",
            "ldqp,2 [%dr1 + 0x0], %qpr3", "ALES2=02C0", "ALES5=02C0",
            "stqp,5 %qpr4, [%dr2 + 0x0], mas=0x20",
            "qppackdl,0 %dr0, %dr1, %qpr2", "qpswitchd,4 %qpr3, %qpr4",
            "pref %ipr7, disp=0x11, ipd=1", "pref %ipr1, disp=0xFFFFFF, ipd=0")
    if packed:
        require(text, "qpaddb,0 %qpr16, %qpr18, %qpr20",
                "qpaddh,3 %qpr17, %qpr19, %qpr21")
    require(part(out, "short"), "malformed or truncated packet (15 bytes left)")
    require(part(out, "unknown"), ".word 0x7FC0C080 ; ALS0", "    nop\n")
    require(part(out, "interior"), "disp %ctpr1, 0x")
    check(".L0008" not in part(out, "interior"), "label invented inside packet", out)
    require(part(out, "legacy"), "disp %ctpr1, 0x", "PASS: oracle e2k Uf")
    print("PASS: MCST v5 VLIW packets, predicates, MAS, ALES and clipping", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--hcrt", type=Path, required=True)
    parser.add_argument("--packed-oracle", action="store_true",
                        help="include v5 QP arithmetic from the experimental packed build")
    args = parser.parse_args()
    command = [*shlex.split(os.environ.get("AIWN_TEST_RUNNER", "")),
               str(args.binary.resolve(strict=True)), "-dFc"]
    env = dict(os.environ, AIWN_BLOCK_STRICT="1", AIWN_BLOCK_BACKEND="1",
               SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    for key in ("AIWN_BOOT_OVERRIDE", "AIWN_DUMP_IR", "AIWN_DUMP_IR_FN"):
        env.pop(key, None)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    with tempfile.TemporaryDirectory(prefix="aiwn-e2k-uf-") as work:
        where = Path(work)
        hcrt = args.hcrt.resolve(strict=True)
        for file in (hcrt, hcrt.with_name("HCRT2.DBG.Z")):
            shutil.copyfile(file, where / file.name)
        shutil.copytree(ROOT / "Src", where / "Src",
                        ignore=shutil.ignore_patterns("STAGE1.HC", "*.BIN", "*.BIN.Z"))
        for name in ("Doc", "God"):
            if (ROOT / name).is_dir():
                (where / name).symlink_to(ROOT / name, target_is_directory=True)

        def run(name, source=None):
            if source is None:
                source = (HERE / name).read_text()
            (where / name).write_text(source)
            result = subprocess.run([*command, name], cwd=where, env=env, timeout=300,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, errors="replace")
            check(result.returncode == 0 and not any(s in result.stdout for s in
                  ("ERROR:", "Unresolved Reference:", "AIR backend:", "ERR:")),
                  f"{name} status={result.returncode}", result.stdout)
            return result.stdout

        require(run("native_names.HC"), "E2K_NATIVE_NAMES_PASS")
        boot = hcrt.read_bytes()
        shutil.copyfile(HERE / "uf_labels.HH", where / "uf_labels.HH")
        check_jit(run("uf.HC"), boot)
        shutil.copyfile(HERE / "uf_module.HC", where / "Module.HC")
        require(run("Build.HC", 'if (Cmp("Module.HC",NULL,"Module.BIN")) '
                    'ExitAiwnios(83);\nExitAiwnios(0);\n'), "Errs:0")
        # A labelled boot export must not depend on a separate line map.
        (where / "HCRT2.DBG.Z").unlink()
        check_aot(run("uf_load.HC"), (where / "Module.BIN").read_bytes(), boot)
        words = [int(w, 16) for line in (HERE / "uf_packets.hex").read_text().splitlines()
                 for w in line.partition("#")[0].split()]
        if args.packed_oracle:
            # One independent MCST gas dual-issue packet. Check both clusters
            # and all three QP operand widths in HolyC's textual decoder.
            words.extend((0x24900012, 0x48909294, 0x49919395, 0x02C002C0))
        data = struct.pack(f"<{len(words)}I", *words)
        (where / "Oracle.raw").write_bytes(data)
        check_oracle(run("uf_oracle.HC"), data, args.packed_oracle)


if __name__ == "__main__":
    main()
