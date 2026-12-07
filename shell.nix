{
  pkgs ? import <nixpkgs> { }
}:

let
  # Route `bazel` through `bazelisk` so `.bazelversion` (9.3.3) is always honored.
  bazelWrapper = pkgs.writeShellScriptBin "bazel" ''
    exec ${pkgs.bazelisk}/bin/bazelisk "$@"
  '';
in
pkgs.mkShell {
  packages = with pkgs; [
    bazelisk
    bazelWrapper
    jdk21_headless
    clang
    mold
    lld
    SDL2
    numactl
    pkg-config
    python3
    nodejs_24
    # Kept for --cmake / AIWN_BUILD_SYSTEM=cmake fallback
    cmake
    ninja
  ];

  shellHook = ''
    export JAVA_HOME="${pkgs.jdk21_headless}"
  '';
}
