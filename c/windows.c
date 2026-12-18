#include "aiwn_asm.h"
#include "aiwn_ui.h"
#include "aiwn_mem.h"
#include "lzw.h"
#include <stdatomic.h>
#if !defined(__EMSCRIPTEN__)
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
static _Atomic int palette_dirty = 1;
static uint8_t prev_indexed[480][640];
static uint32_t cached_rgba[480][640];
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
static void _DrawWindowNew(void) {
#ifndef __EMSCRIPTEN__
  int64_t row;
  uint8_t logo[0x10000];
  lzw_decompress(aiwnios_logo.compressed_pixel_data,        //
                 sizeof aiwnios_logo.compressed_pixel_data, //
                 logo, sizeof logo);
  // SDL_PIXELFORMAT_RGBA32 resolves to host-endian R,G,B,A byte order in memory
  // (ABGR8888 on little-endian, RGBA8888 on big-endian) so byte-packed RGBA
  // logo and palette texels upload identically on s390x and x86_64.
  SDL_Surface *window_icon_proto = SDL_CreateRGBSurfaceWithFormat(
      0, aiwnios_logo.width, aiwnios_logo.height,
      aiwnios_logo.bytes_per_pixel * 8,
#if AIWN_BIG_ENDIAN
      SDL_PIXELFORMAT_RGBA32
#else
      SDL_PIXELFORMAT_ABGR8888
#endif
  );
  if (!window_icon_proto)
    SdlDie("Failed to make window icon.");
  SDL_LockSurface(window_icon_proto);
  for (row = 0; row != window_icon_proto->h; row++) {
    memcpy((char *)window_icon_proto->pixels + row * window_icon_proto->pitch,
           logo + 4 * aiwnios_logo.width * row, aiwnios_logo.width * 4);
  }
  SDL_UnlockSurface(window_icon_proto);
  window_icon =
      SDL_ConvertSurfaceFormat(window_icon_proto, SDL_PIXELFORMAT_RGB888, 0);
  if (!window_icon)
    SdlDie("Failed to make window icon.");
  SDL_FreeSurface(window_icon_proto);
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
#ifndef __EMSCRIPTEN__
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
#ifdef __EMSCRIPTEN__
  _DrawWindowNew();
#else
  atomic_store_explicit(&video_shutting_down, 0, memory_order_relaxed);
  SDL_Event event;
  memset(&event, 0, sizeof event);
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
#ifdef __EMSCRIPTEN__
  _UpdateScreen(px, w, h, w_internal);
#else
  if (!Bt(&screen_ready, 0) ||
      atomic_load_explicit(&video_shutting_down, memory_order_relaxed))
    return;

  SDL_Event event;
  LBts(&screen_update_in_progress, 0);
  memset(&event, 0, sizeof event);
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
  if (w < 0 || w > screen->pitch)
    w = screen->pitch;
  if (h < 0 || h > screen->h)
    h = screen->h;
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
    for (int c = 0; c != 256; c++)
#if AIWN_BIG_ENDIAN
      packed_palette[c] = ((uint32_t)colors[c].r << 24) |
                          ((uint32_t)colors[c].g << 16) |
                          ((uint32_t)colors[c].b << 8) | (uint32_t)colors[c].a;
#else
      packed_palette[c] = ((uint32_t)colors[c].a << 24) |
                          ((uint32_t)colors[c].b << 16) |
                          ((uint32_t)colors[c].g << 8) | (uint32_t)colors[c].r;
#endif
  }
