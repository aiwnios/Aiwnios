#!/usr/bin/env python3
"""Catalog statically recoverable dependencies of the pinned desktop tour.

Direct names are checked in an actual native Aiwnios process. A text scan
cannot prove runtime support or resolve every generated command/include.
"""
import argparse
from collections import defaultdict, deque
from pathlib import Path, PurePosixPath
import re
import posixpath
import shutil
import subprocess
import tempfile

from run import HERE, ROOT, verify_upstream

TOKEN = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:(?:\\.)|[^"\\])*"|\'(?:(?:\\.)|[^\'\\])*\'', re.S)
CALL = re.compile(r'(?<![.>])\b([A-Za-z_]\w*)\s*\(')
IMPLICIT_CALL = re.compile(r"(?:^|[;\n])\s*([A-Za-z_]\w*)\s*(?=;)")
WORD = re.compile(r'\b[A-Z][A-Z_0-9]{2,}\b')
DECL = re.compile(r'(?m)^[ \t]*(?:(?:public|static|extern|import)[ \t]+)*(?:[A-Z][A-Za-z_0-9]*|void)[ \t]+\**([A-Za-z_]\w*)[ \t]*\(')
INCLUDE = re.compile(r'#include\s+"([^"]+)"')
FILECALL = re.compile(
    r'\b(AdamFile|TSFile|TSFileChar|FileRead|FileWrite|FileFind|FilesFind|DirMk|Del|IsFileZorNotZ|DocRead|DocWrite|ExeFile|Cd)\(\s*"([^"]+)"')
SKIP = {"if", "while", "for", "switch", "return", "sizeof", "offset", "U0", "Bool", "I64",
        "U64", "U8", "I8", "I16", "U16", "I32", "U32", "F64", "defined"}
LAYER = {"FindTaskByTitle": "TaskLookup.HC", "FindTaskRep": "TaskLookup.HC",
         "FindTaskCore": "TaskLookup.HC", "IsFileZorNotZ": "DiskExists.HC",
         "IsFile": "DiskExists.HC", "RandRange": "Random.HC", "DocComment": "DocComment.HC",
         "DocUnComment": "DocComment.HC", "SndWaveCtrlNew": "SndWave.HC",
         "SndWaveCtrlDel": "SndWave.HC", "SndWaveAddBuf": "SndWave.HC", "CPURep": "CpuReport.HC",
         **dict.fromkeys(("ArrayMAlloc", "ArrayCAlloc", "ArrayReAlloc", "ArraySize", "ArrayZero",
                          "ReAlloc"), "Arrays.HC")}
LOOKUP = re.compile(r'\b(?:HashFind|SndFunFind)\(\s*"([A-Za-z_]\w*)"')
TYPE = re.compile(r"\b(C[A-Z][A-Za-z]*[a-z][A-Za-z_0-9]*)\b")
FIELDS = re.compile(r"\b(gr|ms|ms_hard|god|cnts|keydev|kbd)\.([A-Za-z_]\w*)")


def parse(path):
    source = path.read_text(encoding="latin1")
    code = []
    strings = []
    offset = 0
    for m in TOKEN.finditer(source):
        value = m[0]
        code.append(source[offset:m.start()])
        code.append("".join("\n" if c == "\n" else " " for c in value))
        if value.startswith('"'):
            strings.append((m.start(), value[1:-1].replace(r'\"', '"').replace(r"\n", "\n")))
        offset = m.end()
    code.append(source[offset:])
    clean = "".join(code)
    # Keep actual source strings for includes/file calls, remove comments.
    no_comments = TOKEN.sub(lambda m: m[0] if m[0][0] in ('"', "'") else re.sub(r"[^\n]", " ", m[0]), source)
    own = set(DECL.findall(clean)) | set(re.findall(r'(?m)^\s*#define\s+(\w+)', clean))
    calls = defaultdict(set)
    constants = defaultdict(set)
    files = defaultdict(set)
    lookups = defaultdict(set)
    fields = defaultdict(set)

    def line(i):
        return source.count("\n", 0, i) + 1
    for m in CALL.finditer(clean):
        if m[1] not in own and m[1] not in SKIP:
            calls[m[1]].add(line(m.start()))
    for find in (WORD, TYPE):
        for m in find.finditer(clean):
            if m[0] not in own:
                constants[m[0]].add(line(m.start()))
    for m in FIELDS.finditer(clean):
        fields[m[0]].add(line(m.start()))
    for m in LOOKUP.finditer(no_comments):
        lookups[m[1]].add(line(m.start()))
    for m in INCLUDE.finditer(no_comments):
        files[("include", m[1])].add(line(m.start()))
    for m in FILECALL.finditer(no_comments):
        files[(m[1], m[2])].add(line(m.start()))
    for start, value in strings:
        # XTalk/User execute strings; normal status text is not source.
        prefix = no_comments[max(0, start - 500):start]
        prefix = re.sub(r'(?:"(?:\\.|[^"\\])*"\s*)+$', '', prefix)
        if not re.search(r"\b(?:User|XTalk(?:Wait)?)\(\s*(?:[^(),;]+,\s*)?$", prefix):
            continue
        for m in INCLUDE.finditer(value):
            files[("include command", m[1])].add(line(start))
        # Remove quoted paths before looking for calls in guest snippets.
        value = re.sub(r'"[^"\n]*"', '""', value)
        for find in (CALL, IMPLICIT_CALL):
            for m in find.finditer(value):
                if m[1] not in own and m[1] not in SKIP:
                    calls[m[1]].add(line(start))
    return calls, constants, files, own, lookups, fields


