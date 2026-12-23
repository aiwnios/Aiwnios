#include "aiwn_arch.h"
/* See https://viewsourcecode.org/snaptoken/kilo/
 *
 * Text-mode (TUI) terminal input/output backend for POSIX and Windows.
 */
#include "aiwn_ui.h"
#if AIWN_ARCH_WASM
void TermSetKbCb(void *fptr, void *data) {
  (void)fptr;
  (void)data;
}
void AiwniosTUIEnable(void) {
}
void AiwniosTUIDisable(void) {
}
void TermSize(int64_t *a, int64_t *b) {
  (void)a;
  (void)b;
}
void TermSetMsCb(void *fptr) {
  (void)fptr;
}
void TUIInputLoop(int64_t *ul) {
  (void)ul;
}
#else
#  include "aiwn_asm.h"
#  include "aiwn_mem.h"
#  include <ctype.h>
#  include <stdio.h>
#  include <stdlib.h>
#  include <string.h>

static void (*kb_cb)(int64_t, void *);
static void SendOut(int64_t c, int64_t sc) {
  SetWriteNP(1);
  if (kb_cb)
    FFI_CALL_TOS_2(kb_cb, c, sc);
}
#  define CH_CTRLA        0x01
#  define CH_BACKSPACE    0x08
#  define CH_ESC          0x1B

// Scan code flags
#  define SCf_E0_PREFIX   7
#  define SCf_KEY_UP      8
#  define SCf_SHIFT       9
#  define SCf_CTRL        10
#  define SCf_ALT         11
#  define SCf_CAPS        12
#  define SCf_NUM         13
#  define SCf_SCROLL      14
#  define SCf_NEW_KEY     15
#  define SCf_MS_L_DOWN   16
#  define SCf_MS_R_DOWN   17
#  define SCf_DELETE      18
#  define SCf_INS         19
#  define SCf_NO_SHIFT    30
#  define SCf_KEY_DESC    31
#  define SCF_E0_PREFIX   (1 << SCf_E0_PREFIX)
#  define SCF_KEY_UP      (1 << SCf_KEY_UP)
#  define SCF_SHIFT       (1 << SCf_SHIFT)
#  define SCF_CTRL        (1 << SCf_CTRL)
#  define SCF_ALT         (1 << SCf_ALT)
#  define SCF_CAPS        (1 << SCf_CAPS)
#  define SCF_NUM         (1 << SCf_NUM)
#  define SCF_SCROLL      (1 << SCf_SCROLL)
#  define SCF_NEW_KEY     (1 << SCf_NEW_KEY)
#  define SCF_MS_L_DOWN   (1 << SCf_MS_L_DOWN)
#  define SCF_MS_R_DOWN   (1 << SCf_MS_R_DOWN)
#  define SCF_DELETE      (1 << SCf_DELETE)
#  define SCF_INS         (1 << SCf_INS)
#  define SCF_NO_SHIFT    (1 << SCf_NO_SHIFT)
#  define SCF_KEY_DESC    (1 << SCf_KEY_DESC)

// TempleOS scan codes
#  define SC_ESC          0x01
#  define SC_BACKSPACE    0x0E
#  define SC_TAB          0x0F
#  define SC_ENTER        0x1C
#  define SC_SHIFT        0x2A
#  define SC_CTRL         0x1D
#  define SC_ALT          0x38
#  define SC_CAPS         0x3A
#  define SC_NUM          0x45
#  define SC_SCROLL       0x46
#  define SC_CURSOR_UP    0x48
#  define SC_CURSOR_DOWN  0x50
#  define SC_CURSOR_LEFT  0x4B
#  define SC_CURSOR_RIGHT 0x4D
#  define SC_PAGE_UP      0x49
#  define SC_PAGE_DOWN    0x51
#  define SC_HOME         0x47
#  define SC_END          0x4F
#  define SC_INS          0x52
#  define SC_DELETE       0x53
#  define SC_F1           0x3B
#  define SC_F2           0x3C
#  define SC_F3           0x3D
#  define SC_F4           0x3E
#  define SC_F5           0x3F
#  define SC_F6           0x40
#  define SC_F7           0x41
#  define SC_F8           0x42
#  define SC_F9           0x43
#  define SC_F10          0x44
#  define SC_F11          0x57
#  define SC_F12          0x58