#if defined(__EMSCRIPTEN__)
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
    /* Track dirty scanlines against the last uploaded frame so unchanged frames
     * skip both palette expansion and texture upload, and partial updates only
     * expand & upload the changed row span [min_y..max_y]. */
    int64_t min_y = h;
    int64_t max_y = -1;
    int surface_locked = 0;
    for (int64_t y = 0; y < h; y++) {
      const uint8_t *srow = (const uint8_t *)px + y * w_internal;
      if (prev_frame_valid && !pal_dirty &&
          memcmp(prev_indexed[y], srow, (size_t)w) == 0)
        continue;
      if (!surface_locked) {
        SDL_LockSurface(screen);
        surface_locked = 1;
      }
      memcpy(prev_indexed[y], srow, (size_t)w);
      memcpy((uint8_t *)screen->pixels + y * screen->pitch, srow, (size_t)w);
      uint32_t *drow = cached_rgba[y];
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
      if (y < min_y)
        min_y = y;
      max_y = y;
    }
    if (surface_locked)
      SDL_UnlockSurface(screen);
    if (min_y <= max_y && w > 0) {
      SDL_Rect dirty = {0, (int)min_y, (int)w, (int)(max_y - min_y + 1)};
      SDL_UpdateTexture(screen_texture, &dirty, &cached_rgba[min_y][0],
                        640 * (int)sizeof(uint32_t));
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
  SDL_RenderClear(renderer);
  UpdateViewPort();
  SDL_RenderCopy(renderer, screen_texture, NULL, &view_port);
  SDL_RenderPresent(renderer);
  LBtr(&screen_update_in_progress, 0);
}

void GrPaletteColorSet(int64_t i, uint64_t bgr48) {
  if (!screen || i < 0 || i > 15)
    return;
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
  for (int i2 = 0; i2 < 16; i2++) {
    SDL_SetPaletteColors(screen->format->palette, &c, i2 * 16 + i, 1);
  }
  SDL_UnlockSurface(screen);
  atomic_store_explicit(&palette_dirty, 1, memory_order_release);
}

#define CH_CTRLA       0x01
#define CH_CTRLB       0x02
#define CH_CTRLC       0x03
#define CH_CTRLD       0x04
#define CH_CTRLE       0x05
#define CH_CTRLF       0x06
#define CH_CTRLG       0x07
#define CH_CTRLH       0x08
#define CH_CTRLI       0x09
#define CH_CTRLJ       0x0A
#define CH_CTRLK       0x0B
#define CH_CTRLL       0x0C
#define CH_CTRLM       0x0D
#define CH_CTRLN       0x0E
#define CH_CTRLO       0x0F
#define CH_CTRLP       0x10
#define CH_CTRLQ       0x11
#define CH_CTRLR       0x12
#define CH_CTRLS       0x13
#define CH_CTRLT       0x14
#define CH_CTRLU       0x15
#define CH_CTRLV       0x16
#define CH_CTRLW       0x17
#define CH_CTRLX       0x18
#define CH_CTRLY       0x19
#define CH_CTRLZ       0x1A
#define CH_CURSOR      0x05
#define CH_BACKSPACE   0x08
#define CH_ESC         0x1B
#define CH_SHIFT_ESC   0x1C
#define CH_SHIFT_SPACE 0x1F
#define CH_SPACE       0x20

// Scan code flags
#define SCf_E0_PREFIX 7
#define SCf_KEY_UP    8
#define SCf_SHIFT     9
#define SCf_CTRL      10
#define SCf_ALT       11
#define SCf_CAPS      12
#define SCf_NUM       13
#define SCf_SCROLL    14
#define SCf_NEW_KEY   15
#define SCf_MS_L_DOWN 16
#define SCf_MS_R_DOWN 17
#define SCf_DELETE    18
#define SCf_INS       19
#define SCf_NO_SHIFT  30
#define SCf_KEY_DESC  31
#define SCF_E0_PREFIX (1 << SCf_E0_PREFIX)
#define SCF_KEY_UP    (1 << SCf_KEY_UP)
#define SCF_SHIFT     (1 << SCf_SHIFT)
#define SCF_CTRL      (1 << SCf_CTRL)
#define SCF_ALT       (1 << SCf_ALT)
#define SCF_CAPS      (1 << SCf_CAPS)
#define SCF_NUM       (1 << SCf_NUM)
#define SCF_SCROLL    (1 << SCf_SCROLL)
#define SCF_NEW_KEY   (1 << SCf_NEW_KEY)
#define SCF_MS_L_DOWN (1 << SCf_MS_L_DOWN)
#define SCF_MS_R_DOWN (1 << SCf_MS_R_DOWN)
#define SCF_DELETE    (1 << SCf_DELETE)
#define SCF_INS       (1 << SCf_INS)
#define SCF_NO_SHIFT  (1 << SCf_NO_SHIFT)
#define SCF_KEY_DESC  (1 << SCf_KEY_DESC)

