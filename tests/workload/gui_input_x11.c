/* Send real keyboard events only to our guest on a private Xvfb display. */
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Window find_guest(Display *d, unsigned long pid) {
  Window root, parent, *children, guest = None;
  unsigned count;
  if (!XQueryTree(d, DefaultRootWindow(d), &root, &parent, &children, &count))
    return None;
  for (unsigned i = 0; i < count; ++i) {
    Atom type;
    int bits;
    unsigned long n, remaining;
    unsigned char *data = NULL;
    Window w = children[i];
    XWindowAttributes attr;
    if (XGetWindowProperty(d, w, XInternAtom(d, "_NET_WM_PID", False), 0, 1,
                           False, XA_CARDINAL, &type, &bits, &n, &remaining,
                           &data) == Success &&
        bits == 32 && n == 1 && *(unsigned long *)data == pid &&
        XGetWindowAttributes(d, w, &attr) && attr.map_state == IsViewable &&
        attr.width == 640 && attr.height == 480)
      guest = w;
    if (data) XFree(data);
  }
  XFree(children);
  return guest;
}

static void press(Display *d, KeySym sym, int shift) {
  KeyCode k = XKeysymToKeycode(d, sym), mod = XKeysymToKeycode(d, XK_Shift_L);
  if (!k) { fprintf(stderr, "No X key for %lu\n", sym); exit(1); }
  if (shift) XTestFakeKeyEvent(d, mod, True, 0);
  XTestFakeKeyEvent(d, k, True, 25);
  XTestFakeKeyEvent(d, k, False, 25);
  if (shift) XTestFakeKeyEvent(d, mod, False, 0);
}

int main(int argc, char **argv) {
  if (argc != 3) return 2;
  Display *d = XOpenDisplay(NULL);
  if (!d) return 2;
  Window w = find_guest(d, strtoul(argv[1], NULL, 10));
  if (w == None) { fprintf(stderr, "No visible 640x480 guest\n"); return 1; }
  const char *action = argv[2];
  if (!strcmp(action, "close")) {
    XEvent event = {0};
    event.xclient.type = ClientMessage;
    event.xclient.window = w;
    event.xclient.format = 32;
    event.xclient.message_type = XInternAtom(d, "WM_PROTOCOLS", False);
    event.xclient.data.l[0] = XInternAtom(d, "WM_DELETE_WINDOW", False);
    XSendEvent(d, w, False, NoEventMask, &event);
  } else {
    if (!strcmp(action, "focus")) {
      XTestFakeMotionEvent(d, -1, 150, 195, 0);
      XTestFakeButtonEvent(d, 1, True, 0);
      XTestFakeButtonEvent(d, 1, False, 50);
    } else if (!strncmp(action, "click:", 6)) {
      int x, y;
      if (sscanf(action + 6, "%d,%d", &x, &y) != 2 || x < 0 || x >= 640 || y < 0 || y >= 480)
        return 2;
      XTestFakeMotionEvent(d, -1, x, y, 0);
      XTestFakeButtonEvent(d, 1, True, 250);
      XTestFakeButtonEvent(d, 1, False, 650);
    } else if (!strncmp(action, "Ctrl+", 5)) {
      const char *key = action + 5;
      int shift = !strncmp(key, "Shift+", 6);
      KeySym sym = XStringToKeysym(key + (shift ? 6 : 0));
      if (!sym) return 2;
      KeyCode ctrl = XKeysymToKeycode(d, XK_Control_L);
      XTestFakeKeyEvent(d, ctrl, True, 0);
      press(d, sym, shift);
      XTestFakeKeyEvent(d, ctrl, False, 0);
    } else if (*action == '+' || *action == '-') {
      KeyCode k = XKeysymToKeycode(d, XStringToKeysym(action + 1));
      if (!k) return 2;
      XTestFakeKeyEvent(d, k, *action == '+', 0);
    } else if (*action == ':' || *action == '=') {
      // The private X server uses the standard US layout.
      const char *shifted = "~!@#$%^&*()_+{}|:\"<>?";
      const char *plain = "`1234567890-=[]\\;',./";
      for (const char *p = action + 1; *p; ++p) {
        const char *s = strchr(shifted, *p);
        press(d, s ? plain[s-shifted] : *p, s || (*p >= 'A' && *p <= 'Z'));
      }
      // ':' submits a whole line, '=' leaves the typed prefix in the editor.
      if (*action == ':') press(d, XK_Return, 0);
    } else {
      press(d, XStringToKeysym(action), 0);
    }
  }
  XSync(d, False);
  XCloseDisplay(d);
  return 0;
}
