"""Expose Homebrew SDL2 headers on macOS as a Bazel cc_library inside the sandbox."""

def _macos_sdl2_impl(repository_ctx):
    sdl2_dir = None
    for candidate in [
        "/opt/homebrew/include/SDL2",
        "/usr/local/include/SDL2",
    ]:
        if repository_ctx.path(candidate).exists:
            sdl2_dir = candidate
            break

    if sdl2_dir:
        repository_ctx.symlink(sdl2_dir, "include/SDL2")
        repository_ctx.file(
            "BUILD.bazel",
            """load("@rules_cc//cc:defs.bzl", "cc_library")

cc_library(
    name = "headers",
    hdrs = glob(["include/SDL2/**/*.h"]),
    includes = [
        "include",
        "include/SDL2",
    ],
    visibility = ["//visibility:public"],
)
""",
        )
    else:
        repository_ctx.file(
            "BUILD.bazel",
            """load("@rules_cc//cc:defs.bzl", "cc_library")

cc_library(
    name = "headers",
    visibility = ["//visibility:public"],
)
""",
        )

_macos_sdl2_repo = repository_rule(
    implementation = _macos_sdl2_impl,
    local = True,
)

def _ext_impl(_ctx):
    _macos_sdl2_repo(name = "macos_sdl2")

macos_sdl2 = module_extension(implementation = _ext_impl)