// TempleOS places a 1 in bit 7 for
// keys with an E0 prefix.
// See \dLK,"::/Doc/CharOverview.DD"\d and \dLK,"KbdHndlr",A="MN:KbdHndlr"\d().
#define SC_ESC          0x01
#define SC_BACKSPACE    0x0E
#define SC_TAB          0x0F
#define SC_ENTER        0x1C
#define SC_SHIFT        0x2A
#define SC_CTRL         0x1D
#define SC_ALT          0x38
#define SC_CAPS         0x3A
#define SC_NUM          0x45
#define SC_SCROLL       0x46
#define SC_CURSOR_UP    0x48
#define SC_CURSOR_DOWN  0x50
#define SC_CURSOR_LEFT  0x4B
#define SC_CURSOR_RIGHT 0x4D
#define SC_PAGE_UP      0x49
#define SC_PAGE_DOWN    0x51
#define SC_HOME         0x47
#define SC_END          0x4F
#define SC_INS          0x52
#define SC_DELETE       0x53
#define SC_F1           0x3B
#define SC_F2           0x3C
#define SC_F3           0x3D
#define SC_F4           0x3E
#define SC_F5           0x3F
#define SC_F6           0x40
#define SC_F7           0x41
#define SC_F8           0x42
#define SC_F9           0x43
#define SC_F10          0x44
#define SC_F11          0x57
#define SC_F12          0x58
#define SC_PAUSE        0x61
#define SC_GUI          0xDB
#define SC_PRTSCRN1     0xAA
#define SC_PRTSCRN2     0xB7

#define IS_CAPS(x) (x & (KMOD_RSHIFT | KMOD_LSHIFT | KMOD_CAPS))
// http://www.rohitab.com/discuss/topic/39438-keyboard-driver/
static char keys[] = {
    0,   CH_ESC, '1',  '2', '3',  '4', '5', '6', '7', '8', '9', '0', '-',
    '=', '\b',   '\t', 'q', 'w',  'e', 'r', 't', 'y', 'u', 'i', 'o', 'p',
    '[', ']',    '\n', 0,   'a',  's', 'd', 'f', 'g', 'h', 'j', 'k', 'l',
    ';', '\'',   '`',  0,   '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',',
    '.', '/',    0,    '*', 0,    ' ', 0,   0,   0,   0,   0,   0,   0,
    0,   0,      0,    0,   0,    0,   0,   0,   0,   '-', 0,   '5', 0,
    '+', 0,      0,    0,   0,    0,   0,   0,   0,   0,   0,   0};