// http://www.rohitab.com/discuss/topic/39438-keyboard-driver/
static const char keys[] = {
    0,   CH_ESC, '1',  '2', '3',  '4', '5', '6', '7', '8', '9', '0', '-',
    '=', '\b',   '\t', 'q', 'w',  'e', 'r', 't', 'y', 'u', 'i', 'o', 'p',
    '[', ']',    '\n', 0,   'a',  's', 'd', 'f', 'g', 'h', 'j', 'k', 'l',
    ';', '\'',   '`',  0,   '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',',
    '.', '/',    0,    '*', 0,    ' ', 0,   0,   0,   0,   0,   0,   0,
    0,   0,      0,    0,   0,    0,   0,   0,   0,   '-', 0,   '5', 0,
    '+', 0,      0,    0,   0,    0,   0,   0,   0,   0,   0,   0};

static int64_t K2SC(unsigned char ch) {
  const char *shift = "~!@#$%^&*()_+{}|:\"<>?";
  const char *unshift = "`1234567890-=[]\\;',./";
  const char *ptr = ch ? strchr(shift, ch) : NULL;
  if (ptr)
    ch = (unsigned char)unshift[ptr - shift];
  else
    ch = (unsigned char)tolower(ch);
  for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); i++) {
    if ((unsigned char)keys[i] == ch)
      return (int64_t)i;
  }
  return -1;
}

#  if defined(__linux__) || defined(__FreeBSD__) || defined(__APPLE__) ||      \
      defined(__OpenBSD__) || defined(__NetBSD__) || defined(__HAIKU__)
#    include <sys/ioctl.h>
#    include <termios.h>
#    include <unistd.h>

static int64_t IsShift(unsigned char ch) {
  if (isupper(ch))
    return 1;
  return ch != 0 && strchr("~!@#$%^&*()_+{}|:\"<>?", ch) != NULL;
}

static struct termios orig_termios;
static int tui_enabled = 0;
static int tui_has_termios = 0;

static void enableRawMode(void) {
  if (!isatty(STDIN_FILENO))
    return;
  if (tcgetattr(STDIN_FILENO, &orig_termios) != 0)
    return;
  tui_has_termios = 1;
  struct termios raw = orig_termios;
  raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
  raw.c_oflag &= ~(OPOST);
  raw.c_cflag |= (CS8);
  raw.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
  raw.c_cc[VMIN] = 0;
  raw.c_cc[VTIME] = 1;
  tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
}

void AiwniosTUIDisable(void) {
  if (!tui_enabled)
    return;
  tui_enabled = 0;
  if (tui_has_termios)
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &orig_termios);
  // Disable SGR mouse tracking, restore cursor, reset attributes, exit alt screen.
  fputs("\x1b[?1003;1006l\x1b[?25h\x1b[0m\x1b[?1049l", stdout);
  fflush(stdout);
}

static int ReadChr(void) {
  unsigned char c = 0;
  if (read(STDIN_FILENO, &c, 1) == 1)
    return (int)c;
  return -1;
}

static void (*ms_cb)(int64_t, int64_t, int64_t, int64_t);
static int64_t ms_z = 0;

void TermSetMsCb(void *c) {
  ms_cb = c;
  // Enable SGR cell-coordinate mouse tracking (1003 = any-event, 1006 = SGR).
  // Do NOT enable 1016 (pixel coordinates): coordinates below are scaled by 8.
  fputs("\x1b[?1003;1006h", stdout);
  fflush(stdout);
}

static int64_t DecodeCsiMod(int mod) {
  if (mod <= 1)
    return 0;
  int bits = mod - 1;
  int64_t flags = 0;
  if (bits & 1)
    flags |= SCF_SHIFT;
  if (bits & 2)
    flags |= SCF_ALT;
  if (bits & 4)
    flags |= SCF_CTRL;
  return flags;
}

