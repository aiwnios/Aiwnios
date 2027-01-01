#include "aiwn_arch.h"
#include "aiwn_dsl.h"
#include "aiwn_asm.h"
#include "aiwn_ui.h"
#include "aiwn_mem.h"
#include <stdatomic.h>
#if !AIWN_ARCH_WASM
// mingw's SDL headers pull in x86intrin.h, which needs the AVX types that
// this define suppresses on Linux.
#  if !defined(_WIN32) && !defined(WIN32)
#    define _IMMINTRIN_H_INCLUDED
#  endif
#  include <SDL.h>
#  include <SDL_pixels.h>
#  include <SDL_render.h>
#  include <SDL_surface.h>
#  include <SDL_video.h>
#else
#  include <SDL2/SDL.h>
#  include <emscripten.h>
#  include "platform/wasm_palette.h"
#  include <SDL2/SDL_pixels.h>
#  include <SDL2/SDL_render.h>
#  include <SDL2/SDL_surface.h>
#  include <SDL2/SDL_video.h>
#endif
#include <stdio.h>
#include <string.h>
static SDL_Surface *screen;
static SDL_Surface *window_icon;
static SDL_Window *window;
static SDL_Rect view_port;
static SDL_Renderer *renderer;
static SDL_Texture *screen_texture; // persistent; recreated only on init
static SDL_Thread *sdl_main_thread;
int64_t user_ev_num;
static SDL_mutex *screen_mutex;
static int64_t screen_ready = 0, screen_update_in_progress = 0;
static uint32_t packed_palette[256];
static int pal_is_16 = 0;
#if defined(__SSSE3__) && defined(__x86_64__)
#  include <tmmintrin.h>
static __m128i x64_pal_r, x64_pal_g, x64_pal_b, x64_pal_a;
static inline void aiwn_x64_expand_pal_row(uint32_t * restrict drow,
                                           const uint8_t * restrict srow, int64_t w) {
  int64_t x = 0;
  const __m128i pr = x64_pal_r, pg = x64_pal_g, pb = x64_pal_b, pa = x64_pal_a;
  if (LIKELY(pal_is_16)) {
    const __m128i mask_lo = _mm_set1_epi8(0x0f);
    for (; x + 16 <= w; x += 16) {
      __m128i idx = _mm_and_si128(_mm_loadu_si128((const __m128i *)(srow + x)), mask_lo);
      __m128i r = _mm_shuffle_epi8(pr, idx), g = _mm_shuffle_epi8(pg, idx);
      __m128i b = _mm_shuffle_epi8(pb, idx), a = _mm_shuffle_epi8(pa, idx);
      __m128i rg0 = _mm_unpacklo_epi8(r, g), rg1 = _mm_unpackhi_epi8(r, g);
      __m128i ba0 = _mm_unpacklo_epi8(b, a), ba1 = _mm_unpackhi_epi8(b, a);
      _mm_storeu_si128((__m128i *)(drow + x + 0),  _mm_unpacklo_epi16(rg0, ba0));
      _mm_storeu_si128((__m128i *)(drow + x + 4),  _mm_unpackhi_epi16(rg0, ba0));
      _mm_storeu_si128((__m128i *)(drow + x + 8),  _mm_unpacklo_epi16(rg1, ba1));
      _mm_storeu_si128((__m128i *)(drow + x + 12), _mm_unpackhi_epi16(rg1, ba1));
    }
  }
  for (; x < w; x++) drow[x] = packed_palette[srow[x]];
}
#elif defined(__aarch64__)
#  include <arm_neon.h>
static uint8x16_t arm_pal_r, arm_pal_g, arm_pal_b, arm_pal_a;
static inline void aiwn_arm_expand_pal_row(uint32_t * restrict drow,
                                           const uint8_t * restrict srow, int64_t w) {
  int64_t x = 0;
  const uint8x16_t pr = arm_pal_r, pg = arm_pal_g, pb = arm_pal_b, pa = arm_pal_a;
  if (LIKELY(pal_is_16)) {
    const uint8x16_t mask_lo = vdupq_n_u8(0x0f);
    for (; x + 16 <= w; x += 16) {
      uint8x16_t idx = vandq_u8(vld1q_u8(srow + x), mask_lo);
      uint8x16x4_t rgba = {vqtbl1q_u8(pr, idx), vqtbl1q_u8(pg, idx),
                           vqtbl1q_u8(pb, idx), vqtbl1q_u8(pa, idx)};
      vst4q_u8((uint8_t *)(drow + x), rgba);
    }
  }
  for (; x < w; x++) drow[x] = packed_palette[srow[x]];
}
#endif
#if defined(__s390x__) && (defined(__VX__) || defined(__VEC__) || (defined(__ARCH__) && __ARCH__ >= 11))
typedef uint8_t aiwn_win_v16u8 __attribute__((vector_size(16)));
static aiwn_win_v16u8 s390x_pal_r, s390x_pal_g, s390x_pal_b, s390x_pal_a;
static inline void aiwn_s390x_expand_pal_row(uint32_t * restrict drow,
                                             const uint8_t * restrict srow, int64_t w) {
  int64_t x = 0;
  const aiwn_win_v16u8 pr = s390x_pal_r, pg = s390x_pal_g, pb = s390x_pal_b, pa = s390x_pal_a;
  /* IBM Z VPERM uses bits 3..7 (idx & 31) across V2||V3; passing (p, p)
   * natively indexes p[idx & 15] for ALL 256 byte values with ZERO mask/branch! */
  if (LIKELY(pal_is_16)) {
    for (; x + 16 <= w; x += 16) {
      aiwn_win_v16u8 idx, r, g, b, a, rg0, rg1, ba0, ba1, o0, o1, o2, o3;
      memcpy(&idx, srow + x, 16);
      __asm__(
          "vperm %[r], %[pr], %[pr], %[idx]\n\t"
          "vperm %[g], %[pg], %[pg], %[idx]\n\t"
          "vperm %[b], %[pb], %[pb], %[idx]\n\t"
          "vperm %[a], %[pa], %[pa], %[idx]\n\t"
          "vmrhb %[rg0], %[r], %[g]\n\t"
          "vmrlb %[rg1], %[r], %[g]\n\t"
          "vmrhb %[ba0], %[b], %[a]\n\t"
          "vmrlb %[ba1], %[b], %[a]\n\t"
          "vmrhh %[o0], %[rg0], %[ba0]\n\t"
          "vmrlh %[o1], %[rg0], %[ba0]\n\t"
          "vmrhh %[o2], %[rg1], %[ba1]\n\t"
          "vmrlh %[o3], %[rg1], %[ba1]\n\t"
          : [r] "=&v"(r), [g] "=&v"(g), [b] "=&v"(b), [a] "=&v"(a),
            [rg0] "=&v"(rg0), [rg1] "=&v"(rg1), [ba0] "=&v"(ba0), [ba1] "=&v"(ba1),
            [o0] "=v"(o0), [o1] "=v"(o1), [o2] "=v"(o2), [o3] "=v"(o3)
          : [pr] "v"(pr), [pg] "v"(pg), [pb] "v"(pb), [pa] "v"(pa), [idx] "v"(idx));
      memcpy(drow + x + 0,  &o0, 16);
      memcpy(drow + x + 4,  &o1, 16);
      memcpy(drow + x + 8,  &o2, 16);
      memcpy(drow + x + 12, &o3, 16);
    }
  }
  for (; x < w; x++) drow[x] = packed_palette[srow[x]];
}
#endif
static _Atomic int palette_dirty = 1;
static uint8_t prev_indexed[480][640];
static int prev_frame_valid = 0;
// Set before tearing SDL down.  The worker core can still be inside
// UpdateScreen()/SDL_PushEvent() when the main thread stops draining SDL
// events on window close; without this flag it can block forever holding
// screen_mutex while DeinitVideo waits for that same mutex.
static _Atomic int video_shutting_down;
#define USER_CODE_DRAW_WIN_NEW 1
#define USER_CODE_UPDATE       2

