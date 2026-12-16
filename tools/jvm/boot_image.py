"""Publish a verified, JVM-only boot fixture as a self-contained Java archive."""

import os
from pathlib import Path
import re
import subprocess
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile

from . import ROOT


def emit(java, output, classes, args, startup_flags, checked):
    output = output.absolute()
    if output.suffix != ".jar" or not output.parent.is_dir():
        raise ValueError("--bundle requires a .jar path in an existing directory")
    args = list(args)
    args[14] = "@tables"
    properties = dict(item[2:].split("=",1) for item in startup_flags if item.startswith("-D"))
    if ("hcrt.compilerRecords" not in properties or len(properties) != len(startup_flags) or
            properties.keys() - {"hcrt.compilerRecords", "hcrt.keyboardRecord", "hcrt.mouseRecord", "hcrt.kmain", "hcrt.prompt", "hcrt.terminal", "hcrt.graphics", "hcrt.doldoc", "hcrt.doldocWelcomeProof", "hcrt.guestShellBundled"}):
        raise ValueError("Missing or invalid compiled startup calls in standalone image")
    prompt = properties.get("hcrt.prompt") == "true"
    terminal = properties.get("hcrt.terminal") == "headless"
    guest_shell = properties.get("hcrt.guestShellBundled") == "true"
    input_command = None
    if prompt or guest_shell:
        from .prompt_start import SMOKE_COMMAND, resources, verify_smoke
        if prompt and not terminal: input_command = SMOKE_COMMAND
    with tempfile.TemporaryDirectory(prefix=".aiwn-jvm-image-", dir=output.parent) as work:
        d = Path(work)
        staged = d / "boot.jar"
        with ZipFile(staged, "x", ZIP_DEFLATED) as jar:
            jar.writestr("META-INF/MANIFEST.MF", "Manifest-Version: 1.0\r\nMain-Class: HcrtImageMain\r\n\r\n")
            jar.writestr("boot/arguments", "\n".join(args))
            jar.writestr("boot/compiler-records", properties["hcrt.compilerRecords"])
            if "hcrt.keyboardRecord" in properties:
                jar.writestr("boot/keyboard-record", properties["hcrt.keyboardRecord"])
            if "hcrt.mouseRecord" in properties:
                jar.writestr("boot/mouse-record", properties["hcrt.mouseRecord"])
            if properties.get("hcrt.kmain") == "true":
                jar.writestr("boot/kmain", "true")
            if prompt:
                jar.writestr("boot/prompt", "true")
            if guest_shell:
                jar.writestr("boot/guest-shell", "true")
                jar.write(classes/"ac-source.zip","boot/ac-source.zip")
                jar.write(ROOT/"Src/ACDefs.DATA","boot/ACDefs.DATA")
            if prompt or guest_shell:
                for path in resources(classes):
                    jar.write(path, str(path.relative_to(classes)))
            if terminal:
                jar.writestr("boot/terminal", "true")
            if properties.get("hcrt.graphics") == "true":
                jar.writestr("boot/graphics", "true")
            if properties.get("hcrt.doldoc") == "true":
                jar.writestr("boot/doldoc", "true")
            if properties.get("hcrt.doldocWelcomeProof") == "true":
                jar.write(classes/"boot/Start.DD","boot/Start.DD")
                if not (prompt or guest_shell):
                    for path in sorted((classes/"lex-tables").glob("*.bin")):
                        jar.write(path,str(path.relative_to(classes)))
            jar.write(classes / "tables.txt", "boot/tables.txt")
            if properties.get("hcrt.graphics") == "true":
                jar.write(classes / "hcrt-music.bin", "hcrt-music.bin")
                jar.write(classes / "sprite-curves.bin", "sprite-curves.bin")
            if os.environ.get("AIWN_JVM_BUNDLE_ASSETS") == "1":
                drive_zip = d / "drive-t.zip"
                with ZipFile(drive_zip, "w", ZIP_DEFLATED) as dz:
                    for top in ("Src", "Doc", "God", "Demo", "Apps", "AiwniosHelp", "Community", "PersonalMenu.DD", "AfterEgypt", "HSNotes.DD"):
                        src = ROOT / top
                        if src.is_file():
                            dz.write(src, top)
                        elif src.is_dir():
                            for item in sorted(src.rglob("*")):
                                if item.is_file() and not item.name.endswith(".swp"):
                                    dz.write(item, str(item.relative_to(ROOT)))
                jar.write(drive_zip, "boot/drive-t.zip")
            for path in sorted(classes.glob("talons-bitmap-*.bin")):
                jar.write(path,path.name)
            for cls in sorted(classes.rglob("*.class")):
                jar.write(cls, str(cls.relative_to(classes)))
        # The archive must run from an empty directory with no native binary
        # on PATH, no lookup of the project sources and native access denied.
        sandbox = d / "run"
        sandbox.mkdir()
        options = [java, "--illegal-native-access=deny", "-Xverify:all", "-jar", staged]
        if terminal:
            options.append("--terminal-test")
        elif prompt:
            options.append("--prompt")
        else:
            options.append("--self-test")
        run = subprocess.run(options,cwd=sandbox, env={"PATH": "", "LC_ALL": "C"},
                             check=True, timeout=60, text=True, capture_output=True, input=input_command)
        if prompt and not terminal:
            verify_smoke(run.stdout)
        proof = r"^(?:boot-(?:def|cmp|misc|key|keyboard|mouse|mouse-sdl|kmain|prompt|terminal|graphics|graphics-frame|graphics-manager|graphics-jobs|graphics-menu|graphics-circle|graphics-raster3d|graphics-sprite|graphics-mesh|graphics-device|doldoc-write|doldoc-key|doldoc-style|doldoc-open)|task-(?:second|yield|spawn)|JVM HCRT initializers:) [^\r\n]+$"
        if re.findall(proof, run.stdout, re.M) != re.findall(proof, checked, re.M):
            raise ValueError("Standalone boot differs from the checked JVM transcript")
        os.link(staged, output)
    print(f"Standalone JVM boot image verified with native access denied: {output} ({output.stat().st_size} bytes)")