static void InputThread(void *ul) {
  int ch;
  int64_t flags, lr = 0;
  char buf[256];
  while (!*(volatile uint64_t *)ul) {
    flags = 0;
    ch = ReadChr();
    if (ch < 0)
      continue;
    if (ch == 127 || ch == CH_BACKSPACE) {
      SendOut(CH_BACKSPACE, SC_BACKSPACE);
      continue;
    }
    if (ch == '\t') {
      SendOut('\t', SC_TAB);
      continue;
    }
    if (ch == '\r' || ch == '\n') {
      SendOut('\n', SC_ENTER);
      continue;
    }
    if (1 <= ch && ch <= 26) {
      unsigned char letter = (unsigned char)('a' + ch - 1);
      SendOut(ch, K2SC(letter) | SCF_CTRL);
      continue;
    }
    if (ch == CH_ESC) {
      int next = ReadChr();
      if (next == '[') {
        int ptr = 0;
        for (; ptr < (int)sizeof(buf) - 1; ptr++) {
          int k = ReadChr();
          if (k < 0)
            break;
          buf[ptr] = (char)k;
          if (k == '~' || isalpha(k)) {
            ptr++;
            break;
          }
        }
        buf[ptr] = 0;
        if (ptr == 0) {
          SendOut(CH_ESC, SC_ESC);
          continue;
        }
        if (buf[0] == '<') {
          int b = 0, col = 1, row = 1;
          char kind = 0;
          if (sscanf(buf + 1, "%d;%d;%d%c", &b, &col, &row, &kind) == 4 && ms_cb) {
            int btn = b & 3;
            int motion = (b & 32) != 0;
            int wheel = (b & 64) != 0;
            if (col > 0)
              col--;
            if (row > 0)
              row--;
            SetWriteNP(1);
            if (wheel) {
              if (btn == 0)
                ms_z--;
              else if (btn == 1)
                ms_z++;
            } else if (!motion) {
              if (kind == 'M') {
                if (btn == 0)
                  lr |= 0b10;
                else if (btn == 2)
                  lr |= 0b01;
              } else if (kind == 'm') {
                if (btn == 0)
                  lr &= ~0b10;
                else if (btn == 2)
                  lr &= ~0b01;
              }
            }
            FFI_CALL_TOS_4(ms_cb, col * 8 + 4, row * 8 + 4, ms_z, lr);
          }
          continue;
        }
        int a = 1, mod = 1;
        char final_ch = buf[ptr - 1];
        if (ptr > 1) {
          if (strchr(buf, ';'))
            sscanf(buf, "%d;%d%c", &a, &mod, &final_ch);
          else
            sscanf(buf, "%d%c", &a, &final_ch);
        }
        flags = DecodeCsiMod(mod);
        switch (final_ch) {
        case 'A':
          SendOut(0, SC_CURSOR_UP | flags);
          break;
        case 'B':
          SendOut(0, SC_CURSOR_DOWN | flags);
          break;
        case 'C':
          SendOut(0, SC_CURSOR_RIGHT | flags);
          break;
        case 'D':
          SendOut(0, SC_CURSOR_LEFT | flags);
          break;
        case 'F':
          SendOut(0, SC_END | flags);
          break;
        case 'H':
          SendOut(0, SC_HOME | flags);
          break;
        case 'P':
          SendOut(0, SC_F1 | flags);
          break;
        case 'Q':
          SendOut(0, SC_F2 | flags);
          break;
        case 'R':
          SendOut(0, SC_F3 | flags);
          break;
        case 'S':
          SendOut(0, SC_F4 | flags);
          break;
        case '~':
          switch (a) {
          case 1:
          case 7:
            SendOut(0, SC_HOME | flags);
            break;
          case 2:
            SendOut(0, SC_INS | flags);
            break;
          case 3:
            SendOut(0, SC_DELETE | flags);
            break;
          case 4:
          case 8:
            SendOut(0, SC_END | flags);
            break;
          case 5:
            SendOut(0, SC_PAGE_UP | flags);
            break;
          case 6:
            SendOut(0, SC_PAGE_DOWN | flags);
            break;
          case 11:
            SendOut(0, SC_F1 | flags);
            break;
          case 12:
            SendOut(0, SC_F2 | flags);
            break;
          case 13:
            SendOut(0, SC_F3 | flags);
            break;
          case 14:
            SendOut(0, SC_F4 | flags);
            break;
          case 15:
            SendOut(0, SC_F5 | flags);
            break;
          case 17:
            SendOut(0, SC_F6 | flags);
            break;
          case 18:
            SendOut(0, SC_F7 | flags);
            break;
          case 19:
            SendOut(0, SC_F8 | flags);
            break;
          case 20:
            SendOut(0, SC_F9 | flags);
            break;
          case 21:
            SendOut(0, SC_F10 | flags);
            break;
          case 23:
            SendOut(0, SC_F11 | flags);
            break;
          case 24:
            SendOut(0, SC_F12 | flags);
            break;
          }
          break;
        }
      } else if (next < 0) {
        SendOut(CH_ESC, SC_ESC);
      } else if (next == 'O') {
        int ss3 = ReadChr();
        switch (ss3) {
        case 'P':
          SendOut(0, SC_F1);
          break;
        case 'Q':
          SendOut(0, SC_F2);
          break;
        case 'R':
          SendOut(0, SC_F3);
          break;
        case 'S':
          SendOut(0, SC_F4);
          break;
        case 'H':
          SendOut(0, SC_HOME);
          break;
        case 'F':
          SendOut(0, SC_END);
          break;
        }
      } else {
        if (1 <= next && next <= 26) {
          unsigned char letter = (unsigned char)('a' + next - 1);
          SendOut(next, SCF_ALT | SCF_CTRL | K2SC(letter));
          continue;
        }
        unsigned char uc = (unsigned char)next;
        if (IsShift(uc))
          flags |= SCF_SHIFT;
        int64_t sc = K2SC(uc);
        if (sc > 0)
          SendOut(uc, SCF_ALT | sc | flags);
      }
    } else if (ch > 0) {
      unsigned char uc = (unsigned char)ch;
      if (IsShift(uc))
        flags |= SCF_SHIFT;
      int64_t sc = K2SC(uc);
      if (sc > 0)
        SendOut(uc, sc | flags);
    }
  }
}

