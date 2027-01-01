/* Win32 adapter: AttoXP nodes as real STATIC, BUTTON and trackbar controls. Win32 has
 * no layout containers, so columns and rows are tracked here and laid out by hand. */
#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "attoxp_app.h"
#include "attoxp_smoke.h"
#include "attoxp_wire_v1.h"
#include "../shared/attoxp_drain_epoch.h"

#define WM_AXP_DRAIN (WM_APP + 1)
#define SMOKE_TIMER 1
#define MARGIN 24
#define GAP 12
#define BUTTON_HEIGHT 32
#define TEXT_HEIGHT 24
#define SWITCH_SIZE 24
#define SLIDER_WIDTH 200
#define SLIDER_HEIGHT 32

typedef struct node {
  HWND hwnd; /* NULL for containers */
  uint32_t kind, parent;
  int width, height;
  axp_ui_handle_v1 token;
  axp_wire_slider slider; /* what the guest last said */
  int live;
} node;

static axp_app *g_app;
static axp_drain_epoch g_epoch = AXP_DRAIN_EPOCH_INIT;
static node g_nodes[AXP_UI_MAX_NODES + 1u];
static HWND g_window;
static DWORD g_ui_thread;
static HFONT g_font;
static axp_smoke g_smoke;
static int g_exit_code;

static int is_pressable(uint32_t kind) { return kind == AXP_NODE_BUTTON || kind == AXP_NODE_SWITCH; }
/* Kinds with their own window. The rest are containers. */
static int is_control(uint32_t kind) {
  return kind == AXP_NODE_TEXT || kind == AXP_NODE_SLIDER || is_pressable(kind);
}

static int is_ui(void *ctx) { (void)ctx; return GetCurrentThreadId() == g_ui_thread; }

static void post_drain(void *ctx, axp_app *app) {
  (void)ctx;
  axp_drain_ticket ticket;
  if (!axp_drain_snapshot(&g_epoch, (uintptr_t)app, &ticket)) return;
  /* Win32 WPARAM/LPARAM are pointer-width: split the full 64-bit epoch so
   * 32-bit builds also retain the nonwrapping generation. Do not queue
   * an unowned app pointer for later dereferencing. */
  PostMessageW(g_window, WM_AXP_DRAIN,
               (WPARAM)(uint32_t)ticket.generation,
               (LPARAM)(uint32_t)(ticket.generation >> 32));
}

static int to_wide(const char *text, wchar_t *out, int capacity) {
  return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, out, capacity);
}

/* Lays out a node's children and returns the size it occupies. */
static void layout(uint32_t id, int x, int y, int *out_w, int *out_h) {
  node *n = &g_nodes[id];
  if (is_control(n->kind)) {
    MoveWindow(n->hwnd, x, y, n->width, n->height, TRUE);
    *out_w = n->width;
    *out_h = n->height;
    return;
  }
  int cx = x, cy = y, w = 0, h = 0;
  for (uint32_t child = 1; child <= AXP_UI_MAX_NODES; ++child) {
    if (!g_nodes[child].live || g_nodes[child].parent != id) continue;
    int cw, ch;
    layout(child, cx, cy, &cw, &ch);
    if (n->kind == AXP_NODE_COLUMN) {
      cy += ch + GAP;
      w = cw > w ? cw : w;
      h = cy - y - GAP;
    } else {
      cx += cw + GAP;
      h = ch > h ? ch : h;
      w = cx - x - GAP;
    }
  }
  *out_w = w;
  *out_h = h;
}
static void relayout(void) {
  if (!g_nodes[1].live) return;
  int w, h;
  layout(1, MARGIN, MARGIN, &w, &h);
}

static void measure(node *n, const wchar_t *text) {
  if (n->kind == AXP_NODE_SWITCH) {
    n->width = n->height = SWITCH_SIZE;
    return;
  }
  if (n->kind == AXP_NODE_SLIDER) {
    n->width = SLIDER_WIDTH;
    n->height = SLIDER_HEIGHT;
    return;
  }
  HDC dc = GetDC(g_window);
  HGDIOBJ old = SelectObject(dc, g_font);
  SIZE size = {0, 0};
  GetTextExtentPoint32W(dc, text, (int)wcslen(text), &size);
  SelectObject(dc, old);
  ReleaseDC(g_window, dc);
  n->width = size.cx + (n->kind == AXP_NODE_BUTTON ? 32 : 4);
  n->height = n->kind == AXP_NODE_BUTTON ? BUTTON_HEIGHT : TEXT_HEIGHT;
  if (n->kind == AXP_NODE_BUTTON && n->width < 64) n->width = 64;
}

