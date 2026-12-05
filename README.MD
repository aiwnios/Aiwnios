
# Welcome to Aiwnios

Aiwnios is a HolyC compiler and runtime. This branch uses MIR by default
and retains Cranelift for supported native builds.

## Support on this branch

| Architecture | Target | Status |
|--|--|--|
| x86_64 | Linux, Windows, FreeBSD | Build targets; Linux and Win64 native regressions verified (Win64 under Wine) |
| aarch64 | Linux, FreeBSD | Build targets; Linux headless Talons verified under qemu-user |
| aarch64 | macOS (Apple Silicon) | MIR build cross-linked; native bootstrap and runtime not yet verified |
| riscv64 | Linux | MIR and Cranelift (RV64GC / LP64D), both verified under qemu-user |
| wasm64 | Web browser | MIR WebAssembly build |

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

# Future

I plan on adding something lit like an arm assembler from HolyC.

## Internals

In aiwnios,the secret sauce is in mainly in `*_backend.c`. There you will find the compiler.
I have gutted out the TempleOS expression parsing code and replaced it with calls to `__HC_ICAdd_XXXXX`
 which will be used in `*_backend.c`. There is a super assembler in `*_asm.c` 
 which you can use. Look at `ffi.c` to see how its used.

**THIS COMPILER USES REVERSE POLISH NOTATION**. And statements are reversed too so
the last statement is at `head->base.next` and the first one ends at `head->base.last`.
Email *nrootconauto@gmail.com* for more info(I hear my code is unreadable so I will stop
explaining here). 

## Sockets

Aiwnios comes with a sockets API.

Here is a simple server for you to play with until Nroot documents the Sockets API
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

## Extending Aiwnios
### Make an IC_intern
```c
_intern IC_SQR F64 Sqr(F64);
``` 
### Add IR_code in aiwn_lexparser.h/parser.c
`aiwn_lexparser.h`
```c
enum {
/*Insert new IR code here */
IC_GOTO,
//...
};
//Later
HC_IC_BINDINGH(HC_ICAdd_Sqr)
```

`parser.c`
```c
//Add this
HC_IC_BINDING(HC_ICAdd_Sqr, IC_SQR);
```
### Add entires for the IR code in frontend and backend

  Add entires in these functions
`parser.c`
```c
CRPN *ICFwd(CRPN *rpn) {
   //...
   case IC_SQR:
	goto unop;
   //...
}
CRPN *ParserDumpIR(CRPN *rpn, int64_t indent) {
	//...
	case IC_SQR:
	printf("`2");
	//...
}
int64_t DolDocDumpIR(char *to, int64_t len, CRPN *rpn) ;
int64_t AssignRawTypeToNode(CCmpCtrl *ccmp, CRPN *rpn) {
	//...
	case IC_SQR:
    AssignRawTypeToNode(ccmp, rpn->base.next);
    //Is a F64,use HashFind
    rpn->ic_class = HashFind("F64", Fs->hash_table, HTT_CLASS, 1);
    return rpn->raw_type = rpn->ic_class->raw_type;
    break;
	//...
}
```

`x86_64_backend.c`
```c
static int64_t SpillsTmpRegs(CRPN *rpn) {
	//...
	case IC_POS:
	case IC_SQR:
	//....
}
static int64_t PushTmpDepthFirst(CCmpCtrl *cctrl, CRPN *r, int64_t spilled) {
	//...
	  case IC_SQR:
    goto unop;

	//...
}
static void SetKeepTmps(CRPN *rpn) {
	//...
	case IC_POS:
	case IC_SQR: //Is a unop
	//... 
}
static int64_t __OptPassFinal(...) {
	case IC_SQR:
	next = ICArgN(rpn, 0);
    code_off = __OptPassFinal(cctrl, next, bin, code_off);
    code_off=PutICArgIntoReg(cctrl,&next->arg,RT_F64,0,bin,code_off); //Fallback to reg 0
    if(rpn->res.mode==MD_REG) {
		AIWNIOS_ADD_CODE(ARM_fmulReg(rpn->res.reg,next->arg.reg,next->arg.reg));
	} else {
		tmp.mode=MD_REG;
		tmp.raw_type=RT_F64;
		tmp.reg=MFR(cctrl,0); //MAKE SURE TO MARK THE VARIABLE AS modified
		AIWNIOS_ADD_CODE(ARM_fmulReg(tmp.reg,rpn->res.reg,next->arg.reg,next->arg.reg));
		code_off=ICMov(cctrl,&rpn->res,&tmp,bin,code_off);//Move tmp into result.
	}
    break;
}
```

`Src/AIWNIOS_CodeGen.HC`
```c
//At Start of file
#ifdef IMPORT_AIWNIOS_SYMS
import U8 *__HC_ICAdd_Sqr(U8 *);
#else
extern  U8 *__HC_ICAdd_Sqr(U8 *);
#endif
U8 *AiwniosCompile(CCmpCtrl *cc,I64 *res_sz=NULL,CDbgInfo **info) {
//...
    case IC_SQR:
	  new=__HC_ICAdd_Sqr(cc2);
	  break;
//...
}
```

`main.c`

```
static int64_t STK___HC_ICAdd_Sqr(int64_t *stk) {
  return (int64_t)__HC_ICAdd_Sqr((CCodeCtrl *)stk[0]);
}
// main()
PrsAddSymbol("__HC_ICAdd_Sqr", STK___HC_ICAdd_Sqr, 1);
```
## Credits

- [argtable3](https://github.com/argtable/argtable3)
- [Cmake architecture detector by axr](https://github.com/axr/solar-cmake/blob/master/TargetArch.cmake)
- [Xbyak Arm assembler](https://github.com/fujitsu/xbyak_aarch64)
- [sdl2-cmake-modules](https://github.com/aminosbh/sdl2-cmake-modules)
- [AArch64-Encodung](https://github.com/CAS-Atlantic/AArch64-Encoding)

---

# Developer manual

If you want something saucier and want to understand the sauce, look at [the developer manual](DEVMAN.MD)