void AiwniosTUIEnable(void) {
  if (tui_enabled)
    return;
  tui_enabled = 1;
  enableRawMode();
  fputs("\x1b[?1049h\x1b[?25l", stdout);
  fflush(stdout);
  atexit(&AiwniosTUIDisable);
}

void TUIInputLoop(int64_t *ul) {
  InputThread(ul);
}

void TermSetKbCb(void *fptr, void *data) {
  (void)data;
  kb_cb = fptr;
}

void TermSize(int64_t *a, int64_t *b) {
  struct winsize wsz;
  int cols = 80, rows = 25;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &wsz) == 0 && wsz.ws_col > 0 &&
      wsz.ws_row > 0) {
    cols = wsz.ws_col;
    rows = wsz.ws_row;
  }
  if (a)
    *a = cols;
  if (b)
    *b = rows;
}
#  else
#    include <windows.h>
#    ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#      define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#    endif
#    ifndef DISABLE_NEWLINE_AUTO_WRAP
#      define DISABLE_NEWLINE_AUTO_WRAP 0x0008
#    endif
#    ifndef ENABLE_EXTENDED_FLAGS
#      define ENABLE_EXTENDED_FLAGS 0x0080
#    endif
#    ifndef ENABLE_QUICK_EDIT_MODE
#      define ENABLE_QUICK_EDIT_MODE 0x0040
#    endif

static DWORD old_stdin_mode = 0, old_stdout_mode = 0;
static UINT old_in_cp = 0, old_out_cp = 0;
static HANDLE stdin_handle = INVALID_HANDLE_VALUE;
static HANDLE stdout_handle = INVALID_HANDLE_VALUE;
static int win_tui_enabled = 0;
static int64_t term_x = 80, term_y = 25, ms_z = 0;
static void (*ms_cb)(int64_t, int64_t, int64_t, int64_t);

static void WinRefreshTermSize(void) {
  CONSOLE_SCREEN_BUFFER_INFO scrn;
  if (stdout_handle == INVALID_HANDLE_VALUE || stdout_handle == NULL)
    stdout_handle = GetStdHandle(STD_OUTPUT_HANDLE);
  if (stdout_handle != INVALID_HANDLE_VALUE && stdout_handle != NULL &&
      GetConsoleScreenBufferInfo(stdout_handle, &scrn)) {
    // Use the visible viewport (srWindow), NOT dwSize (scrollback buffer).
    int64_t w = (int64_t)(scrn.srWindow.Right - scrn.srWindow.Left + 1);
    int64_t h = (int64_t)(scrn.srWindow.Bottom - scrn.srWindow.Top + 1);
    if (w > 0 && h > 0) {
      term_x = w;
      term_y = h;
    }
  }
}

void TermSize(int64_t *a, int64_t *b) {
  WinRefreshTermSize();
  if (a)
    *a = term_x;
  if (b)
    *b = term_y;
}

void TermSetKbCb(void *fptr, void *data) {
  (void)data;
  kb_cb = fptr;
}

