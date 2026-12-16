"""Synthetic negative controls for audit_context.py. No target calls executed."""
import contextlib
import io
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from audit_context import API, CHAIN, FORBIDDEN, check_native_elf, check_plugin, check_strace


class ContextAuditTests(unittest.TestCase):
    def setUp(self):
        output = contextlib.redirect_stdout(io.StringIO())
        output.__enter__()
        self.addCleanup(output.__exit__, None, None, None)

    def test_api(self):
        for name in ("_setjmp", "__sigsetjmp", "__longjmp_chk", "getcontext",
                     "setcontext_e2k", "e2k_longjmp2", "__backtrace",
                     "pthread_cancel", "pthread_exit", "_Unwind_ForcedUnwind",
                     "fast_sys_getcontext", "fast_sys_set_return", "el_binary", "_sys_el_binary"):
            self.assertRegex(name, API)
        for name in ("air_e2k_guest_longjmp", "AIWNIOS_getcontext", "syscall"):
            self.assertIsNone(API.fullmatch(name))

    def test_chain(self):
        for name in ("%cr0.hi", "%cr1_lo", "%pcsp.lo", "%psp.hi", "%pshtp", "%pcshtp"):
            self.assertRegex(name, CHAIN)
        for name in ("%ip", "%pred1", "%ctpr3", "%lsr"):
            self.assertNotRegex(name, CHAIN)

    def test_native_elf(self):
        with TemporaryDirectory() as work:
            f = Path(work) / "probe.elf"
            ident = bytearray(64)
            ident[:7] = b"\x7fELF\x02\x01\x01"
            ident[18:20] = (175).to_bytes(2, "little")
            f.write_bytes(ident)
            check_native_elf(f)
            for x86 in (3, 62):
                ident[18:20] = x86.to_bytes(2, "little")
                f.write_bytes(ident)
                with self.assertRaisesRegex(ValueError, "no x86 translation"):
                    check_native_elf(f)

    def test_trace(self):
        finish = ["12  [ 300] exit_group(0) = ?", "12  [ 300] +++ exited with 0 +++"]
        check_strace(["12  [  4] write(1, \"setcontext()\",12) = 12",
                      "12  [228] e2k_syswork(0x8, ...) = 0"] + finish)
        for nr in FORBIDDEN:
            with self.assertRaises(ValueError):
                check_strace([f"12  [{nr}] syscall_0x{nr:x}(...) = -1"] + finish)
        for bad in ("12 [228] e2k_syswork(57, ...) = -1",
                    "12 [  4] fast_sys_getcontext(0) = -1",
                    "12 [231] exit_group(0) = ?", "12 [1] write(...) = 1",
                    "12 setcontext(0) = -1", "13 [4] --- SIGCHLD {} ---",
                    "12 [  6] +++ killed by SIGSEGV +++"):
            with self.assertRaises(ValueError):
                check_strace([bad] + finish)
        with self.assertRaises(ValueError):
            check_strace(finish[:1])

    def test_trace_interleaving(self):
        # A child can finish before clone returns. Another may be waiting in
        # futex at group exit, without ever issuing its own exit syscall.
        trace = [
            "12 [120] clone(... <unfinished ...>",
            "[pid 13] [228] e2k_syswork(8, ... <unfinished ...>",
            "[pid 13] [228] <... e2k_syswork resumed>) = 0",
            "13 [  1] exit(0) = ?",
            "13 [  1] +++ exited with 0 +++",
            "12 [120] <... clone resumed>) = 13",
            "12 [120] clone(...) = 14",
            "14 [248] futex(... <unfinished ...>",
            "12 [300] exit_group(0) = ?",
            "14 [248] <... futex resumed>) = ?",
            "14 [248] +++ exited with 0 +++",
            "12 [300] +++ exited with 0 +++",
        ]
        with contextlib.redirect_stdout(io.StringIO()) as output:
            check_strace(trace)
        self.assertIn("total=6, unique=5, cache flushes=1", output.getvalue())
        # Deleting any one record must invalidate the lifecycle, including
        # the worker's exit even when the main TID's clean exit remains.
        for i in range(len(trace)):
            with self.subTest(missing=i), self.assertRaises(ValueError):
                check_strace(trace[:i] + trace[i + 1:])
        check_strace(["[120] clone(...) = -1 ENOSYS", "[1] exit(0) = ?",
                      "[1] +++ exited with 0 +++"])
        check_strace(["[4] write(1, ...) = 1", "[4] --- SIGCHLD {} ---",
                      "[1] exit(0) = ?", "[1] +++ exited with 0 +++"])

    def test_trace_corrupt_lifecycle(self):
        start = ["12 [120] clone(...) = 13"]
        end = ["13 [4] +++ exited with 0 +++", "12 [300] exit_group(0) = ?",
               "12 [300] +++ exited with 0 +++"]
        pending = "13 [4] write(1, ... <unfinished ...>"
        resume = "13 [4] <... write resumed>) = 1"
        check_strace(start + [pending, resume] + end)
        for bad in ([resume], [pending], [pending, pending, resume],
                    [pending, "13 [4] write(1, ...) = 1", resume],
                    [pending, "12 [4] <... write resumed>) = 1"],
                    [pending, "13 [5] <... write resumed>) = 1"],
                    [pending, "13 [4] <... open resumed>) = 1"],
                    [pending, "13 [4] <... write resumed>"],
                    ["13 [4] write(1, ..."], ["13 [4] write(...) = 1", end[0]],
                    ["12 [120] fork() = 13", pending, resume]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                check_strace(start + bad + end)
        with self.assertRaises(ValueError):
            check_strace(start + end[1:])  # entire child missing
        with self.assertRaises(ValueError):
            check_strace(start + [pending, resume] + end + ["13 [4] write(...) = 1"])

    def test_plugin(self):
        end = ["air-e2k-audit nr 300 1", "air-e2k-audit end 2 0"]
        check_plugin(["guest output", "air-e2k-audit nr 4 1"] + end)
        check_plugin(["air-e2k-audit nr 228 1", "air-e2k-audit syswork 8 1"] + end)
        for nr in list(FORBIDDEN) + [228]:
            with self.assertRaises(ValueError):
                check_plugin([f"air-e2k-audit nr {nr} 1"] + end)
        for bad in ([], end, end[:1], ["air-e2k-audit nr 4 1"] + end + end,
                    ["air-e2k-audit nr 300 2", "air-e2k-audit end 2 1"]):
            with self.assertRaises(ValueError):
                check_plugin(bad)


if __name__ == "__main__":
    unittest.main()