/* BS_CHECKBOX never flips itself, so the box always shows the guest's value. */
static int show_switch(HWND box, const char *text) {
  if (strcmp(text, "0") != 0 && strcmp(text, "1") != 0) return 0;
  SendMessageW(box, BM_SETCHECK, text[0] == '1' ? BST_CHECKED : BST_UNCHECKED, 0);
  return 1;
}

/* Trackbar positions are 32-bit, so it runs from 0 to max - min. */
static int show_slider(node *n, const char *text) {
  if (!axp_wire_parse_slider((const uint8_t *)text, strlen(text), &n->slider)) return 0;
  SendMessageW(n->hwnd, TBM_SETRANGEMIN, FALSE, 0);
  SendMessageW(n->hwnd, TBM_SETRANGEMAX, FALSE, (LPARAM)(n->slider.max - n->slider.min));
  SendMessageW(n->hwnd, TBM_SETPOS, TRUE, (LPARAM)(n->slider.value - n->slider.min));
  return 1;
}

static axp_ui_result create_node(void *ctx, uint32_t id, uint32_t kind, uint32_t parent,
                                 const char *text, const axp_ui_handle_v1 *token) {
  (void)ctx;
  /* layout() treats anything that is not a control as a container, so an unknown
   * kind must be refused here or it becomes an invisible empty row. */
  if (kind != AXP_NODE_COLUMN && kind != AXP_NODE_ROW && !is_control(kind))
    return AXP_UI_UNSUPPORTED;
  node *n = &g_nodes[id];
  memset(n, 0, sizeof *n);
  n->kind = kind;
  n->parent = parent;
  n->live = 1;
  if (is_control(kind)) {
    wchar_t wide[AXP_UI_MAX_TEXT_BYTES + 1u];
    if (!to_wide(text, wide, (int)(AXP_UI_MAX_TEXT_BYTES + 1u))) return AXP_UI_BAD_ARGUMENT;
    const DWORD style = WS_CHILD | WS_VISIBLE |
                        (kind == AXP_NODE_BUTTON   ? BS_PUSHBUTTON
                         : kind == AXP_NODE_SWITCH ? BS_CHECKBOX
                         : kind == AXP_NODE_SLIDER ? TBS_HORZ | TBS_NOTICKS
                                                   : SS_LEFT);
    const wchar_t *cls = kind == AXP_NODE_SLIDER ? TRACKBAR_CLASSW : is_pressable(kind) ? L"BUTTON" : L"STATIC";
    n->hwnd = CreateWindowExW(0, cls, kind == AXP_NODE_SWITCH || kind == AXP_NODE_SLIDER ? L"" : wide, style, 0, 0, 10, 10,
                              g_window, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    if (!n->hwnd) return AXP_UI_UNSUPPORTED;
    if (kind == AXP_NODE_SWITCH && !show_switch(n->hwnd, text)) return AXP_UI_BAD_ARGUMENT;
    if (kind == AXP_NODE_SLIDER && !show_slider(n, text)) return AXP_UI_BAD_ARGUMENT;
    SendMessageW(n->hwnd, WM_SETFONT, (WPARAM)g_font, TRUE);
    measure(n, wide);
    if (token) n->token = *token;
  }
  relayout();
  return AXP_UI_OK;
}

static axp_ui_result set_text(void *ctx, uint32_t id, const char *text) {
  (void)ctx;
  if (g_nodes[id].kind == AXP_NODE_SWITCH)
    return show_switch(g_nodes[id].hwnd, text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if (g_nodes[id].kind == AXP_NODE_SLIDER)
    return show_slider(&g_nodes[id], text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  wchar_t wide[AXP_UI_MAX_TEXT_BYTES + 1u];
  if (!to_wide(text, wide, (int)(AXP_UI_MAX_TEXT_BYTES + 1u))) return AXP_UI_BAD_ARGUMENT;
  if (!SetWindowTextW(g_nodes[id].hwnd, wide)) return AXP_UI_UNSUPPORTED;
  measure(&g_nodes[id], wide);
  relayout();
  return AXP_UI_OK;
}

static axp_ui_result remove_node(void *ctx, uint32_t id) {
  (void)ctx;
  if (g_nodes[id].hwnd) DestroyWindow(g_nodes[id].hwnd);
  memset(&g_nodes[id], 0, sizeof g_nodes[id]);
  relayout();
  return AXP_UI_OK;
}

static void quarantined(void *ctx, axp_ui_result why) {
  (void)ctx;
  wchar_t message[64];
  swprintf(message, 64, L"This app stopped (error %d).", (int)why);
  CreateWindowExW(0, L"STATIC", message, WS_CHILD | WS_VISIBLE, MARGIN, MARGIN, 320, TEXT_HEIGHT, g_window, NULL,
                  GetModuleHandleW(NULL), NULL);
}

static int smoke_press(void *ctx, uint32_t id) {
  (void)ctx;
  if (id > AXP_UI_MAX_NODES || !g_nodes[id].live || !is_pressable(g_nodes[id].kind)) return 0;
  /* BM_CLICK takes the control's own path to WM_COMMAND. It can be dropped when
   * the parent is inactive, as on a CI desktop, so activate it first. */
  SetActiveWindow(g_window);
  SendMessageW(g_nodes[id].hwnd, BM_CLICK, 0, 0);
  return 1;
}

static int smoke_pick(void *ctx, uint32_t id, int64_t value) {
  (void)ctx;
  if (id > AXP_UI_MAX_NODES || !g_nodes[id].live || g_nodes[id].kind != AXP_NODE_SLIDER) return 0;
  const HWND bar = g_nodes[id].hwnd;
  const uint32_t before = axp_app_pending_events(g_app);
  /* One step up is a real wheel notch (down moves a trackbar up), one step down is a
   * real arrow key and the minimum is a real drag to the far left. A drag can't hit
   * other values exactly, so those send the two messages it ends in. */
  if (value == g_nodes[id].slider.value + 1) {
    SendMessageW(bar, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)-WHEEL_DELTA), 0);
  } else if (value == g_nodes[id].slider.value - 1) {
    SendMessageW(bar, WM_KEYDOWN, VK_LEFT, 1);
    SendMessageW(bar, WM_KEYUP, VK_LEFT, 1);
  } else if (value == g_nodes[id].slider.min) {
    RECT thumb = {0};
    SendMessageW(bar, TBM_GETTHUMBRECT, 0, (LPARAM)&thumb);
    const int x = (thumb.left + thumb.right) / 2, y = (thumb.top + thumb.bottom) / 2;
    for (int way = 0; way < 4; ++way) {
      printf("PROBE way=%d start pos=%d\n", way, (int)SendMessageW(bar, TBM_GETPOS, 0, 0));
      SendMessageW(bar, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
      SendMessageW(bar, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x / 2, y));
      printf("PROBE dragged capture=%d pos=%d\n", GetCapture() == bar, (int)SendMessageW(bar, TBM_GETPOS, 0, 0));
      if (way == 0) { SetCapture(g_window); ReleaseCapture(); }
      if (way == 1) SendMessageW(bar, WM_CANCELMODE, 0, 0);
      if (way == 2) { SendMessageW(bar, WM_KEYDOWN, VK_ESCAPE, 1); SendMessageW(bar, WM_KEYUP, VK_ESCAPE, 1); }
      if (way == 3) ReleaseCapture();
      printf("PROBE interrupted pos=%d pending=%u before=%u capture=%d\n", (int)SendMessageW(bar, TBM_GETPOS, 0, 0), (unsigned)axp_app_pending_events(g_app), (unsigned)before, GetCapture() == bar);
      SendMessageW(bar, WM_MOUSEMOVE, 0, MAKELPARAM(x / 3, y));
      printf("PROBE hover pos=%d\n", (int)SendMessageW(bar, TBM_GETPOS, 0, 0));
      SendMessageW(bar, WM_LBUTTONUP, 0, MAKELPARAM(x / 3, y));
      printf("PROBE up pos=%d pending=%u\n", (int)SendMessageW(bar, TBM_GETPOS, 0, 0), (unsigned)axp_app_pending_events(g_app));
      SendMessageW(bar, TBM_SETPOS, TRUE, (LPARAM)(g_nodes[id].slider.value - g_nodes[id].slider.min));
    }
    fflush(stdout);
    SendMessageW(bar, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(bar, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x / 2, y));
    SendMessageW(bar, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(0, y));
    SendMessageW(bar, WM_LBUTTONUP, 0, MAKELPARAM(0, y));
  } else {
    SendMessageW(bar, TBM_SETPOS, TRUE, (LPARAM)(value - g_nodes[id].slider.min));
    SendMessageW(g_window, WM_HSCROLL, TB_THUMBPOSITION, (LPARAM)bar);
    SendMessageW(g_window, WM_HSCROLL, TB_ENDTRACK, (LPARAM)bar);
  }
  return axp_app_pending_events(g_app) == before + 1; /* reported exactly once */
}

static int smoke_read(void *ctx, uint32_t id, char *out, size_t capacity) {
  (void)ctx;
  if (id > AXP_UI_MAX_NODES || !g_nodes[id].hwnd) return 0;
  if (g_nodes[id].kind == AXP_NODE_SLIDER) {
    const long long min = g_nodes[id].slider.min;
    const int n = snprintf(out, capacity, "%lld %lld %lld",
                           min + (long long)SendMessageW(g_nodes[id].hwnd, TBM_GETPOS, 0, 0), min,
                           min + (long long)SendMessageW(g_nodes[id].hwnd, TBM_GETRANGEMAX, 0, 0));
    return n > 0 && (size_t)n < capacity;
  }
  if (g_nodes[id].kind == AXP_NODE_SWITCH) {
    if (capacity < 2) return 0;
    strcpy(out, SendMessageW(g_nodes[id].hwnd, BM_GETCHECK, 0, 0) == BST_CHECKED ? "1" : "0");
    return 1;
  }
  wchar_t wide[AXP_UI_MAX_TEXT_BYTES + 1u];
  GetWindowTextW(g_nodes[id].hwnd, wide, (int)(AXP_UI_MAX_TEXT_BYTES + 1u));
  return WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, (int)capacity, NULL, NULL) > 0;
}

