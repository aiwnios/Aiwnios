
# Welcome to Aiwnios

Aiwnios is a HolyC compiler and runtime. This branch uses **MIR** by default
and supports **Cranelift** (`-DAIWN_BACKEND=CRANELIFT`) across all native and
WebAssembly targets (except OpenBSD/NetBSD W^X, which require MIR's dual RX/RW
mapping).

## Support on this branch

| Architecture | Target | Backends | CI Verification |
|--|--|--|--|
| x86_64 | Linux (GCC & Clang + mold/lld LTO) | MIR, Cranelift | Bootstrap (`-db`), JIT arithmetic, multicore (`t_mp_threads.HC`), Rust unit tests |
| x86_64 | Windows (MinGW-w64) | MIR, Cranelift | Cross-build + Wine bootstrap (`-db`), JIT arithmetic, multicore |
| x86_64 | FreeBSD | MIR, Cranelift | Native VM bootstrap (`-db`), JIT arithmetic, multicore, Rust unit tests |
| aarch64 | Linux | MIR, Cranelift | Native arm64 bootstrap (`-db`), JIT arithmetic, multicore, Rust unit tests |
| aarch64 | macOS (Apple Silicon) | MIR, Cranelift | Native `macos-15` bootstrap (`-db`), JIT arithmetic, multicore, Rust unit tests |
| riscv64 | Linux (RV64GC / LP64D) | MIR, Cranelift | Cross-build + `qemu-riscv64` 2× bootstrap, ABI/AOT/atomics/multicore (`scripts/test-riscv64.sh`) |
| wasm64 | WebAssembly (Browser & Node.js) | MIR, Cranelift | Full 12-case headless Node.js suite + `jit-dispatch` + pixel `workloads` |
| x86_64 | OpenBSD, NetBSD (W^X) | MIR only | Dual RX/RW mapping (`AIWN_BACKEND=CRANELIFT` rejected at configure time) |

## Screenshot
<div align="center">
    <img src="img/scrot.png" alt="Aiwnios Screenshot" width="80%">
</div> <!-- whoever did the <center> was retarded, thats HTML3 (!) and only applies to text -->

## Building Aiwnios

### FreeBSD/Linux

To build Aiwnios, you will need a C/C++ toolchain, SDL2 development libraries and headers, and CMake. Link-time optimisation is on by default for every compiled target (`-DAIWN_LTO=OFF` disables it). GCC needs its LTO plugin; Clang needs LLD or mold (and uses full LTO). MSVC is not supported -- use clang-cl.

Build with the following after cloning:

```sh
# Build aiwnios
mkdir build;cd build;
cmake ..;
make -j$(nproc);
cd ..;

#Bootstrap the HCRT2.BIN to run it
./aiwnios -b;

#Run the HCRT2.BIN
./aiwnios; # Use -g or --grab-focus to grab the keyboard, -h for more options
```

