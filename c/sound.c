#include "aiwn_arch.h"
#if !AIWN_ARCH_WASM
// mingw's SDL headers pull in x86intrin.h, which needs the AVX types that
// this define suppresses on Linux.
#  if !defined(_WIN32) && !defined(WIN32)
#    define _IMMINTRIN_H_INCLUDED
#  endif
#  include <SDL.h>
#else
#  include <SDL2/SDL.h>
#  include <emscripten.h>
#endif

#include <math.h>
#include <stdatomic.h>

static SDL_AudioDeviceID output;
static int64_t sample;
// Written from HolyC on the main thread, read by the SDL audio thread:
// use relaxed atomics so there is no C data race (UB) even though x86-64
// happens to make aligned 8-byte accesses atomic.
static _Atomic int64_t freq;
static _Atomic double vol = .2;
static SDL_AudioSpec have;
void AiwniosSetVolume(double v) {
  if (!(v >= 0.))
    v = 0.; // clamp NaN and negatives
  if (v > 100.)
    v = 100.;
  atomic_store_explicit(&vol, v / 100., memory_order_relaxed);
}
double AiwniosGetVolume(void) {
  return atomic_load_explicit(&vol, memory_order_relaxed) * 100;
}
static uint8_t *WriteSample(uint8_t *out, int8_t v) {
  int64_t big = v;
  double volume = atomic_load_explicit(&vol, memory_order_relaxed);
  size_t bitsz = (size_t)SDL_AUDIO_BITSIZE(have.format) >> 3;
  union {
    int32_t i;
    float f; // iee754 single Precision if you are sane
  } f32u;
  union {
    int64_t i;
    double f; // iee754 single Precision if you are sane
  } f64u;
  if (SDL_AUDIO_ISFLOAT(have.format)) {
    if (SDL_AUDIO_BITSIZE(have.format) == 32) {
      f32u.f = v * volume / 127;
      big = f32u.i;
    } else if (SDL_AUDIO_BITSIZE(have.format) == 64) {
      f64u.f = v * volume / 127;
      big = f64u.i;
    }
  } else {
    /* Scale the int8 amplitude to the format's full range in both cases;
     * unsigned formats are centered at 1<<(bits-1) instead of zero (the old
     * unsigned path added the raw int8, i.e. near-silence above 8 bits). */
    int64_t half = 1ll << (SDL_AUDIO_BITSIZE(have.format) - 1);
    int64_t scaled = (int64_t)((double)v / 127. * volume * (double)(half - 1));
    big = SDL_AUDIO_ISSIGNED(have.format) ? scaled : half + scaled;
  }
  if (SDL_AUDIO_ISBIGENDIAN(have.format))
    switch (bitsz) {
    case 2: {
      uint16_t b = __builtin_bswap16(big);
      __builtin_memcpy(&big, &b, 2);
    } break;
    case 4: {
      uint32_t b = __builtin_bswap32(big);
      __builtin_memcpy(&big, &b, 4);
    } break;
    case 8: {
      uint64_t b = __builtin_bswap64(big);
      __builtin_memcpy(&big, &b, 8);
    } break;
    }
  __builtin_memcpy(out, &big, bitsz);
  out += bitsz;
  return out;
}
static void AudioCB(void *ul, Uint8 *out, int len) {
  unsigned int i, i2;
  int bits = SDL_AUDIO_BITSIZE(have.format);
  if (!have.channels || !have.freq || !bits)
    return;
  int64_t f = atomic_load_explicit(&freq, memory_order_relaxed);
  int64_t fpb = len / have.channels / (bits / 8);
  for (i = 0; i < fpb; i++) {
    double t = (double)++sample / have.freq;
    double amp = sin(2.0 * M_PI * t * f);
    int64_t maxed = copysign(127, amp);
    if (!f)
      maxed = 0;
    for (i2 = 0; i2 != have.channels; i2++)
      out = WriteSample(out, maxed);
  }
}
void SndFreq(int64_t f) {
  atomic_store_explicit(&freq, f, memory_order_relaxed);
  if (!f) {
    SDL_PauseAudioDevice(output, 1);
  } else
    SDL_PauseAudioDevice(output, 0);
}
static int audio_init = 0;
void InitSound(void) {
  SDL_AudioSpec want;
  if (0 > SDL_Init(SDL_INIT_AUDIO))
    return;
  audio_init = 1;
  want = (SDL_AudioSpec){0};
  want.freq = 24000;
  want.format = AUDIO_F32;
  want.channels = 2;
  want.samples = 256;
  want.callback = AudioCB;
  output =
      SDL_OpenAudioDevice(NULL, 0, &want, &have, SDL_AUDIO_ALLOW_ANY_CHANGE);
  if (!output) {
    audio_init = 0;
    return;
  }
  SDL_PauseAudioDevice(output, 0);
}

void DeinitSound(void) {
  if (!audio_init)
    return;
  SDL_PauseAudioDevice(output, 1);
  SDL_CloseAudioDevice(output);
}