static int smoke_ready(void *ctx) {
  (void)ctx;
  return IsWindowVisible(g_window);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_AXP_DRAIN: {
      const uint64_t generation = (uint64_t)(uint32_t)wparam |
                                  ((uint64_t)(uint32_t)lparam << 32);
      const axp_drain_ticket ticket = {(uintptr_t)g_app, generation};
      /* No raw callback pointer is consumed. Old messages cannot wake a
       * new app at the same malloc address after scene retirement. */
      if (g_app && axp_drain_accepts(&g_epoch, ticket, (uintptr_t)g_app))
        axp_app_drain(g_app);
      return 0;
    }
    case WM_COMMAND: {
      const uint32_t id = (uint32_t)LOWORD(wparam);
      /* WM_COMMAND with a forged button id and NULL/alien HWND must not
       * exercise a valid scene capability. Require its real child control. */
      if (HIWORD(wparam) == BN_CLICKED && id >= 1 && id <= AXP_UI_MAX_NODES &&
          g_app && g_nodes[id].live && is_pressable(g_nodes[id].kind) &&
          g_nodes[id].hwnd && (HWND)lparam == g_nodes[id].hwnd &&
          GetParent(g_nodes[id].hwnd) == g_window)
        axp_app_press(g_app, g_nodes[id].token);
      return 0;
    }
    case WM_HSCROLL: {
      printf("PROBE hscroll code=%u pos=%u\n", (unsigned)LOWORD(wparam), (unsigned)HIWORD(wparam));
      /* Letting go of a key sends TB_ENDTRACK and a wheel notch sends only
       * TB_THUMBPOSITION. A drag ends in both: the first puts the slider back, so
       * the second finds nothing to report. As with WM_COMMAND, the message must
       * name one of our own live sliders. */
      if ((LOWORD(wparam) != TB_ENDTRACK && LOWORD(wparam) != TB_THUMBPOSITION) || !lparam || !g_app) return 0;
      for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
        node *n = &g_nodes[id];
        if (!n->live || n->kind != AXP_NODE_SLIDER || n->hwnd != (HWND)lparam) continue;
        const int64_t picked = n->slider.min + (int64_t)SendMessageW(n->hwnd, TBM_GETPOS, 0, 0);
        SendMessageW(n->hwnd, TBM_SETPOS, TRUE, (LPARAM)(n->slider.value - n->slider.min));
        if (picked != n->slider.value) axp_app_press_slider(g_app, n->token, picked);
        break;
      }
      return 0;
    }
    case WM_TIMER: {
      static const axp_smoke_driver driver = {NULL, smoke_press, smoke_read, smoke_ready, smoke_pick};
      const axp_smoke_status status = axp_smoke_tick(&g_smoke, g_app, &driver);
      if (status != AXP_SMOKE_RUNNING) {
        KillTimer(hwnd, SMOKE_TIMER);
        char line[512];
        axp_smoke_report(&g_smoke, g_app, "windows", line, sizeof line);
        puts(line);
        fflush(stdout);
        g_exit_code = status == AXP_SMOKE_PASS ? 0 : 1;
        DestroyWindow(hwnd);
      }
      return 0;
    }
    case WM_DESTROY:
      PostQuitMessage(g_exit_code);
      return 0;
    default:
      return DefWindowProcW(hwnd, message, wparam, lparam);
  }
}

