#pragma once
#include "generated.h" //See CMakeLists.txt
#include <SDL2/SDL.h>

#if AIWN_ARCH_E2K && defined(SDL_VIDEO_DRIVER_X11_DYNAMIC)
/* SDL's X11 symbol probes invoke the MCST loader's context syscalls on
 * ordinary misses. Use direct X11 linking in the target SDL build. */
#error "Elbrus requires SDL2 with SDL_X11_SHARED=OFF; see docs/E2K_PORT.md"
#endif
#include <assert.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct CHash;
struct CHashTable;
struct CHashFun;
struct CTask;

// See -g or --grab-focus
extern int64_t sdl_window_grab_enable;

struct CCmpCtrl;
struct CHashClass;
struct CCodeCtrl;
struct CCodeMisc;
int64_t IsValidPtr(char *chk);
void InteruptCore(int64_t core);
// Sets how many bytes before function start a symbol starts at
// Symbol    <=====RIP-off
// some...code
// Fun Start <==== RIP

void CmpCtrlCacheArgTrees(CCmpCtrl *cctrl);

extern void Misc_ForceYield(void);

int64_t DoNothing(void);