static int64_t K2SC(char ch) {
  int64_t i = 0;
  for (; i != sizeof(keys) / sizeof(*keys); i++) {
    if (keys[i] == ch)
      return i;
  }
  __builtin_unreachable();
}
static int32_t __ScanKey(int64_t *ch, int64_t *sc, SDL_Event *_e) {
  SDL_Event e = *_e;
  int64_t mod = 0, cond, dummy;
  if (!ch)
    ch = &dummy;
  if (!sc)
    sc = &dummy;
  cond = 1;
  if (cond) {
    if (e.type == SDL_KEYDOWN) {
    ent:
      *ch = *sc = 0;
      if (e.key.keysym.mod & (KMOD_LSHIFT | KMOD_RSHIFT))
        mod |= SCF_SHIFT;
      else
        mod |= SCF_NO_SHIFT;
      if (e.key.keysym.mod & (KMOD_LCTRL | KMOD_RCTRL))
        mod |= SCF_CTRL;
      if (e.key.keysym.mod & (KMOD_LALT | KMOD_RALT))
        mod |= SCF_ALT;
      if (e.key.keysym.mod & KMOD_CAPS)
        mod |= SCF_CAPS;
      if (e.key.keysym.mod & KMOD_NUM)
        mod |= SCF_NUM;
      *sc = e.key.keysym.scancode;
      switch (e.key.keysym.scancode) {
      case SDL_SCANCODE_SPACE:
        return *sc = K2SC(' ') | mod;
      case SDL_SCANCODE_APOSTROPHE:
        return *sc = K2SC('\'') | mod;
      case SDL_SCANCODE_COMMA:
        return *sc = K2SC(',') | mod;
      case SDL_SCANCODE_KP_MINUS:
      case SDL_SCANCODE_MINUS:
        return *sc = K2SC('-') | mod;
      case SDL_SCANCODE_KP_PERIOD:
      case SDL_SCANCODE_PERIOD:
        return *sc = K2SC('.') | mod;
      case SDL_SCANCODE_GRAVE:
        return *sc = K2SC('`') | mod;
      case SDL_SCANCODE_KP_DIVIDE:
      case SDL_SCANCODE_SLASH:
        return *sc = K2SC('/') | mod;
      case SDL_SCANCODE_KP_0:
      case SDL_SCANCODE_0:
        return *sc = K2SC('0') | mod;
      case SDL_SCANCODE_KP_1:
      case SDL_SCANCODE_1:
        return *sc = K2SC('1') | mod;
      case SDL_SCANCODE_KP_2:
      case SDL_SCANCODE_2:
        return *sc = K2SC('2') | mod;
      case SDL_SCANCODE_KP_3:
      case SDL_SCANCODE_3:
        return *sc = K2SC('3') | mod;
      case SDL_SCANCODE_KP_4:
      case SDL_SCANCODE_4:
        return *sc = K2SC('4') | mod;
      case SDL_SCANCODE_KP_5:
      case SDL_SCANCODE_5:
        return *sc = K2SC('5') | mod;
      case SDL_SCANCODE_KP_6:
      case SDL_SCANCODE_6:
        return *sc = K2SC('6') | mod;
      case SDL_SCANCODE_KP_7:
      case SDL_SCANCODE_7:
        return *sc = K2SC('7') | mod;
      case SDL_SCANCODE_KP_8:
      case SDL_SCANCODE_8:
        return *sc = K2SC('8') | mod;
      case SDL_SCANCODE_KP_9:
      case SDL_SCANCODE_9:
        return *sc = K2SC('9') | mod;
      case SDL_SCANCODE_SEMICOLON:
        return *sc = K2SC(';') | mod;
      case SDL_SCANCODE_EQUALS:
        return *sc = K2SC('=') | mod;
      case SDL_SCANCODE_LEFTBRACKET:
        return *sc = K2SC('[') | mod;
      case SDL_SCANCODE_RIGHTBRACKET:
        return *sc = K2SC(']') | mod;
      case SDL_SCANCODE_BACKSLASH:
        return *sc = K2SC('\\') | mod;
      case SDL_SCANCODE_Q:
        return *sc = K2SC('q') | mod;
      case SDL_SCANCODE_W:
        return *sc = K2SC('w') | mod;
      case SDL_SCANCODE_E:
        return *sc = K2SC('e') | mod;
      case SDL_SCANCODE_R:
        return *sc = K2SC('r') | mod;
      case SDL_SCANCODE_T:
        return *sc = K2SC('t') | mod;
      case SDL_SCANCODE_Y:
        return *sc = K2SC('y') | mod;
      case SDL_SCANCODE_U:
        return *sc = K2SC('u') | mod;
      case SDL_SCANCODE_I:
        return *sc = K2SC('i') | mod;
      case SDL_SCANCODE_O:
        return *sc = K2SC('o') | mod;
      case SDL_SCANCODE_P:
        return *sc = K2SC('p') | mod;
      case SDL_SCANCODE_A:
        return *sc = K2SC('a') | mod;
      case SDL_SCANCODE_S:
        return *sc = K2SC('s') | mod;
      case SDL_SCANCODE_D:
        return *sc = K2SC('d') | mod;
      case SDL_SCANCODE_F:
        return *sc = K2SC('f') | mod;
      case SDL_SCANCODE_G:
        return *sc = K2SC('g') | mod;
      case SDL_SCANCODE_H:
        return *sc = K2SC('h') | mod;
      case SDL_SCANCODE_J:
        return *sc = K2SC('j') | mod;
      case SDL_SCANCODE_K:
        return *sc = K2SC('k') | mod;
      case SDL_SCANCODE_L:
        return *sc = K2SC('l') | mod;
      case SDL_SCANCODE_Z:
        return *sc = K2SC('z') | mod;
      case SDL_SCANCODE_X:
        return *sc = K2SC('x') | mod;
      case SDL_SCANCODE_C:
        return *sc = K2SC('c') | mod;
      case SDL_SCANCODE_V:
        return *sc = K2SC('v') | mod;
      case SDL_SCANCODE_B:
        return *sc = K2SC('b') | mod;
      case SDL_SCANCODE_N:
        return *sc = K2SC('n') | mod;
      case SDL_SCANCODE_M:
        return *sc = K2SC('m') | mod;
      case SDL_SCANCODE_KP_MULTIPLY:
        return *sc = K2SC('*') | mod;
      case SDL_SCANCODE_KP_PLUS:
        return *sc = K2SC('+') | mod;
      case SDL_SCANCODE_ESCAPE:
        *sc = mod | SC_ESC;
        return 1;
      case SDL_SCANCODE_BACKSPACE:
        *sc = mod | SC_BACKSPACE;
        return 1;
      case SDL_SCANCODE_TAB:
        *sc = mod | SC_TAB;
        return 1;
      case SDL_SCANCODE_KP_ENTER:
      case SDL_SCANCODE_RETURN:
        *sc = mod | SC_ENTER;
        return 1;
      case SDL_SCANCODE_LSHIFT:
      case SDL_SCANCODE_RSHIFT:
        *sc = mod | SC_SHIFT;
        return 1;
      case SDL_SCANCODE_LALT:
        *sc = mod | SC_ALT;
        return 1;
      case SDL_SCANCODE_RALT:
        *sc = mod | SC_ALT;
        return 1;
      case SDL_SCANCODE_LCTRL:
        *sc = mod | SC_CTRL;
        return 1;
      case SDL_SCANCODE_RCTRL:
        *sc = mod | SC_CTRL;
        return 1;
      case SDL_SCANCODE_CAPSLOCK:
        *sc = mod | SC_CAPS;
        return 1;
      case SDL_SCANCODE_NUMLOCKCLEAR:
        *sc = mod | SC_NUM;
        return 1;
      case SDL_SCANCODE_SCROLLLOCK:
        *sc = mod | SC_SCROLL;
        return 1;
      case SDL_SCANCODE_DOWN:
        *sc = mod | SC_CURSOR_DOWN;
        return 1;
      case SDL_SCANCODE_UP:
        *sc = mod | SC_CURSOR_UP;
        return 1;
      case SDL_SCANCODE_RIGHT:
        *sc = mod | SC_CURSOR_RIGHT;
        return 1;
      case SDL_SCANCODE_LEFT:
        *sc = mod | SC_CURSOR_LEFT;
        return 1;
      case SDL_SCANCODE_PAGEDOWN:
        *sc = mod | SC_PAGE_DOWN;
        return 1;
      case SDL_SCANCODE_PAGEUP:
        *sc = mod | SC_PAGE_UP;
        return 1;
      case SDL_SCANCODE_HOME:
        *sc = mod | SC_HOME;
        return 1;
      case SDL_SCANCODE_END:
        *sc = mod | SC_END;
        return 1;
      case SDL_SCANCODE_INSERT:
        *sc = mod | SC_INS;
        return 1;
      case SDL_SCANCODE_DELETE:
        *sc = mod | SC_DELETE;
        return 1;
      case SDL_SCANCODE_LGUI:
      case SDL_SCANCODE_RGUI:
        *sc = mod | SC_GUI;
        return 1;
      case SDL_SCANCODE_PRINTSCREEN:
        *sc = mod | SC_PRTSCRN1;
        return 1;
      case SDL_SCANCODE_PAUSE:
        *sc = mod | SC_PAUSE;
        return 1;
      case SDL_SCANCODE_F1 ... SDL_SCANCODE_F12:
        *sc = mod | (SC_F1 + e.key.keysym.scancode - SDL_SCANCODE_F1);
        return 1;
      default:
        return 1;
      }
    } else if (e.type == SDL_KEYUP) {
      mod |= SCF_KEY_UP;
      goto ent;
    }
  }
  return -1;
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
#if defined(__EMSCRIPTEN__)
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
      if (x < view_port.x)
        x2 = 0;
      else if (x >= view_port.x + view_port.w)
        x2 = 639;
      else
        x2 = (x - view_port.x) * 640. / view_port.w;
      if (y < view_port.y)
        y2 = 0;
      else if (y >= view_port.y + view_port.h)
        y2 = 479;
      else
        y2 = (y - view_port.y) * 480. / view_port.h;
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
#if defined(__EMSCRIPTEN__)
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
