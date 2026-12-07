"""Minimal GNU cross-compiler cc_toolchain_config for Linux -> Win64/RV64/ARM64."""

load("@rules_cc//cc:action_names.bzl", "ACTION_NAMES")
load(
    "@rules_cc//cc:cc_toolchain_config_lib.bzl",
    "artifact_name_pattern",
    "feature",
    "flag_group",
    "flag_set",
    "tool_path",
)
load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc:defs.bzl", "CcToolchainConfigInfo")

_ALL_COMPILE_ACTIONS = [
    ACTION_NAMES.c_compile,
    ACTION_NAMES.cpp_compile,
    ACTION_NAMES.cpp_header_parsing,
    ACTION_NAMES.cpp_module_compile,
    ACTION_NAMES.cpp_module_codegen,
    ACTION_NAMES.assemble,
    ACTION_NAMES.preprocess_assemble,
]

_ALL_CPP_COMPILE_ACTIONS = [
    ACTION_NAMES.cpp_compile,
    ACTION_NAMES.cpp_header_parsing,
    ACTION_NAMES.cpp_module_compile,
    ACTION_NAMES.cpp_module_codegen,
]

_ALL_LINK_ACTIONS = [
    ACTION_NAMES.cpp_link_executable,
    ACTION_NAMES.cpp_link_dynamic_library,
    ACTION_NAMES.cpp_link_nodeps_dynamic_library,
]

def _impl(ctx):
    prefix = ctx.attr.tool_prefix
    tool_paths = [
        tool_path(name = "gcc", path = "/usr/bin/" + prefix + "gcc"),
        tool_path(name = "ld", path = "/usr/bin/" + prefix + "ld"),
        tool_path(name = "ar", path = "/usr/bin/" + prefix + "ar"),
        tool_path(name = "cpp", path = "/usr/bin/" + prefix + "cpp"),
        tool_path(name = "gcov", path = "/usr/bin/" + prefix + "gcov"),
        tool_path(name = "nm", path = "/usr/bin/" + prefix + "nm"),
        tool_path(name = "objdump", path = "/usr/bin/" + prefix + "objdump"),
        tool_path(name = "strip", path = "/usr/bin/" + prefix + "strip"),
    ]

    compile_flag_sets = []
    if ctx.attr.compile_flags:
        compile_flag_sets.append(
            flag_set(
                actions = _ALL_COMPILE_ACTIONS,
                flag_groups = [
                    flag_group(flags = ctx.attr.compile_flags),
                ],
            ),
        )
    if ctx.attr.cxx_flags:
        compile_flag_sets.append(
            flag_set(
                actions = _ALL_CPP_COMPILE_ACTIONS,
                flag_groups = [
                    flag_group(flags = ctx.attr.cxx_flags),
                ],
            ),
        )

    features = [
        feature(name = "supports_pic", enabled = ctx.attr.supports_pic),
    ]
    if compile_flag_sets:
        features.append(
            feature(
                name = "default_compile_flags",
                enabled = True,
                flag_sets = compile_flag_sets,
            ),
        )
    if ctx.attr.link_flags:
        features.append(
            feature(
                name = "default_link_flags",
                enabled = True,
                flag_sets = [
                    flag_set(
                        actions = _ALL_LINK_ACTIONS,
                        flag_groups = [
                            flag_group(flags = ctx.attr.link_flags),
                        ],
                    ),
                ],
            ),
        )

    artifact_patterns = []
    if ctx.attr.is_windows:
        artifact_patterns.append(
            artifact_name_pattern(
                category_name = "executable",
                prefix = "",
                extension = ".exe",
            ),
        )

    return cc_common.create_cc_toolchain_config_info(
        ctx = ctx,
        features = features,
        cxx_builtin_include_directories = ctx.attr.builtin_include_dirs,
        toolchain_identifier = ctx.attr.toolchain_identifier,
        host_system_name = "x86_64-unknown-linux-gnu",
        target_system_name = ctx.attr.target_system_name,
        target_cpu = ctx.attr.target_cpu,
        target_libc = ctx.attr.target_libc,
        compiler = "gcc",
        abi_version = "gcc",
        abi_libc_version = ctx.attr.target_libc,
        tool_paths = tool_paths,
        artifact_name_patterns = artifact_patterns,
    )

cross_cc_toolchain_config = rule(
    implementation = _impl,
    attrs = {
        "builtin_include_dirs": attr.string_list(default = []),
        "compile_flags": attr.string_list(default = []),
        "cxx_flags": attr.string_list(default = []),
        "is_windows": attr.bool(default = False),
        "link_flags": attr.string_list(default = []),
        "supports_pic": attr.bool(default = True),
        "target_cpu": attr.string(mandatory = True),
        "target_libc": attr.string(default = "glibc"),
        "target_system_name": attr.string(mandatory = True),
        "tool_prefix": attr.string(mandatory = True),
        "toolchain_identifier": attr.string(mandatory = True),
    },
    provides = [CcToolchainConfigInfo],
)