static void SdlDie(const char *msg) {
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "AIWNIOS", msg, NULL);
  exit(EXIT_FAILURE);
}

void DeinitVideo(void) {
  atomic_store_explicit(&video_shutting_down, 1, memory_order_relaxed);
  // Do NOT take screen_mutex here: the worker may be blocked in
  // SDL_PushEvent() with it held (the event queue is no longer drained after
  // SDL_QUIT).  At process teardown it is safe to leave the mutex allocated.
  if (screen_texture) {
    SDL_DestroyTexture(screen_texture);
    screen_texture = NULL;
  }
  if (renderer) {
    SDL_DestroyRenderer(renderer);
    renderer = NULL;
  }
  if (window) {
    SDL_DestroyWindow(window);
    window = NULL;
  }
  prev_frame_valid = 0;
  atomic_store_explicit(&palette_dirty, 1, memory_order_relaxed);
  if (screen) {
    SDL_FreeSurface(screen);
    screen = NULL;
  }
  if (window_icon) {
    SDL_FreeSurface(window_icon);
    window_icon = NULL;
  }
  screen_ready = 0;
}
extern void AiwnCudaWarmupAsync(void) __attribute__((weak));
static void _DrawWindowNew(void) {
  if (AiwnCudaWarmupAsync) AiwnCudaWarmupAsync();
#if !AIWN_ARCH_WASM
  static const unsigned char aiwnios_logo_bmp[] = {
#  if defined(__has_embed) && !defined(__APPLE__)
#    embed "../img/aiwnios_logo.bmp"
#  else
#    include "aiwnios_logo_data.inc"
#  endif
  };
  SDL_RWops *rw = SDL_RWFromConstMem(aiwnios_logo_bmp, (int)sizeof aiwnios_logo_bmp);
  SDL_Surface *proto = rw ? SDL_LoadBMP_RW(rw, 1) : NULL;
  if (!proto) SdlDie("Failed to make window icon.");
  window_icon = SDL_ConvertSurfaceFormat(proto, SDL_PIXELFORMAT_RGB888, 0);
  SDL_FreeSurface(proto);
  if (!window_icon) SdlDie("Failed to make window icon.");
#endif
  screen_mutex = SDL_CreateMutex();
  SDL_LockMutex(screen_mutex);

  SDL_SetHintWithPriority(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0",
                          SDL_HINT_OVERRIDE);
  SDL_SetHintWithPriority(SDL_HINT_RENDER_SCALE_QUALITY, "linear",
                          SDL_HINT_OVERRIDE);
  SDL_SetHintWithPriority(SDL_HINT_ALLOW_ALT_TAB_WHILE_GRABBED, "1",
                          SDL_HINT_OVERRIDE);
  window = SDL_CreateWindow("AIWNIOS", SDL_WINDOWPOS_UNDEFINED,
                            SDL_WINDOWPOS_UNDEFINED, 640, 480,
                            SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
  if (!window)
    SdlDie("Failed to create window.");
#if !AIWN_ARCH_WASM
  SDL_SetWindowIcon(window, window_icon);
#endif
  SDL_SetWindowKeyboardGrab(window,
                            sdl_window_grab_enable ? SDL_TRUE : SDL_FALSE);
  screen = SDL_CreateRGBSurface(0, 640, 480, 8, 0, 0, 0, 0);
  if (!screen)
    SdlDie("Failed to create surface.");
  SDL_SetWindowMinimumSize(window, 640, 480);
  SDL_ShowCursor(SDL_DISABLE);
  /* Under SDL_VIDEODRIVER=dummy (e.g. headless Windows CI), requesting the
   * default renderer probes D3D11 and can trigger driver SEH exceptions on a
   * dummy HWND; use the software renderer directly when dummy is active and
   * fall back to software if hardware renderer creation fails. */
  const char *vdrv = SDL_GetCurrentVideoDriver();
  Uint32 rflags = (vdrv && !strcmp(vdrv, "dummy")) ? SDL_RENDERER_SOFTWARE : 0;
  renderer = SDL_CreateRenderer(window, -1, rflags);
  if (!renderer && !rflags)
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
  if (!renderer)
    SdlDie("Failed to create renderer.");
  SDL_UnlockMutex(screen_mutex);
  LBts(&screen_ready, 0);
}

static void UpdateViewPort(void) {
  int w, h, margin_x = 0, margin_y = 0, w2, h2;
  SDL_GetWindowSize(window, &w, &h);
  float ratio = 640. / 480;
  if (w > h * ratio) {
    h2 = h;
    w2 = ratio * h;
    margin_x = (w - w2) / 2;
  } else {
    h2 = w / ratio;
    w2 = w;
    margin_y = (h - h2) / 2;
  }
  view_port.x = margin_x;
  view_port.y = margin_y;
  view_port.w = w2;
  view_port.h = h2;
}

void DrawWindowNew(void) {
#if AIWN_ARCH_WASM
  _DrawWindowNew();
#else
  atomic_store_explicit(&video_shutting_down, 0, memory_order_relaxed);
  SDL_Event event;
  ZERO_OBJ(event);
  event.user.code = USER_CODE_DRAW_WIN_NEW;
  event.type = user_ev_num;
  SDL_PushEvent(&event);
  while (!Bt(&screen_ready, 0) &&
         !atomic_load_explicit(&video_shutting_down, memory_order_relaxed))
    SDL_Delay(1);
  return;
#endif
}
static void _UpdateScreen(char *px, int64_t w, int64_t h, int64_t w_internal);
void UpdateScreen(char *px, int64_t w, int64_t h, int64_t w_internal) {
#if AIWN_ARCH_WASM
  _UpdateScreen(px, w, h, w_internal);
#else
  PV(!Bt(&screen_ready, 0) ||
     atomic_load_explicit(&video_shutting_down, memory_order_relaxed));

  SDL_Event event;
  LBts(&screen_update_in_progress, 0);
  ZERO_OBJ(event);
  event.user.code = USER_CODE_UPDATE;
  event.user.data1 = px;
  event.user.data2 = (void *)(intptr_t)w_internal;
  event.type = user_ev_num;
  SDL_LockMutex(screen_mutex);
  SDL_PushEvent(&event);
  SDL_UnlockMutex(screen_mutex);
  return;
#endif
}
int64_t ScreenUpdateInProgress(int64_t *_ __attribute__((unused))) {
  return Bt(&screen_update_in_progress, 0);
}
static void _UpdateScreen(char *px, int64_t w, int64_t h, int64_t w_internal) {
  int64_t idx;
  if (!screen || !renderer) {
    LBtr(&screen_update_in_progress, 0);
    return;
  }
  // The exported entry point accepts arbitrary w/h; never overrun the
  // fixed 640x480 surface (the standard caller always passes 640,480).
  w = AIWN_CLAMP(w, 0, screen->pitch);
  h = AIWN_CLAMP(h, 0, screen->h);
  if (!px || w_internal < w) {
    LBtr(&screen_update_in_progress, 0);
    return;
  }
  // Reuse one texture across frames.  The old code created and destroyed an
  // SDL_Texture every frame (plus its 1.2 MB upload).  screen is an 8-bit
  // indexed surface, so expand through its palette into the streaming
  // texture's ABGR pixels.
  if (!screen_texture) {
    screen_texture =
        SDL_CreateTexture(renderer,
#if AIWN_BIG_ENDIAN
                          SDL_PIXELFORMAT_RGBA32,
#else
                          SDL_PIXELFORMAT_ABGR8888,
#endif
                          SDL_TEXTUREACCESS_STREAMING, screen->w, screen->h);
    if (!screen_texture) {
      SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "AIWNIOS",
                               "Failed to create texture.", NULL);
      exit(EXIT_FAILURE);
    }
    prev_frame_valid = 0;
  }
  int pal_dirty = atomic_exchange_explicit(&palette_dirty, 0, memory_order_acq_rel);
  if (pal_dirty || !prev_frame_valid) {
    const SDL_Color *colors = screen->format->palette->colors;
    DOi(c, 256,
#if AIWN_BIG_ENDIAN
      packed_palette[c] = ((uint32_t)colors[c].r << 24) |
                          ((uint32_t)colors[c].g << 16) |
                          ((uint32_t)colors[c].b << 8) | (uint32_t)colors[c].a;
#if defined(__s390x__) && (defined(__VX__) || defined(__VEC__) || (defined(__ARCH__) && __ARCH__ >= 11))
      if (c < 16) { s390x_pal_r[c] = colors[c].r; s390x_pal_g[c] = colors[c].g; s390x_pal_b[c] = colors[c].b; s390x_pal_a[c] = colors[c].a; }
#endif
#else
      packed_palette[c] = ((uint32_t)colors[c].a << 24) |
                          ((uint32_t)colors[c].b << 16) |
                          ((uint32_t)colors[c].g << 8) | (uint32_t)colors[c].r;
#endif
    );
#if defined(__SSSE3__) && defined(__x86_64__)
    { uint8_t pr[16], pg[16], pb[16], pa[16];
      for (int c = 0; c < 16; c++) { pr[c]=colors[c].r; pg[c]=colors[c].g; pb[c]=colors[c].b; pa[c]=colors[c].a; }
      x64_pal_r = _mm_loadu_si128((const __m128i *)pr); x64_pal_g = _mm_loadu_si128((const __m128i *)pg);
      x64_pal_b = _mm_loadu_si128((const __m128i *)pb); x64_pal_a = _mm_loadu_si128((const __m128i *)pa); }
#elif defined(__aarch64__)
    { uint8_t pr[16], pg[16], pb[16], pa[16];
      for (int c = 0; c < 16; c++) { pr[c]=colors[c].r; pg[c]=colors[c].g; pb[c]=colors[c].b; pa[c]=colors[c].a; }
      arm_pal_r = vld1q_u8(pr); arm_pal_g = vld1q_u8(pg); arm_pal_b = vld1q_u8(pb); arm_pal_a = vld1q_u8(pa); }
#endif
    int rep16 = 1;
    for (int c = 16; c < 256; c++) {
      if (packed_palette[c] != packed_palette[c & 15]) { rep16 = 0; break; }
    }
    pal_is_16 = rep16;
  }
#if AIWN_ARCH_WASM
  int any_dirty = !prev_frame_valid || pal_dirty;
  if (!any_dirty && w <= 640 && h <= 480) {
    for (idx = 0; idx != h; idx++) {
      if (memcmp(prev_indexed[idx], px + idx * w_internal, (size_t)w) != 0) {
        any_dirty = 1;
        break;
      }
    }
  } else {
    any_dirty = 1;
  }
  if (any_dirty) {
    SDL_LockSurface(screen);
    char *dst = screen->pixels;
    for (idx = 0; idx != h; idx++) {
      const char *srow = px + idx * w_internal;
      memcpy(dst, srow, (size_t)w);
      if (w <= 640 && h <= 480)
        memcpy(prev_indexed[idx], srow, (size_t)w);
      dst += screen->pitch;
    }
    SDL_UnlockSurface(screen);
    void *texels;
    int pitch;
    if (!SDL_LockTexture(screen_texture, NULL, &texels, &pitch)) {
      const uint8_t *src = screen->pixels;
      if (!aiwn_wasm_expand_palette(src, screen->pitch, texels, pitch,
                                    screen->w, screen->h, packed_palette)) {
        for (int64_t y = 0; y != screen->h; y++) {
          uint32_t *tdst = (uint32_t *)((char *)texels + y * pitch);
          for (int64_t x = 0; x != screen->w; x++)
            tdst[x] = packed_palette[src[x]];
          src += screen->pitch;
        }
      }
      SDL_UnlockTexture(screen_texture);
    }
    prev_frame_valid = (w <= 640 && h <= 480);
  }
#else
  if (screen->w == 640 && screen->h == 480 && w <= 640 && h <= 480) {
    /* Zero-copy dirty-span scan + direct SIMD expansion into streaming texture:
     * skips dead screen->pixels copy, cached_rgba staging buffer, and SDL_UpdateTexture copy. */
    int64_t min_y = h;
    int64_t max_y = -1;
    if (!prev_frame_valid || pal_dirty) {
      min_y = 0;
      max_y = h - 1;
    } else {
      for (int64_t y = 0; y < h; y++) {
        if (memcmp(prev_indexed[y], px + y * w_internal, (size_t)w) != 0) {
          min_y = y;
          break;
        }
      }
      if (min_y < h) {
        for (int64_t y = h - 1; y >= min_y; y--) {
          if (memcmp(prev_indexed[y], px + y * w_internal, (size_t)w) != 0) {
            max_y = y;
            break;
          }
        }
      }
    }
    if (min_y <= max_y && w > 0) {
      SDL_Rect dirty = {0, (int)min_y, (int)w, (int)(max_y - min_y + 1)};
      void *texels = NULL;
      int pitch = 0;
      if (SDL_LockTexture(screen_texture, &dirty, &texels, &pitch) == 0) {
        for (int64_t y = min_y; y <= max_y; y++) {
          const uint8_t *srow = (const uint8_t *)px + y * w_internal;
          memcpy(prev_indexed[y], srow, (size_t)w);
          uint32_t *drow = (uint32_t *)((uint8_t *)texels + (y - min_y) * pitch);
#if defined(__s390x__) && (defined(__VX__) || defined(__VEC__) || (defined(__ARCH__) && __ARCH__ >= 11))
          aiwn_s390x_expand_pal_row(drow, srow, w);
#elif defined(__SSSE3__) && defined(__x86_64__)
          aiwn_x64_expand_pal_row(drow, srow, w);
#elif defined(__aarch64__)
          aiwn_arm_expand_pal_row(drow, srow, w);
#else
          int64_t x = 0;
          for (; x + 8 <= w; x += 8) {
            drow[x + 0] = packed_palette[srow[x + 0]];
            drow[x + 1] = packed_palette[srow[x + 1]];
            drow[x + 2] = packed_palette[srow[x + 2]];
            drow[x + 3] = packed_palette[srow[x + 3]];
            drow[x + 4] = packed_palette[srow[x + 4]];
            drow[x + 5] = packed_palette[srow[x + 5]];
            drow[x + 6] = packed_palette[srow[x + 6]];
            drow[x + 7] = packed_palette[srow[x + 7]];
          }
          for (; x < w; x++)
            drow[x] = packed_palette[srow[x]];
#endif
        }
        SDL_UnlockTexture(screen_texture);
      }
    }
    if (w > 0 && h > 0)
      prev_frame_valid = 1;
  } else {
    SDL_LockSurface(screen);
    char *dst = screen->pixels;
    for (idx = 0; idx != h; idx++) {
      memcpy(dst, px, (size_t)w);
      px += w_internal;
      dst += screen->pitch;
    }
    SDL_UnlockSurface(screen);
    void *texels;
    int pitch;
    if (!SDL_LockTexture(screen_texture, NULL, &texels, &pitch)) {
      const uint8_t *src = screen->pixels;
      for (int64_t y = 0; y != screen->h; y++) {
        uint32_t *tdst = (uint32_t *)((char *)texels + y * pitch);
        int64_t x = 0;
        for (; x + 8 <= screen->w; x += 8) {
          tdst[x + 0] = packed_palette[src[x + 0]];
          tdst[x + 1] = packed_palette[src[x + 1]];
          tdst[x + 2] = packed_palette[src[x + 2]];
          tdst[x + 3] = packed_palette[src[x + 3]];
          tdst[x + 4] = packed_palette[src[x + 4]];
          tdst[x + 5] = packed_palette[src[x + 5]];
          tdst[x + 6] = packed_palette[src[x + 6]];
          tdst[x + 7] = packed_palette[src[x + 7]];
        }
        for (; x < screen->w; x++)
          tdst[x] = packed_palette[src[x]];
        src += screen->pitch;
      }
      SDL_UnlockTexture(screen_texture);
    }
  }
#endif
  UpdateViewPort();
  if (view_port.x != 0 || view_port.y != 0)
    SDL_RenderClear(renderer);
  SDL_RenderCopy(renderer, screen_texture, NULL, &view_port);
  SDL_RenderPresent(renderer);
  LBtr(&screen_update_in_progress, 0);
}