def resolve_asset(tree, source, raw):
    if "%" in raw or "$$" in raw or raw.startswith("~"):
        return []
    raw = raw.replace("\\", "/")
    rooted = raw.startswith(("::/", "/", "T:/"))
    rel = re.sub(r"^(?:::|T:)?/", "", raw)
    base = PurePosixPath(rel) if rooted else PurePosixPath(source).parent / rel
    result = []
    normalized = (posixpath.normpath(str(base)), posixpath.normpath(rel))
    for stem in dict.fromkeys(normalized):
        if stem in {".", ".."} or stem.startswith("../"):
            continue
        alternate = stem[:-2] if stem.lower().endswith(".z") else stem + ".Z"
        for path in dict.fromkeys((stem, alternate, stem + ".HC", stem + ".HC.Z")):
            if "*" in path or "?" in path:
                result.extend(str(f.relative_to(tree)) for f in tree.glob(path) if f.is_file())
            elif (tree / path).is_file():
                result.append(path)
    return list(dict.fromkeys(result))


def native_symbols(binary, boot, names):
    with tempfile.TemporaryDirectory(prefix="tink-symbols.") as out:
        drive = Path(out)
        for name in ("HCRT2.BIN", "HCRT2.DBG.Z"):
            shutil.copyfile(boot / name, drive / name)
        for name in ("Src", "God", "Doc"):
            (drive / name).symlink_to(ROOT / name, target_is_directory=True)
        code = '\n'.join(f'if (HashFind("{name}",Fs->hash_table,HTG_TYPE_MASK)) "PRESENT {name}\\n";'
                         for name in sorted(names))
        (drive / "Names.HC").write_text(code + '\n"NAMES_DONE\\n";\nExitAiwnios(0);\n')
        p = subprocess.run(["env", "LC_ALL=C", "SDL_VIDEODRIVER=dummy", "SDL_AUDIODRIVER=dummy",
                            binary, "-dc", "-t", ".", "Names.HC"], cwd=drive, capture_output=True,
                           timeout=40, check=True)
        if b"NAMES_DONE" not in p.stdout or b"ERROR:" in p.stdout + p.stderr:
            raise RuntimeError(p.stdout.decode("latin1") + p.stderr.decode("latin1"))
        return set(re.findall(rb"^PRESENT (\w+)$", p.stdout, re.M))


