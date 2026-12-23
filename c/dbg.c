#include "aiwn_arch.h"
/* Darwin's signal/ucontext extensions are required below. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif

/* OpenBSD hides SIGWINCH/SIGINFO behind __BSD_VISIBLE as soon as
   _XOPEN_SOURCE is defined.  The debugger needs those signals on every POSIX
   host, so request the BSD extensions explicitly. */
#if defined(__OpenBSD__) && !defined(_BSD_SOURCE)
#  define _BSD_SOURCE 1
#endif

#if AIWN_ARCH_WASM
#  include "platform/dbg_wasm.inc"
#elif defined(_WIN32) || defined(WIN32) || defined(_WIN64)
#  include "platform/dbg_win32.inc"
#elif defined(__HAIKU__)
#  include "platform/dbg_haiku.inc"
#else
#  include "platform/dbg_posix.inc"
#endif