void GrPaletteColorSet(int64_t i, uint64_t bgr48) {
  PV(!screen || !AIWN_BETWEEN(i, 0, 15));
#if AIWN_BIG_ENDIAN
  uint16_t ub = (uint16_t)(bgr48 & 0xffffu);
  uint16_t ug = (uint16_t)((bgr48 >> 16) & 0xffffu);
  uint16_t ur = (uint16_t)((bgr48 >> 32) & 0xffffu);
  uint8_t b = ub / (double)0xffff * 0xff, g = ug / (double)0xffff * 0xff,
          r = ur / (double)0xffff * 0xff;
#else
  union {
    uint64_t i;
    struct {
      uint16_t b, g, r, pad;
    };
  } u = {.i = bgr48};
  uint8_t b = u.b / (double)0xffff * 0xff, g = u.g / (double)0xffff * 0xff,
          r = u.r / (double)0xffff * 0xff;
#endif
  SDL_Color c = {r, g, b, 0};
  SDL_LockSurface(screen);
  // I will repeat the color to simulate ignoring the upper 4 bits
  DOi(i2, 16, SDL_SetPaletteColors(screen->format->palette, &c, (int)(i2 * 16 + i), 1));
  SDL_UnlockSurface(screen);
  atomic_store_explicit(&palette_dirty, 1, memory_order_release);
}

