/* Clipboard peer for browser tests. Run under a disposable Xvfb display. */
#include <gtk/gtk.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  if (argc == 2 && !strcmp(argv[1], "paste")) {
    Display *display = XOpenDisplay(NULL);
    if (!display) return 2;
    KeyCode ctrl = XKeysymToKeycode(display, XK_Control_L);
    KeyCode v = XKeysymToKeycode(display, XK_v);
    XTestFakeKeyEvent(display, ctrl, True, 0);
    XTestFakeKeyEvent(display, v, True, 0);
    XTestFakeKeyEvent(display, v, False, 50);
    XTestFakeKeyEvent(display, ctrl, False, 0);
    XSync(display, False);
    XCloseDisplay(display);
    return 0;
  }
  g_setenv("GDK_BACKEND", "x11", TRUE);
  gtk_init(&argc, &argv);
  GtkClipboard *clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
  if (argc == 3 && !strcmp(argv[1], "set")) {
    gtk_clipboard_set_text(clipboard, argv[2], -1);
    puts("ready");
    fflush(stdout);
    gtk_main();
  } else if (argc == 2 && !strcmp(argv[1], "get")) {
    char *text = gtk_clipboard_wait_for_text(clipboard);
    if (!text) return 2;
    fputs(text, stdout);
    g_free(text);
  } else {
    return 2;
  }
  return 0;
}
