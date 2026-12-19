load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

"""Shared C/C++ compiler flags and rules mirroring CMakeLists.txt."""

# Common C warning suppressions and codegen flags from c/CMakeLists.txt (COMP_OPTS).
AIWN_CORE_COPTS = [
    "-Wstrict-prototypes",
    "-Werror-implicit-function-declaration",
    "-Wno-pointer-sign",
    "-fno-math-errno",
    "-fno-trapping-math",
    "-fno-exceptions",
    "-fno-omit-frame-pointer",
    "-fno-stack-protector",
    "-fno-unwind-tables",
    "-fno-asynchronous-unwind-tables",
    "-fno-strict-aliasing",
    "-Wnull-dereference",
    "-fvisibility=hidden",
    "-g3",
]

# Arch-specific C/C++ flags matching CMakeLists.txt and c/CMakeLists.txt.
AIWN_ARCH_COPTS = select({
    "//bazel:is_wasm": [
        "--target=wasm64",
        "-O3",
        # A `static` helper declared but never defined links as an undefined
        # symbol in WASM objects (e.g. a native-only tier bridge referenced
        # from shared lowering code), which only fails late in wasm-ld.
        "-Werror=undefined-internal",
        "-msimd128",
        "-mrelaxed-simd",
        "-mmultivalue",
        "-mreference-types",
        "-mbulk-memory",
        "-mnontrapping-fptoint",
        "-msign-ext",
        "-mextended-const",
        "-mtail-call",
        "-mmultimemory",
        "-matomics",
        "-pthread",
        "--use-port=sdl2",
    ],
    "//bazel:windows_x86_64": [
        "-mno-red-zone",
        "-Wno-format-security",
    ],
    "//bazel:cpu_x86_64": [
        "-mno-shstk",
        "-fno-plt",
        "-mno-red-zone",
    ],
    "//bazel:macos_aarch64": [
        "-ffixed-x28",
    ],
    "//bazel:cpu_aarch64": [
        "-ffixed-x28",
        "-fno-plt",
    ],
    "//bazel:cpu_riscv64": [
        "-fno-plt",
    ],
    "//bazel:cpu_s390x": [
        "-fno-plt",
    ],
    "//conditions:default": [],
})

# Global arch flags that must apply to EVERY C/C++ library (including vendor libs).
AIWN_GLOBAL_ARCH_COPTS = select({
    "//bazel:is_wasm": [
        "--target=wasm64",
        "-O3",
        "-msimd128",
        "-mrelaxed-simd",
        "-mmultivalue",
        "-mreference-types",
        "-mbulk-memory",
        "-mnontrapping-fptoint",
        "-msign-ext",
        "-mextended-const",
        "-mtail-call",
        "-mmultimemory",
        "-matomics",
        "-pthread",
    ],
    "//bazel:cpu_aarch64": ["-ffixed-x28"],
    "//conditions:default": [],
})

# Vendor C library flags matching vendor/CMakeLists.txt (c_opts).
AIWN_VENDOR_COPTS = [
    "-fno-exceptions",
    "-fno-unwind-tables",
    "-fno-asynchronous-unwind-tables",
    "-fno-stack-protector",
    "-fcf-protection=none",
    "-fvisibility=hidden",
] + select({
    "//bazel:is_wasm": [
        "--target=wasm64",
        "-O3",
        "-msimd128",
        "-mrelaxed-simd",
        "-mmultivalue",
        "-mreference-types",
        "-mbulk-memory",
        "-mnontrapping-fptoint",
        "-msign-ext",
        "-mextended-const",
        "-mtail-call",
        "-mmultimemory",
        "-matomics",
        "-pthread",
    ],
    "//bazel:cpu_x86_64": [
        "-mno-red-zone",
    ],
    "//bazel:cpu_aarch64": [
        "-ffixed-x28",
    ],
    "//conditions:default": [],
})

