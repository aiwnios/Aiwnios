/* SDL/Xlib-only control for the e2k syscall trace. No AIR, guest, or
 * Aiwnios symbols: loader unwinds must be fixed in the dependency build.
 * Use SDL_VIDEODRIVER=x11 under an isolated X display. */
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <stdio.h>
#include <string.h>

static void stage(const char *name) {
  fprintf(stderr, "e2k-x11: %s\n", name);
}

int main(int argc, char **argv) {
  const int hide = argc == 1;
  if (!hide && (argc != 2 || strcmp(argv[1], "--keep-cursor"))) {
    fprintf(stderr, "usage: %s [--keep-cursor]\n", argv[0]);
    return 2;
  }
  SDL_SetMainReady();
  stage("start");
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0)
    goto fail;
  if (!SDL_GetCurrentVideoDriver() || strcmp(SDL_GetCurrentVideoDriver(), "x11")) {
    stage("expected a real X11 driver");
    return 1;
  }
  stage("init");
  SDL_Window *window = SDL_CreateWindow("e2k X11 ABI", SDL_WINDOWPOS_UNDEFINED,
      SDL_WINDOWPOS_UNDEFINED, 640, 480, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
  if (!window)
    goto fail;
  stage("window");
  if (hide) {
    if (SDL_ShowCursor(SDL_DISABLE) < 0)
      goto fail;
    stage("hide-cursor");
  }
  SDL_Renderer *renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
  if (!renderer)
    goto fail;
  if (SDL_SetRenderDrawColor(renderer, 0, 0, 255, 255) || SDL_RenderClear(renderer))
    goto fail;
  SDL_RenderPresent(renderer);
  SDL_Event ev;
  while (SDL_PollEvent(&ev)) {}
  stage("present");
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  stage("done");
  return 0;
fail:
  fprintf(stderr, "e2k-x11: %s\n", SDL_GetError());
  return 1;
}
