#!/usr/bin/env python3
"""Port of the multi-architecture HolyC test suite (tests/t/*.HC) to the JVM runtime.

Runs every portable test in tests/t/ on both native Aiwnios and the standalone
AiwniosGraphics.jar (with --illegal-native-access=deny -Xverify:all) and checks
exact line-for-line output parity, plus JVM-specific Net* TCP/UDP/DNS, Uf(),
and WinMgr checks.
"""
import argparse
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[3]

# Tests that require native-only features (explicit hardware bounds-check trap,
# multi-core OS threads, or raw escaping local-frame pointer alias &f -> I64*).
SKIP_TESTS = {
    "regvar_r10r11.HC",
    "t_bounds_check.HC",
    "t_mp_threads.HC",
    "t70_lit6.HC",   # intentionally takes escaping pointer p=&f to local F64
}

# t01_arith.HC uses internal alias I64i; t125_cp437.HC uses raw CP437 byte 0xE3 (pi).
NATIVE_FILTER = re.compile(r"WARNING:|ERROR: File not found|Fun header args|^\s*$")


def run_native(native: pathlib.Path, boot: pathlib.Path, test_file: pathlib.Path, stage: pathlib.Path) -> list[str]:
    dst = stage / test_file.name
    shutil.copyfile(test_file, dst)
    env = os.environ.copy()
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    proc = subprocess.run(
        [str(native), "-c", "-t", str(stage), test_file.name],
        capture_output=True,
        timeout=10,
        env=env,
    )
    text = (proc.stdout + proc.stderr).decode("latin1")
    out = []
    for line in text.splitlines():
        if NATIVE_FILTER.search(line):
            continue
        if re.match(r"^[0-9.]+s ans", line):
            continue
        if "ERROR: Undefined identifier at" in line:
            out.append("Compiler: Undefined identifier at")
            continue
        out.append(line.rstrip())
    return out


def run_jvm_session(jdk: pathlib.Path, oracle_cp: str, payload: bytes) -> tuple[int, list[str], str]:
    proc = subprocess.run(
        [
            str(jdk / "bin/java"),
            "-Djava.awt.headless=true",
            "--illegal-native-access=deny",
            "-Xverify:all",
            "-cp",
            oracle_cp,
            "aiwnios.runtime.PromptOracle",
            "--session",
        ],
        input=payload,
        capture_output=True,
        timeout=20,
    )
    text = proc.stdout.decode("latin1")
    lines = []
    for line in text.splitlines():
        cleaned = re.sub(r"^>+", "", line)
        if re.match(r"^[0-9.]+s ans", cleaned) or re.match(r"^session ", cleaned) or not cleaned.strip():
            continue
        lines.append(cleaned.rstrip())
    return proc.returncode, lines, proc.stderr.decode("latin1")