# Emscripten link flags matching CMakeLists.txt lines 327-368.
AIWN_WASM_LINKOPTS = [
    "--target=wasm64",
    "-pthread",
    "-msimd128",
    "-mrelaxed-simd",
    "-mmultivalue",
    "-mreference-types",
    "-mbulk-memory",
    "-mnontrapping-fptoint",
    "-msign-ext",
    "-mextended-const",
    "-mtail-call",
    "-mmultimemory",
    "--profiling-funcs",
    "-sWASM=1",
    "-sUSE_SDL=2",
    "-sALLOW_MEMORY_GROWTH=1",
    "-sGROWABLE_ARRAYBUFFERS=0",
    "-sMEMORY_GROWTH_GEOMETRIC_STEP=1",
    "-sSTACK_SIZE=67108864",
    "-sMAXIMUM_MEMORY=8589934592",
    "-sINITIAL_MEMORY=268435456",
    "-sMALLOC=mimalloc",
    "-sJSPI=1",
    "-sJSPI_EXPORTS=EMMainLoop",
    "-sPTHREAD_POOL_SIZE=navigator.hardwareConcurrency",
    "-sSHARED_MEMORY=1",
    "-lidbfs.js",
    "-Wl,--export-table",
    "-Wl,--growable-table",
    "-Wl,--export=__stack_pointer",
    "-sEXPORTED_RUNTIME_METHODS=['FS','IDBFS','ccall','cwrap','HEAPU8','wasmTable','wasmMemory','stackAlloc','stackSave','stackRestore']",
    "-sEXPORTED_FUNCTIONS=['_main','_AiwnWasmRunText','_AiwnWasmFfiTrampoline','_AiwnWasmTaskSwitch','_AiwnWasmBootContext','_AiwnWasmSetFsTask','_AiwnWasmClockAddress','_AiwnWasmPollFlagAddr','_AiwnWasmTouchYield']",
]

def _wasm_hcrt_transition_impl(settings, attr):
    return {
        "//bazel:backend": "air",
        "//bazel:wasm_hcrt": True,
    }

_wasm_hcrt_transition = transition(
    implementation = _wasm_hcrt_transition_impl,
    inputs = [],
    outputs = [
        "//bazel:backend",
        "//bazel:wasm_hcrt",
    ],
)

def _wasm_hcrt_emitter_impl(ctx):
    target = ctx.attr.binary[0]
    exe = target[DefaultInfo].files_to_run.executable
    out = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(output = out, target_file = exe, is_executable = True)
    return [DefaultInfo(executable = out, files = depset([out]))]

wasm_hcrt_emitter = rule(
    implementation = _wasm_hcrt_emitter_impl,
    attrs = {
        "binary": attr.label(
            cfg = _wasm_hcrt_transition,
            executable = True,
            mandatory = True,
        ),
    },
    executable = True,
)

def _jvm_hcrt_transition_impl(settings, attr):
    return {
        "//bazel:backend": "air",
        "//bazel:jvm_hcrt_probe": True,
    }

_jvm_hcrt_transition = transition(
    implementation = _jvm_hcrt_transition_impl,
    inputs = [],
    outputs = [
        "//bazel:backend",
        "//bazel:jvm_hcrt_probe",
    ],
)

jvm_hcrt_emitter = rule(
    implementation = _wasm_hcrt_emitter_impl,
    attrs = {
        "binary": attr.label(
            cfg = _jvm_hcrt_transition,
            executable = True,
            mandatory = True,
        ),
    },
    executable = True,
)

def _emsdk_sysroot_headers_impl(ctx):
    sdl2_marker = "/cache/sysroot/include/SDL2/"
    out_hdrs = []
    inc_root = None
    for f in ctx.files.cache:
        idx = f.path.find(sdl2_marker)
        if idx < 0:
            continue
        rel = f.path[idx + len(sdl2_marker):]
        out = ctx.actions.declare_file("sdl2_inc/SDL2/" + rel)
        ctx.actions.symlink(output = out, target_file = f)
        out_hdrs.append(out)
        if inc_root == None:
            inc_root = out.dirname[:-len("/SDL2")]
    cc_info = CcInfo(
        compilation_context = cc_common.create_compilation_context(
            headers = depset(out_hdrs),
            system_includes = depset([inc_root, inc_root + "/SDL2"] if inc_root else []),
        ),
    )
    return [cc_info]

emsdk_sysroot_headers = rule(
    implementation = _emsdk_sysroot_headers_impl,
    attrs = {
        "cache": attr.label(mandatory = True),
        "config": attr.label(allow_single_file = True, mandatory = True),
    },
    provides = [CcInfo],
)