void AiwniosTUIDisable(void) {
  if (!win_tui_enabled)
    return;
  win_tui_enabled = 0;
  // Restore cursor, reset SGR, and exit alternate screen while VT mode is active.
  fputs("\x1b[?25h\x1b[0m\x1b[?1049l", stdout);
  fflush(stdout);
  if (stdout_handle != INVALID_HANDLE_VALUE && stdout_handle != NULL)
    SetConsoleMode(stdout_handle, old_stdout_mode);
  if (stdin_handle != INVALID_HANDLE_VALUE && stdin_handle != NULL)
    SetConsoleMode(stdin_handle, old_stdin_mode);
  if (old_out_cp)
    SetConsoleOutputCP(old_out_cp);
  if (old_in_cp)
    SetConsoleCP(old_in_cp);
  // Never CloseHandle() on STD_INPUT_HANDLE / STD_OUTPUT_HANDLE.
}

void AiwniosTUIEnable(void) {
  if (win_tui_enabled)
    return;
  win_tui_enabled = 1;
  stdin_handle = GetStdHandle(STD_INPUT_HANDLE);
  stdout_handle = GetStdHandle(STD_OUTPUT_HANDLE);
  old_in_cp = GetConsoleCP();
  old_out_cp = GetConsoleOutputCP();
  SetConsoleCP(CP_UTF8);
  SetConsoleOutputCP(CP_UTF8);

  if (stdin_handle != INVALID_HANDLE_VALUE && stdin_handle != NULL) {
    GetConsoleMode(stdin_handle, &old_stdin_mode);
    // ENABLE_EXTENDED_FLAGS with ENABLE_QUICK_EDIT_MODE cleared is required
    // so Windows Console delivers mouse clicks instead of selecting text.
    DWORD in_mode = ENABLE_EXTENDED_FLAGS | ENABLE_MOUSE_INPUT | ENABLE_WINDOW_INPUT;
    SetConsoleMode(stdin_handle, in_mode);
  }
  if (stdout_handle != INVALID_HANDLE_VALUE && stdout_handle != NULL) {
    GetConsoleMode(stdout_handle, &old_stdout_mode);
    DWORD out_mode = old_stdout_mode | ENABLE_PROCESSED_OUTPUT |
                     ENABLE_VIRTUAL_TERMINAL_PROCESSING |
                     DISABLE_NEWLINE_AUTO_WRAP;
    if (!SetConsoleMode(stdout_handle, out_mode)) {
      out_mode = old_stdout_mode | ENABLE_PROCESSED_OUTPUT |
                 ENABLE_VIRTUAL_TERMINAL_PROCESSING;
      SetConsoleMode(stdout_handle, out_mode);
    }
  }
  WinRefreshTermSize();
  // Enter alternate screen buffer and hide cursor.
  fputs("\x1b[?1049h\x1b[?25l", stdout);
  fflush(stdout);
  atexit(&AiwniosTUIDisable);
}

void TermSetMsCb(void *c) {
  ms_cb = c;
}

