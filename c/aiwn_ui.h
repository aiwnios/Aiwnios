#pragma once
/* Unified UI, audio, terminal, and embedded logo declarations. */
#include <stdint.h>

/* ---- Window & SDL video ------------------------------------------------- */
extern int64_t sdl_window_grab_enable;
void DrawWindowNew(void);
void UpdateScreen(char *px, int64_t w, int64_t h, int64_t wi);
void GrPaletteColorSet(int64_t i, uint64_t bgr48);
int64_t ScreenUpdateInProgress(int64_t *);
void SetCaptureMouse(int64_t);
void LaunchSDL(void (*boot_ptr)(void *data), void *data);
void WaitForSDLQuit(void);
void SetKBCallback(void *fptr);
void SetMSCallback(void *fptr);
void DeinitVideo(void);

/* ---- Terminal UI -------------------------------------------------------- */
int64_t IsCmdLineMode2(void);
void TermSetKbCb(void *fptr, void *);
void AiwniosTUIEnable(void);
void AiwniosTUIDisable(void);
void TermSize(int64_t *a, int64_t *b);
void TermSetMsCb(void *);
void TUIInputLoop(int64_t *ul);

/* ---- Audio -------------------------------------------------------------- */
void InitSound(void);
void AiwniosSetVolume(double v);
double AiwniosGetVolume(void);
void DeinitSound(void);
void SndFreq(int64_t f);

/* ---- Embedded window icon (LZW-compressed RGBA) ------------------------- */
extern const struct CLogo {
  unsigned int width;
  unsigned int height;
  unsigned int bytes_per_pixel; /* 2:RGB16, 3:RGB, 4:RGBA */
  unsigned char compressed_pixel_data[6556];
} aiwnios_logo;