#define IS_CAPS(x) (x & (KMOD_RSHIFT | KMOD_LSHIFT | KMOD_CAPS))
static int64_t K2SC(char ch) {
  int64_t sc = AiwnCharToSC((unsigned char)ch);
  P(sc >= 0, sc);
  __builtin_unreachable();
}
static int32_t __ScanKey(int64_t *ch, int64_t *sc, SDL_Event *_e) {
  SDL_Event e = *_e;
  int64_t mod = 0, dummy;
  if (!ch) ch = &dummy;
  if (!sc) sc = &dummy;
  if (e.type == SDL_KEYUP)
    mod |= SCF_KEY_UP;
  else if (e.type != SDL_KEYDOWN)
    return -1;
  *ch = *sc = 0;
  uint16_t km = e.key.keysym.mod;
  mod |= (km & (KMOD_LSHIFT | KMOD_RSHIFT)) ? SCF_SHIFT : SCF_NO_SHIFT;
  if (km & (KMOD_LCTRL | KMOD_RCTRL)) mod |= SCF_CTRL;
  if (km & (KMOD_LALT | KMOD_RALT))   mod |= SCF_ALT;
  if (km & KMOD_CAPS)                 mod |= SCF_CAPS;
  if (km & KMOD_NUM)                  mod |= SCF_NUM;
  SDL_Scancode code = e.key.keysym.scancode;
  *sc = code;
  // ASCII-mappable keys -> TempleOS scan code via K2SC.
  static const struct { SDL_Scancode sdl; char ascii; } kmap[] = {
      {SDL_SCANCODE_SPACE, ' '},        {SDL_SCANCODE_APOSTROPHE, '\''},
      {SDL_SCANCODE_COMMA, ','},        {SDL_SCANCODE_KP_MINUS, '-'},
      {SDL_SCANCODE_MINUS, '-'},        {SDL_SCANCODE_KP_PERIOD, '.'},
      {SDL_SCANCODE_PERIOD, '.'},       {SDL_SCANCODE_GRAVE, '`'},
      {SDL_SCANCODE_KP_DIVIDE, '/'},    {SDL_SCANCODE_SLASH, '/'},
      {SDL_SCANCODE_KP_0, '0'},         {SDL_SCANCODE_0, '0'},
      {SDL_SCANCODE_SEMICOLON, ';'},    {SDL_SCANCODE_EQUALS, '='},
      {SDL_SCANCODE_LEFTBRACKET, '['},  {SDL_SCANCODE_RIGHTBRACKET, ']'},
      {SDL_SCANCODE_BACKSLASH, '\\'},   {SDL_SCANCODE_KP_MULTIPLY, '*'},
      {SDL_SCANCODE_KP_PLUS, '+'},
  };
  P(AIWN_BETWEEN(code, SDL_SCANCODE_A, SDL_SCANCODE_Z),
    *sc = K2SC((char)('a' + (code - SDL_SCANCODE_A))) | mod);
  P(AIWN_BETWEEN(code, SDL_SCANCODE_1, SDL_SCANCODE_9),
    *sc = K2SC((char)('1' + (code - SDL_SCANCODE_1))) | mod);
  P(AIWN_BETWEEN(code, SDL_SCANCODE_KP_1, SDL_SCANCODE_KP_9),
    *sc = K2SC((char)('1' + (code - SDL_SCANCODE_KP_1))) | mod);
  DO(ARRAY_LEN(kmap),
     P(kmap[i].sdl == code, *sc = K2SC(kmap[i].ascii) | mod));
  // Non-ASCII control/navigation keys -> fixed TempleOS scan code.
  SW(code) {
  CS(SDL_SCANCODE_ESCAPE,       *sc = mod | SC_ESC);
  CS(SDL_SCANCODE_BACKSPACE,    *sc = mod | SC_BACKSPACE);
  CS(SDL_SCANCODE_TAB,          *sc = mod | SC_TAB);
  case SDL_SCANCODE_KP_ENTER:
  CS(SDL_SCANCODE_RETURN,       *sc = mod | SC_ENTER);
  case SDL_SCANCODE_LSHIFT:
  CS(SDL_SCANCODE_RSHIFT,       *sc = mod | SC_SHIFT);
  case SDL_SCANCODE_LALT:
  CS(SDL_SCANCODE_RALT,         *sc = mod | SC_ALT);
  case SDL_SCANCODE_LCTRL:
  CS(SDL_SCANCODE_RCTRL,        *sc = mod | SC_CTRL);
  CS(SDL_SCANCODE_CAPSLOCK,     *sc = mod | SC_CAPS);
  CS(SDL_SCANCODE_NUMLOCKCLEAR, *sc = mod | SC_NUM);
  CS(SDL_SCANCODE_SCROLLLOCK,   *sc = mod | SC_SCROLL);
  CS(SDL_SCANCODE_DOWN,         *sc = mod | SC_CURSOR_DOWN);
  CS(SDL_SCANCODE_UP,           *sc = mod | SC_CURSOR_UP);
  CS(SDL_SCANCODE_RIGHT,        *sc = mod | SC_CURSOR_RIGHT);
  CS(SDL_SCANCODE_LEFT,         *sc = mod | SC_CURSOR_LEFT);
  CS(SDL_SCANCODE_PAGEDOWN,     *sc = mod | SC_PAGE_DOWN);
  CS(SDL_SCANCODE_PAGEUP,       *sc = mod | SC_PAGE_UP);
  CS(SDL_SCANCODE_HOME,         *sc = mod | SC_HOME);
  CS(SDL_SCANCODE_END,          *sc = mod | SC_END);
  CS(SDL_SCANCODE_INSERT,       *sc = mod | SC_INS);
  CS(SDL_SCANCODE_DELETE,       *sc = mod | SC_DELETE);
  case SDL_SCANCODE_LGUI:
  CS(SDL_SCANCODE_RGUI,         *sc = mod | SC_GUI);
  CS(SDL_SCANCODE_PRINTSCREEN,  *sc = mod | SC_PRTSCRN1);
  CS(SDL_SCANCODE_PAUSE,        *sc = mod | SC_PAUSE);
  CS(SDL_SCANCODE_F1 ... SDL_SCANCODE_F12,
     *sc = mod | (SC_F1 + code - SDL_SCANCODE_F1));
  CD break;
  }
  return 1;
}
static void (*kb_cb)(int64_t, int64_t);
static int SDLCALL KBCallback(void *d, SDL_Event *e) {
  int64_t c, s;
  if (kb_cb && (-1 != __ScanKey(&c, &s, e))) {
    SetWriteNP(1);
    FFI_CALL_TOS_2(kb_cb, c, s);
  }
  return 0;
}
void SetKBCallback(void *fptr) {
  kb_cb = fptr;
  static int init = 0;
  if (IsCmdLineMode2()) {
    TermSetKbCb(fptr, NULL);
    init = 1;
  } else if (!init) {
    init = 1;
    SDL_AddEventWatch(KBCallback, NULL);
  }
}
#if AIWN_ARCH_WASM
EMSCRIPTEN_KEEPALIVE void AiwnWasmQueuePaste(void) {
  SDL_Event event = {0};
  event.type = SDL_KEYDOWN;
  event.key.state = SDL_PRESSED;
  event.key.keysym.scancode = SDL_SCANCODE_V;
  event.key.keysym.sym = SDLK_v;
  event.key.keysym.mod = KMOD_LCTRL;
  SDL_PushEvent(&event);
  event.type = SDL_KEYUP;
  event.key.state = SDL_RELEASED;
  SDL_PushEvent(&event);
}
#endif
// x,y,z,(l<<1)|r
static void (*ms_cb)(int64_t, int64_t, int64_t, int64_t);
static int SDLCALL MSCallback(void *d, SDL_Event *e) {
  static int64_t x, y;
  static int state = 0;
  static int z;
  int x2, y2;
  if (ms_cb)
    switch (e->type) {
    case SDL_MOUSEBUTTONDOWN:
      x = e->button.x, y = e->button.y;
      if (e->button.button == SDL_BUTTON_LEFT)
        state |= 2;
      else
        state |= 1;
      goto ent;
    case SDL_MOUSEBUTTONUP:
      x = e->button.x, y = e->button.y;
      if (e->button.button == SDL_BUTTON_LEFT)
        state &= ~2;
      else
        state &= ~1;
      goto ent;
    case SDL_MOUSEWHEEL:
      z -= e->wheel.y; //???,inverted otherwise
      goto ent;
    case SDL_MOUSEMOTION:
      x = e->motion.x, y = e->motion.y;
    ent:;
      x2 = AIWN_CLAMP((int)((x - view_port.x) * 640. / view_port.w), 0, 639);
      y2 = AIWN_CLAMP((int)((y - view_port.y) * 480. / view_port.h), 0, 479);
      SetWriteNP(1);
      if (SDL_GetRelativeMouseMode()) {
        if (e->type != SDL_MOUSEMOTION) // Wierd stuff happens
          FFI_CALL_TOS_4(ms_cb, 640 / 2, 480 / 2, z, state);
        else
          FFI_CALL_TOS_4(ms_cb, e->motion.xrel + 640 / 2,
                         e->motion.yrel + 480 / 2, z, state);
      } else
        FFI_CALL_TOS_4(ms_cb, x2, y2, z, state);
    }
  return 0;
}