void TUIInputLoop(int64_t *ul) {
  INPUT_RECORD buf[128];
  DWORD nread = 0;
  if (stdin_handle == INVALID_HANDLE_VALUE || stdin_handle == NULL)
    stdin_handle = GetStdHandle(STD_INPUT_HANDLE);
  WinRefreshTermSize();
  while (!*(volatile uint64_t *)ul) {
    DWORD wait = WaitForSingleObject(stdin_handle, 50);
    if (wait != WAIT_OBJECT_0)
      continue;
    if (!ReadConsoleInput(stdin_handle, buf, 128, &nread))
      continue;
    for (DWORD i = 0; i < nread; i++) {
      switch (buf[i].EventType) {
      case KEY_EVENT: {
        KEY_EVENT_RECORD *ptr = &buf[i].Event.KeyEvent;
        if (!ptr->bKeyDown)
          break;
        WORD vk = ptr->wVirtualKeyCode;
        // Ignore bare modifier / lock keys without character output.
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU ||
            vk == VK_LWIN || vk == VK_RWIN || vk == VK_CAPITAL ||
            vk == VK_SCROLL)
          break;
        int64_t flags = 0;
        if (ptr->dwControlKeyState & CAPSLOCK_ON)
          flags |= SCF_CAPS;
        if (ptr->dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED))
          flags |= SCF_CTRL;
        if (ptr->dwControlKeyState & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED))
          flags |= SCF_ALT;
        if (ptr->dwControlKeyState & SHIFT_PRESSED)
          flags |= SCF_SHIFT;

        switch (vk) {
        case VK_BACK:
          SendOut(CH_BACKSPACE, SC_BACKSPACE | flags);
          break;
        case VK_TAB:
          SendOut('\t', SC_TAB | flags);
          break;
        case VK_RETURN:
          SendOut('\n', SC_ENTER | flags);
          break;
        case VK_ESCAPE:
          SendOut(CH_ESC, SC_ESC | flags);
          break;
        case VK_SPACE:
          SendOut(' ', K2SC(' ') | flags);
          break;
        case VK_PRIOR:
          SendOut(0, SC_PAGE_UP | flags);
          break;
        case VK_NEXT:
          SendOut(0, SC_PAGE_DOWN | flags);
          break;
        case VK_END:
          SendOut(0, SC_END | flags);
          break;
        case VK_HOME:
          SendOut(0, SC_HOME | flags);
          break;
        case VK_LEFT:
          SendOut(0, SC_CURSOR_LEFT | flags);
          break;
        case VK_RIGHT:
          SendOut(0, SC_CURSOR_RIGHT | flags);
          break;
        case VK_UP:
          SendOut(0, SC_CURSOR_UP | flags);
          break;
        case VK_DOWN:
          SendOut(0, SC_CURSOR_DOWN | flags);
          break;
        case VK_INSERT:
          SendOut(0, SC_INS | flags);
          break;
        case VK_DELETE:
          SendOut(0, SC_DELETE | flags);
          break;
        case VK_F1 ... VK_F10:
          SendOut(0, (SC_F1 + vk - VK_F1) | flags);
          break;
        case VK_F11:
          SendOut(0, SC_F11 | flags);
          break;
        case VK_F12:
          SendOut(0, SC_F12 | flags);
          break;
        case VK_NUMLOCK:
          SendOut(0, SC_NUM | flags);
          break;
        case 0x41 ... 0x5A: {
          unsigned char letter = (unsigned char)('a' + (vk - 0x41));
          unsigned char ch = (flags & SCF_CTRL)
                                 ? (unsigned char)(CH_CTRLA + (vk - 0x41))
                                 : (unsigned char)ptr->uChar.AsciiChar;
          if (!ch)
            ch = (flags & SCF_SHIFT) ? (unsigned char)toupper(letter) : letter;
          int64_t sc = K2SC(letter);
          if (sc > 0)
            SendOut(ch, sc | flags);
          break;
        }
        default: {
          unsigned char ch = (unsigned char)ptr->uChar.AsciiChar;
          if (ch != 0) {
            int64_t sc = K2SC(ch);
            if (sc > 0)
              SendOut(ch, sc | flags);
          }
          break;
        }
        }
      } break;
      case WINDOW_BUFFER_SIZE_EVENT: {
        WinRefreshTermSize();
      } break;
      case MOUSE_EVENT: {
        MOUSE_EVENT_RECORD *ptr = &buf[i].Event.MouseEvent;
        if (ptr->dwEventFlags & MOUSE_WHEELED) {
          SHORT delta = (SHORT)HIWORD(ptr->dwButtonState);
          if (delta > 0)
            ms_z--;
          else if (delta < 0)
            ms_z++;
        }
        if (ms_cb) {
          int64_t lr = 0;
          if (ptr->dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED)
            lr |= 0b10;
          if (ptr->dwButtonState & RIGHTMOST_BUTTON_PRESSED)
            lr |= 0b01;
          int64_t mx = ptr->dwMousePosition.X;
          int64_t my = ptr->dwMousePosition.Y;
          CONSOLE_SCREEN_BUFFER_INFO scrn;
          if (stdout_handle != INVALID_HANDLE_VALUE && stdout_handle != NULL &&
              GetConsoleScreenBufferInfo(stdout_handle, &scrn)) {
            mx -= scrn.srWindow.Left;
            my -= scrn.srWindow.Top;
          }
          if (mx < 0)
            mx = 0;
          if (my < 0)
            my = 0;
          SetWriteNP(1);
          FFI_CALL_TOS_4(ms_cb, mx * 8 + 4, my * 8 + 4, ms_z, lr);
        }
      } break;
      }
    }
  }
}
#  endif
#endif
