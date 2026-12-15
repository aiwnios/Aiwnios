# Opt-in native HCRT tiny-leaf inlining experiment

Build and boot the native HCRT with `AIWN_BLOCK_JIT_INLINE=1`. Build
the host binary with Bazel. To use the optional extension, rebuild the
HCRT from the matching binary with `aiwnios -db`, then boot normally
using that image. Setting the flag to 0 or loading an old image keeps
ordinary calls.

The root bootstrap AOT scope records AIR's existing pure leaf templates
at their validated final offsets. The executable contains a bounded
trailer after the existing terminated patch table. The boot loader
indexes verified templates by the actual resolved machine address after
import patching and before guest initializers run. A JIT call is eligible
only for a direct, known address in this loaded image, with an exact code
fingerprint match and compatible integer ABI. The transform will not
substitute a different dynamically rebound address. Do not opt in if
you hot-patch the loaded runtime after compiling callers. The limits are
2048 AIR values per caller, 4 sites per function and 8 template values.
No change to the default or to AOT's caller limit.

Scope: native candidate tested on x86-64 Linux. The trailer is for trusted
images produced by the same AIR build. It is not a security signature or
a contract for importing arbitrary optimizer recipes.