If you want to create a cool package for your system, you can use [CPack](https://cmake.org/cmake/help/book/mastering-cmake/chapter/Packaging%20With%20CPack.html). Ill probably do this for you. The `cpack` is tested on Windows(NSIS). If you want to generate a FreeBSD `.pkg`,you'll need build cmake from source of FreeBSD because cpack has *experimental*  support for FreeBSD. Make sure you enable it.

### Windows 10/11

1. Install [msys2](https://msys2.org)
2. Run "MSYS2 MINGW64" (***MUST*** BE MINGW64)
3. `pacman -Sy git mingw-w64-x86_64-{gcc,SDL2,cmake}`
4. Clone this repository
5. Run the following after navigating to the directory
```
mkdir build
cd build
cmake ..
ninja
cd ..
```
5. You will see the `aiwnios` binary in the directory

### Windows 7

1. Download [WinLibs](https://winlibs.com/) and add to PATH: Make sure the mingw32/bin or mingw64/bin folder from the extracted download is in your PATH and its location doesn't contain any spaces
2. Download and extract devel mingw [SDL2](https://github.com/libsdl-org/SDL/releases)
3. Clone this repository and navigate to it
```
mkdir build
cd build
cmake -DSDL2_DIR=C:\Path\To\SDL2-devel-2.32.0-mingw\SDL2-2.32.0\x86_64-w64-mingw32\lib\cmake\SDL2 ..
ninja
cd ..
```
4. You will see the `aiwnios` binary in the directory

### Linux → Windows cross-compilation (mingw-w64 + Wine)

The C frontend, the Cranelift staticlib and the Win64 assembly shims can all be
cross-built from Linux. On Arch the toolchain is in `extra`:

```sh
sudo pacman -S mingw-w64-gcc mingw-w64-winpthreads wine
rustup target add x86_64-pc-windows-gnu
```

SDL2 for mingw is not in the Arch repos; grab the prebuilt
`SDL2-devel-<ver>-mingw.tar.gz` from the SDL releases page and extract it
somewhere. Then point the bundled toolchain file at its CMake config:

```sh
cmake -S . -B build-win \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake \
  -DAIWN_MINGW_SDL2_DIR=/path/to/SDL2-2.x.x/x86_64-w64-mingw32/lib/cmake/SDL2
cmake --build build-win
```

This produces `aiwnios.exe` in the repository root. The toolchain file sets
`AIWN_RUST_TARGET=x86_64-pc-windows-gnu`, so cargo builds the backend staticlib
for the same target as the C code; it also selects `x86_64-w64-mingw32-gcc` as
the ASM and C compiler and keeps host programs (cargo / wine) findable.

Copy `SDL2.dll` from the mingw SDL2 package's `bin/` directory next to
`aiwnios.exe`. The bootstrap targets run the freshly built `.exe` through Wine
automatically when cross-compiling. If you only need the binary (for example
while iterating on the port), pass `-DAIWN_SKIP_BOOTSTRAP=ON`.

To test the generated code under Wine:

```sh
export WINEPREFIX=$PWD/.wine WINEDEBUG=-all
wine aiwnios.exe -b                          # regenerate HCRT2.BIN with Win64 ABI
wine aiwnios.exe -c tests/t/t01_arith.HC     # JIT smoke test
```

### macOS (Apple Silicon)

Use a native arm64 shell with Xcode Command Line Tools and Homebrew's CMake
and SDL2. Build the MIR runtime, then bootstrap a fresh image on the Mac.
Do not reuse a Linux/AArch64 `HCRT2.BIN`: the Apple build keeps mutable
globals off the JIT pages.

```sh
brew install cmake sdl2
build="$PWD/build-macos"
cmake -S . -B "$build" -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DAIWN_BACKEND=MIR -DAIWN_SKIP_BOOTSTRAP=ON \
  -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$build" \
  -DCMAKE_PREFIX_PATH="$(brew --prefix sdl2)"
cmake --build "$build" --target aiwnios --parallel
bin="$build/aiwnios.app/Contents/MacOS/aiwnios"
stage=$(mktemp -d)
cp -R Src "$stage/"
ln -s "$PWD/God" "$stage/God"
(cd "$stage" && "$bin" -db)                    # expect Errs:0
cat > "$stage/smoke.HC" <<'EOF'
I64 G=40;
I64 Count() { static I64 n; n++; return G+n; }
I64 first=Count(), second=Count();
"JIT_WX:%d,%d\n", first, second;
ExitAiwnios;
EOF
"$bin" -dFc -t "$stage" smoke.HC               # expect JIT_WX:41,42
```

The arm64 Mach-O build was cross-linked on Linux against macOS SDK 14.5 and
SDL2 2.32.10. A native Mac is required to verify bootstrap, JIT execution,
and the SDL window; a successful cross-link does not verify those.

### Native regression tests

From the repository root:

```sh
./scripts/test-native.sh                    # clean MIR bootstrap, arithmetic JIT, multicore
./scripts/test-native.sh --talons           # SDL dummy-driver gameplay, no display or PNGs
./scripts/test-native.sh --talons-self-test # additionally check injected failure detection
./scripts/test-native.sh --workloads        # exact SDL pixels, editor, stock demos, utilities
./scripts/test-wasm.sh workloads            # same pixel oracle on Node canvas
```

The Talons regression checks rapid roll and pitch, consumed key messages,
completed frames, changing terrain pixels, Enter restart, and Escape.
It does not test physical keyboard mapping. For an existing target build,
including qemu-user and Wine invocations, see [tests/README.md](tests/README.md).

### Linux RISC-V cross-build (MIR or Cranelift + qemu-user)

The RV64 changes from `riscvport/head` and `riscv-cl/head` in the project
archive are integrated into this branch, including the follow-up AOT
relocation fix. The backends are the existing MIR and Cranelift generators.

Install a `riscv64-linux-gnu` C/C++ toolchain, qemu-user and RV64 SDL2.
Point CMake at the target SDL2 config and QEMU at the guest userspace:

```sh
SDL2_DIR=/path/to/rv64/lib/cmake/SDL2 \
QEMU_LD_PREFIX=/path/to/rv64/sysroot \
  ./scripts/test-riscv64.sh --backend MIR --talons
```

For Cranelift, first install the Rust target with
`rustup target add riscv64gc-unknown-linux-gnu` using the pinned toolchain,
then run the same command with `--backend CRANELIFT`. The two backends use
separate default build directories.

The script compiles this checkout, generates two fresh RV64 kernel images,
checks mixed and stack-passed arguments, inline assembly, AOT loading,
narrow and multicore atomics, and optionally runs the headless Talons suite. It prints
the log directory. On Debian with the guest libraries installed alongside
the host libraries, use `QEMU_LD_PREFIX=/` and
`RV64_GUEST_LIBS=/usr/lib/riscv64-linux-gnu:/lib/riscv64-linux-gnu`.
Do not reuse HCRT2.BIN from another architecture or checkout.

### WebAssembly

Build with a native C/C++ toolchain, CMake, SDL2 development headers, Python 3,
and Emscripten 7.0.1 (`scripts/build-wasm.sh` auto-sources `/etc/profile.d/emscripten.sh` if present):

```sh
./scripts/build-wasm.sh
./scripts/test-wasm.sh      # Headless 11-case Node.js test suite (no browser needed)
./scripts/serve-wasm.sh     # Serves http://127.0.0.1:8114/wasm/run.html
```

Open [the Aiwnios GUI](http://127.0.0.1:8114/wasm/run.html) in a browser with
memory64, multi-memory, threads, exnref, SIMD, tail calls and JSPI support. The
server sets COOP and COEP for shared memory, and opts in to Chromium's
JavaScript self-profiling API for `Prof` and `ProfRep`.

`scripts/build-wasm.sh` builds a slim ~1.7 MB `aiwnios.wasm` runtime, bootstraps
a single-module `HCRT2.BIN.gz` (~3.8 MB), and packs runtime assets (`Src/`, `Doc/`,
`Demo/`, `Community/`, `PersonalMenu.DD`) into `assets.pack.gz` (~21 MB). All
games compile on demand at runtime.

For full developer documentation, scripts, architecture, and roadmap, see **[docs/INDEX.md](docs/INDEX.md)**.

# TUI Mode

<div align="center">
    <img src="img/tui.png" alt="TUI Screenshot" width="80%">
</div> <!-- whoever did the <center> was retarded, thats HTML3 (!) and only applies to text -->

You can use the `--tui` to run a DolDoc enviroment in the terminal. ***Use `ExitAiwnios;` to leave.***

# AiwniosPack

  You can make a standalone exe with an application(on MingW64(not msys unless you want all the libraries)).
  
  It works by appending an HCRT2.BIN and RamDisk at the end of the executable. SDL on windows is statically linked by default.
  
  You will need to include the `Src` and `Doc`(For `/Doc/StandBy.DD` and friends.)  directories in your Aiwnios packages.
  
  Do something like this:

```c
DelTree("Root");
DirMk("Root");
CopyTree("Doc","Root/Doc");
CopyTree("Src","Root/Src");
AiwniosPack("a2.exe","Beep;\n","Root");
```

## Internals & Developer Manual

Aiwnios lowers HolyC from both the stage-0 C frontend (`c/parser.c`, `c/optpass.c`) and the self-hosted compiler (`Src/AIWNIOS_CodeGen.HC`) into a unified flat IR (`c/cir.h` / `CLFlatNode`), then compiles through `OptPassFinal()` → `CL_Compile()` into either:

- **MIR** (`c/backend.c`, `c/backend/*.inc`, `vendor/mir/` — strict C++17 with the Abseil aegraph mid-end), or
- **Cranelift** (`cranelift_backend/src/lib.rs`, `wasm_export.rs`).

See **[DEVMAN.md](DEVMAN.md)** for the complete compiler/runtime internals and guide to adding new `IC_*` opcodes, and **[docs/INDEX.md](docs/INDEX.md)** for build scripts, architecture notes, and benchmarks.

## Sockets

Aiwnios comes with a sockets API.

Here is a simple server for you to play with:
```c
U0 Main () {
  U8 buf[STR_LEN];
  I64 fd;
  I64 s=NetSocketNew;
  CNetAddr *addr;
  addr=NetAddrNew("127.0.0.1",8000);
  NetBindIn(s,addr);
  NetListen(s,4);
  while(TRUE) {
    if(-1==NetPollForRead(1,&s)) {
      Sleep(10); 
    } else {
      fd=NetAccept(s,NULL);
      while(-1==NetPollForRead(1,&fd))
        Sleep(10);
      buf[NetRead(fd,buf,STR_LEN)]=0;
      "GOT:%s\n",buf;
      NetClose(fd);
    }
    if(ScanKey)
     break;
  }
  NetClose(s);
  NetAddrDel(addr);
}
Main;
```

## Credits

- [MIR](https://github.com/vnmakarov/mir)
- [Cranelift](https://github.com/bytecodealliance/wasmtime/tree/main/cranelift)
- [Abseil](https://github.com/abseil/abseil-cpp)
- [mimalloc](https://github.com/microsoft/mimalloc)
- [argtable3](https://github.com/argtable/argtable3)
- [isocline](https://github.com/daanx/isocline)
- [Cmake architecture detector by axr](https://github.com/axr/solar-cmake/blob/master/TargetArch.cmake)
- [sdl2-cmake-modules](https://github.com/aminosbh/sdl2-cmake-modules)