void SetMSCallback(void *fptr) {
  ms_cb = fptr;
  static int init;
  if (IsCmdLineMode2()) {
    TermSetMsCb(fptr);
    init = 1;
  } else if (!init) {
    init = 1;
    SDL_AddEventWatch(MSCallback, NULL);
  }
}

void InputLoop(void *ul) {
  SDL_Event e;
  if (IsCmdLineMode2()) {
    TUIInputLoop(ul);
  } else {
    while (!*(uint64_t *)ul) {
      if (!SDL_WaitEvent(&e))
        continue;
      switch (e.type) {
      case SDL_QUIT:
        // Let the worker core observe the shutdown too.
        *(uint64_t *)ul = 1;
        return;
      case SDL_USEREVENT:
        switch (e.user.code) {
        case USER_CODE_UPDATE:
          _UpdateScreen(e.user.data1, 640, 480, (int64_t)(intptr_t)e.user.data2);
          break;
        case USER_CODE_DRAW_WIN_NEW:
          _DrawWindowNew();
        }
      }
    }
  }
}
#if AIWN_ARCH_WASM
void EMInputLoopRun(void *ul) {
  SDL_Event e;
  if (IsCmdLineMode2()) {
    TUIInputLoop(ul);
  } else {
  again:;
    if (!SDL_PollEvent(&e))
      return;
    switch (e.type) {
    case SDL_QUIT:
      return;
    case SDL_USEREVENT:
      switch (e.user.code) {
      case USER_CODE_UPDATE:
        _UpdateScreen(e.user.data1, 640, 480, (int64_t)(intptr_t)e.user.data2);
        break;
      case USER_CODE_DRAW_WIN_NEW:
        _DrawWindowNew();
      }
    }
    goto again;
  }
}
#endif
void WaitForSDLQuit(void) {
  SDL_WaitThread(sdl_main_thread, NULL);
}
// Your own your own(used for FPS games)
void SetCaptureMouse(int64_t i) {
  i = i ? SDL_TRUE : SDL_FALSE;
  SDL_SetRelativeMouseMode(i);
  SDL_SetWindowMouseGrab(window, i);
}