def definitions(tree, candidates):
    found = defaultdict(list)
    for p in sorted(tree.rglob("*")):
        if p.suffix.upper() not in {".HC", ".HH"}:
            continue
        try:
            t = p.read_text(encoding="latin1")
        except OSError:
            continue
        code = TOKEN.sub(lambda m: re.sub(r"[^\n]", " ", m[0]), t)
        for name in set(DECL.findall(code)) & candidates:
            found[name].append(str(p.relative_to(tree)))
        for name in set(re.findall(r'(?m)^\s*(?:#define|class)\s+(\w+)', code)) & candidates:
            found[name].append(str(p.relative_to(tree)))
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream", type=Path, required=True)
    parser.add_argument("--binary", type=lambda s: Path(s).resolve(strict=True), required=True)
    parser.add_argument("--boot", type=Path, required=True)
    args = parser.parse_args()
    up = args.upstream
    verify_upstream(up)
    entry = "Misc/OSTestSuite.HC"
    direct_calls, direct_words, _, _, direct_lookups, direct_fields = parse(up / entry)
    transitive = defaultdict(set)
    asset_rows = []
    q = deque([entry])
    seen = set()
    own = set()
    while q:
        path = q.popleft()
        if path in seen:
            continue
        seen.add(path)
        calls, _, files, local, _, _ = parse(up / path)
        own.update(local)
        if path != entry:
            for name in calls:
                transitive[name].add(path)
        for (kind, raw), lines in sorted(files.items()):
            matches = resolve_asset(up, path, raw)
            if path == entry or not matches:
                asset_rows.append((path, kind, raw, lines, matches))
            if kind in {"include", "include command", "AdamFile", "TSFile", "TSFileChar", "ExeFile"}:
                q.extend(p for p in matches if p.endswith(".HC"))
    names = set(direct_calls) | set(direct_words) | set(transitive) | set(direct_lookups)
    found = definitions(up, names)
    present = {b.decode("ascii") for b in native_symbols(args.binary, args.boot, names)}
    def origin(name):
        files = sorted(set(found.get(name, ())))
        return (", ".join(files[:5]) + (f" and {len(files) - 5} more" if len(files) > 5 else "")
                or "no literal declaration found")
    print("# Tinkwanios desktop dependency inventory\n")
    print(f"Source: pinned `{entry}` and {len(seen) - 1} reachable uncompressed source files. "
          "The direct calls/constants were looked up in an unmodified native Aiwnios Cranelift boot. "
          "Symbol presence does not prove compatible behavior. Strings containing guest source are included. "
          "Computed paths, indirect callbacks, compiled-out branches and opaque compressed source are not resolved.\n")
    print("## Direct callable names missing in stock Aiwnios\n")
    print("| Symbol | Suite lines | Upstream declarations | Status |\n|---|---|---|---|")
    for name in sorted(set(direct_calls) - present):
        location = ", ".join(map(str, sorted(direct_calls[name])))
        print(f"| `{name}` | {location} | {origin(name)} | " +
              (f"provided by `desktop/{LAYER[name]}`" if name in LAYER else
               "not linked in stock boot; assess before porting") + " |")
    print("\n## Direct callable names visible in the stock task hash\n")
    print(", ".join(f"`{x}`" for x in sorted(set(direct_calls) & present)) + ".\n")
    print("## Direct constant/type names missing in stock Aiwnios\n")
    for name in sorted(set(direct_words) - present):
        print(f"- `{name}`: line(s) {', '.join(map(str, sorted(direct_words[name])))}; {origin(name)}.")
    print("\n## Direct named dynamic lookups\n")
    for name in sorted(direct_lookups):
        lines = ', '.join(map(str, sorted(direct_lookups[name])))
        print(f"- `{name}`: line(s) {lines}; {'present' if name in present else 'not loaded'} "
              f"in stock task hash; {origin(name)}.")
    print("\n## Direct global-object member references\n")
    for field in sorted(direct_fields):
        lines = ', '.join(map(str, sorted(direct_fields[field])))
        print(f"- `{field}`: line(s) {lines}.")
    print("\n## Potentially missing transitive calls\n")
    print("These names occur in reached files and have upstream declarations. "
          "This list is inferred, not a series of runtime or compile failures.\n")
    for name in sorted(set(transitive) - present - set(direct_calls) - own):
        if name in found:
            status = f" Provided by `desktop/{LAYER[name]}`." if name in LAYER else ""
            print(f"- `{name}`: used by {', '.join(sorted(transitive[name]))}; declared in {origin(name)}.{status}")
    print("\n## Direct literal file and source dependencies\n")
    print("| Suite lines | Kind | Guest reference | Matches in pinned tree |\n|---|---|---|---|")
    for path, kind, raw, lines, matches in asset_rows:
        if path == entry:
            print(f"| {', '.join(map(str, sorted(lines)))} | {kind} | `{raw}` | "
                  f"{', '.join(matches) or 'generated, dynamic, or unresolved'} |")
    print("\n## Unresolved references in reached source\n")
    for path, kind, raw, lines, matches in asset_rows:
        if path != entry and not matches:
            print(f"- `{path}:{min(lines)}` {kind}: `{raw}`.")
    print("\n## Reachable uncompressed source files\n")
    print("\n".join(f"- `{path}`" for path in sorted(seen - {entry})))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