int main(void) {
  g_ui_thread = GetCurrentThreadId();
  SetProcessDPIAware();
  const INITCOMMONCONTROLSEX controls = {sizeof controls, ICC_BAR_CLASSES};
  InitCommonControlsEx(&controls);
  HINSTANCE instance = GetModuleHandleW(NULL);
  WNDCLASSW cls = {0};
  cls.lpfnWndProc = window_proc;
  cls.hInstance = instance;
  cls.lpszClassName = L"AttoXPWindow";
  cls.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
  cls.hCursor = LoadCursor(NULL, IDC_ARROW);
  RegisterClassW(&cls);
  g_window = CreateWindowExW(0, cls.lpszClassName, L"AttoXP", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT,
                             CW_USEDEFAULT, 520, 360, NULL, NULL, instance, NULL);
  if (!g_window) return 1;
  NONCLIENTMETRICSW metrics;
  metrics.cbSize = sizeof metrics;
  SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0);
  g_font = CreateFontIndirectW(&metrics.lfMessageFont);

  const axp_adapter_v1 adapter = {
      sizeof adapter, 0, NULL, is_ui, post_drain, create_node, set_text, remove_node, NULL, quarantined,
  };
  const axp_ui_result created = axp_app_create(axp_guest_linked(), &adapter, &g_app);
  axp_ui_result started = created;
  if (created == AXP_UI_OK) {
    started = axp_drain_bind(&g_epoch, (uintptr_t)g_app)
                  ? axp_app_start(g_app) : AXP_UI_BAD_ARGUMENT;
    if (started != AXP_UI_OK) {
      axp_app *retiring = g_app;
      g_app = NULL;
      axp_drain_retire(&g_epoch, (uintptr_t)retiring);
      axp_app_close(retiring);
      axp_app_destroy(retiring);
    }
  }
  ShowWindow(g_window, SW_SHOWDEFAULT);
  UpdateWindow(g_window);
  const int smoke = getenv("AXP_SMOKE") != NULL;
  if (smoke && started == AXP_UI_OK) {
    /* Real native Win32 negative proof on both Counter and Navigation.
     * Previously this forged WM_COMMAND added an event without a click. */
    for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
      if (!g_nodes[id].live || !is_pressable(g_nodes[id].kind)) continue;
      /* Each vector must leave the production scene event queue unchanged.
       * Real BM_CLICK remains exercised by the normal UI smoke driver. */
      const struct {
        WPARAM wparam;
        LPARAM lparam;
      } forgeries[] = {
        {MAKEWPARAM(id, BN_CLICKED), 0},
        {MAKEWPARAM(id, BN_CLICKED), (LPARAM)g_window},
        {MAKEWPARAM(0, BN_CLICKED), (LPARAM)g_nodes[id].hwnd},
        {MAKEWPARAM(id, BN_DOUBLECLICKED), (LPARAM)g_nodes[id].hwnd},
      };
      const uint32_t before = axp_app_pending_events(g_app);
      for (size_t n = 0; n < sizeof forgeries / sizeof forgeries[0]; ++n) {
        SendMessageW(g_window, WM_COMMAND, forgeries[n].wparam, forgeries[n].lparam);
        if (axp_app_pending_events(g_app) != before) {
          fprintf(stderr, "ATTOXP_WIN32_FORGED_BUTTON_COMMAND_ACCEPTED case=%u\n", (unsigned)n);
          return 93;
        }
        printf("ATTOXP_WIN32_FORGED_BUTTON_COMMAND_REJECTED case=%u\n", (unsigned)n);
      }
      /* A bogus WM_APP drain must not dereference the supplied pointer. */
      SendMessageW(g_window, WM_AXP_DRAIN, 0, (LPARAM)1);
      if (axp_app_pending_events(g_app) != before) return 94;
      puts("ATTOXP_WIN32_STALE_DRAIN_POINTER_REJECTED");
      break;
    }
  }
  if (started != AXP_UI_OK) {
    fprintf(stderr, "AXP_SMOKE FAIL start status=%d\n", started);
    if (smoke) return 1;
  } else if (smoke) {
    axp_smoke_begin(&g_smoke, axp_smoke_linked());
    SetTimer(g_window, SMOKE_TIMER, 20, NULL);
  }
  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (g_app) {
    axp_app *retiring = g_app;
    g_app = NULL;
    axp_drain_retire(&g_epoch, (uintptr_t)retiring);
    axp_app_close(retiring);
    axp_app_destroy(retiring);
  }
  DeleteObject(g_font);
  return (int)msg.wParam;
}