def check_net_and_uf_and_winmgr(jdk: pathlib.Path, oracle_cp: str) -> None:
    script = b"""
// 1. Net* DNS + UDP loopback + TCP loopback
U32 ip = NetIP4ByHost("127.0.0.1");
"net: ip=%08X\\n", ip;
I64 usrv = NetUDPSocketNew(4);
I64 ucli = NetUDPSocketNew(4);
CUDPAddr *saddr = NetUDPAddrNew("127.0.0.1", 49153, 4);
NetBindIn(usrv, saddr);
U8 *msg = "hello-udp";
NetUDPSendTo(ucli, msg, 9, saddr);
U8 *rbuf = CAlloc(32);
CUDPAddr *from = NULL;
I64 got = NetUDPRecvFrom(usrv, rbuf, 31, &from);
"net: udp=%d %s\\n", got, rbuf;
if (from) NetUDPAddrDel(from);
NetUDPAddrDel(saddr);
NetClose(ucli);
NetClose(usrv);

I64 tsrv = NetSocketNew(4);
I64 tcli = NetSocketNew(4);
CNetAddr *taddr = NetAddrNew("127.0.0.1", 49154, 4);
NetBindIn(tsrv, taddr);
NetListen(tsrv, 4);
NetConnect(tcli, taddr);
I64 tacc = NetAccept(tsrv, NULL);
I64 w = NetWrite(tcli, "hello-tcp", 9);
MemSet(rbuf, 0, 32);
I64 r = NetRead(tacc, rbuf, 31);
"net: tcp=%d/%d %s\\n", w, r, rbuf;
NetShutdown(tcli);
NetClose(tcli);
NetClose(tacc);
NetClose(tsrv);
NetAddrDel(taddr);
Free(rbuf);

// 2. Uf() human-readable JVM bytecode disassembly
I64 DoubleIt(I64 x) { return x * 2; }
Uf("DoubleIt");
Uf("Beat");

// 3. WinMgr headless calls
WinBorder(TRUE);
WinHorz(1, 40);
WinVert(1, 20);
WinToTop(Fs);
WinZBufUpdate;
WinCalcIdles;
WinMsUpdate;
WinQueIPMsgs(FALSE);
WinRefocus(Fs);
WinMax;
WinTileHorz;
WinTileVert;
"winmgr: ok\\n";
"""
    rc, lines, err = run_jvm_session(jdk, oracle_cp, script)
    if rc != 0:
        raise AssertionError(f"Net/Uf/WinMgr check failed rc={rc}: {err[-800:]}")
    joined = "\n".join(lines)
    assert "net: ip=0100007F" in joined, f"Expected 127.0.0.1 in NetIP4ByHost, got:\n{joined}"
    assert "net: udp=9 hello-udp" in joined, f"Expected UDP loopback echo, got:\n{joined}"
    assert "net: tcp=9/9 hello-tcp" in joined, f"Expected TCP loopback echo, got:\n{joined}"
    assert "; jvm:" in joined and "DoubleIt(J)J" in joined and "lmul" in joined, f"Expected Uf(DoubleIt) bytecode:\n{joined}"
    assert "Beat()D" in joined and "BoundedLinks.allocateFrame" in joined, f"Expected Uf(Beat) bytecode:\n{joined}"
    assert "winmgr: ok" in joined, f"Expected WinMgr completion:\n{joined}"
    print("PASS jvm_net_uf_winmgr (DNS, UDP+TCP loopback, Uf() bytecode, WinMgr)")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("jar", type=pathlib.Path)
    parser.add_argument("--native", type=pathlib.Path, required=True)
    parser.add_argument("--boot", type=pathlib.Path, required=True)
    parser.add_argument("--jdk", type=pathlib.Path, required=True)
    args = parser.parse_args()

    jar = args.jar.resolve(strict=True)
    native = args.native.resolve(strict=True)
    boot = args.boot.resolve(strict=True)
    jdk = args.jdk.resolve(strict=True)

    with tempfile.TemporaryDirectory(prefix="aiwn-jvm-suite-") as tmp:
        work = pathlib.Path(tmp)
        oracle_dir = work / "oracle"
        oracle_dir.mkdir()
        subprocess.run(
            [str(jdk / "bin/javac"), "--release", "24", "-cp", str(jar), "-d", str(oracle_dir),
             str(ROOT / "tests/backend/jvm/prompt/PromptOracle.java")],
            check=True,
        )
        oracle_cp = f"{oracle_dir}:{jar}"

        # Stage native drive once
        stage = work / "native-drive"
        stage.mkdir()
        for f in ("HCRT2.BIN", "HCRT2.DBG.Z"):
            shutil.copyfile(boot / f, stage / f)
        for d in ("Src", "Doc", "God"):
            if (boot / d).exists():
                (stage / d).symlink_to((boot / d).resolve())

        tests = sorted((ROOT / "tests/t").glob("t*.HC"))
        tests.append(ROOT / "tests/backend/jvm/prompt/Scheduler.HC")
        passed = 0
        failures = []
        for test_file in tests:
            if test_file.name in SKIP_TESTS:
                continue
            raw = test_file.read_bytes()
            # Remove ExitAiwnios(0); so PromptOracle finishes the session cleanly
            jvm_payload = re.sub(rb"ExitAiwnios\([^)]*\)\s*;", b"", raw)
            # t01_arith.HC uses internal alias I64i; t125_cp437.HC uses raw CP437 pi (0xE3)
            if test_file.name == "t01_arith.HC":
                jvm_payload = jvm_payload.replace(b"I64i", b"I64")
            elif test_file.name == "t125_cp437.HC":
                jvm_payload = jvm_payload.replace(b"\xe3", b"3.141592653589793")

            nat_lines = run_native(native, boot, test_file, stage)
            rc, jvm_lines, err = run_jvm_session(jdk, oracle_cp, jvm_payload + b"\n")
            if rc == 0 and jvm_lines == nat_lines and len(nat_lines) > 0:
                print(f"PASS {test_file.name} ({len(jvm_lines)} lines matched native)")
                passed += 1
            else:
                print(f"FAIL {test_file.name} (rc={rc})")
                print(f"  NAT: {nat_lines[:4]}")
                print(f"  JVM: {jvm_lines[:4]}")
                if err.strip():
                    print(f"  ERR: {err.splitlines()[-3:]}")
                failures.append(test_file.name)

        check_net_and_uf_and_winmgr(jdk, oracle_cp)
        print(f"HolyC JVM differential suite: {passed}/{passed + len(failures)} tests matched native 100%")
        if failures:
            sys.exit(f"Failed tests: {', '.join(failures)}")


if __name__ == "__main__":
    main()
