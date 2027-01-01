/* Win32 adapter: AttoXP nodes as real STATIC, BUTTON, EDIT and trackbar controls. Win32
 * has no layout containers, so columns and rows are tracked here and laid out by hand. */
#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <imm.h>
#include <objbase.h>
#include <oleacc.h>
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
#define FIELD_WIDTH 240
#define FIELD_HEIGHT 24

typedef struct node {
  HWND hwnd; /* NULL for containers */
  uint32_t kind, parent;
  int width, height;
  axp_ui_handle_v1 token;
  axp_wire_slider slider; /* what the guest last said */
  int live;
} node;

/* One line of text. The user's typing stays as it is; only a new revision from the
 * guest replaces it. An input method's unfinished word is not in the EDIT's own text. */
typedef struct field_state {
  int64_t field; /* names the field, also when its node is rebuilt */
  int64_t revision;
  wchar_t label[AXP_UI_MAX_TEXT_BYTES + 1u], word[AXP_UI_MAX_FIELD_BYTES + 1u];
  int unsent, replacing, labelled;
} field_state;

static axp_app *g_app;
static axp_drain_epoch g_epoch = AXP_DRAIN_EPOCH_INIT;
static node g_nodes[AXP_UI_MAX_NODES + 1u];
static HWND g_window;
static DWORD g_ui_thread;
static HFONT g_font;
static axp_smoke g_smoke;
static int g_exit_code;
/* A removed field that the user is typing in. If the same commit creates it again,
 * this control is used again: a new one would lose the focus, the cursor and any word
 * the input method has not finished. */
static HWND g_parked;
static HWND g_focus; /* gets the focus back when the window becomes active again */
static int g_letting_go, g_interrupted; /* see slider_proc */

static int is_pressable(uint32_t kind) { return kind == AXP_NODE_BUTTON || kind == AXP_NODE_SWITCH; }
/* Kinds with their own window. The rest are containers. */
static int is_control(uint32_t kind) {
  return kind == AXP_NODE_TEXT || kind == AXP_NODE_SLIDER || kind == AXP_NODE_FIELD || is_pressable(kind);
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
  if (n->kind == AXP_NODE_FIELD) {
    n->width = FIELD_WIDTH;
    n->height = FIELD_HEIGHT;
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

/* A trackbar sends the same messages when the user lets go as when something else
 * takes the mouse in the middle of a drag. Only the first has a button-up around it. */
static LRESULT CALLBACK slider_proc(HWND bar, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
  (void)id;
  (void)data;
  if (message == WM_LBUTTONUP) g_letting_go = 1;
  if (message == WM_CAPTURECHANGED) g_interrupted = !g_letting_go;
  const LRESULT result = DefSubclassProc(bar, message, wparam, lparam);
  if (message == WM_LBUTTONUP) g_letting_go = 0;
  if (message == WM_CAPTURECHANGED) g_interrupted = 0;
  return result;
}

/* Written out because SDKs differ in which library has them. */
static const GUID ACC_PROP_SERVICES = {0xb5f8350b, 0x0548, 0x48b1, {0xa6, 0xee, 0x88, 0xbd, 0x00, 0xb4, 0xa5, 0xe7}};
static const GUID ACC_PROP_SERVICES_IID = {0x6e26e776, 0x04f0, 0x495d, {0x80, 0xe4, 0x33, 0x30, 0x35, 0x2e, 0x31, 0x69}};
static const GUID ACC_NAME = {0x608d3df8, 0x8128, 0x4aa7, {0xa4, 0x28, 0xf5, 0x5e, 0x49, 0x26, 0x72, 0x91}};

/* Gives a control the name a screen reader says, or takes it away if `name` is NULL. The
 * control works without one, so failures are ignored. */
static void set_accessible_name(HWND hwnd, const wchar_t *name) {
  static IAccPropServices *services;
  if (!services && FAILED(CoCreateInstance(&ACC_PROP_SERVICES, NULL, CLSCTX_INPROC_SERVER, &ACC_PROP_SERVICES_IID,
                                           (void **)&services))) {
    services = NULL;
    return;
  }
  if (name) services->lpVtbl->SetHwndPropStr(services, hwnd, (DWORD)OBJID_CLIENT, CHILDID_SELF, ACC_NAME, name);
  else services->lpVtbl->ClearHwndProps(services, hwnd, (DWORD)OBJID_CLIENT, CHILDID_SELF, &ACC_NAME, 1);
}

static field_state *field_of(HWND edit) { return (field_state *)GetWindowLongPtrW(edit, GWLP_USERDATA); }

static node *node_of(HWND hwnd) {
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (g_nodes[id].live && g_nodes[id].hwnd == hwnd) return &g_nodes[id];
  return NULL;
}

/* What the user sees. An unfinished word takes the place of the selection. The caller
 * frees it. */
static wchar_t *field_text(HWND edit) {
  const field_state *s = field_of(edit);
  const size_t length = (size_t)GetWindowTextLengthW(edit), word = wcslen(s->word);
  wchar_t *text = calloc(length + word + 1, sizeof *text);
  if (!text) return NULL;
  GetWindowTextW(edit, text, (int)length + 1);
  if (word) {
    DWORD from = 0, to = 0;
    SendMessageW(edit, EM_GETSEL, (WPARAM)&from, (LPARAM)&to);
    memmove(text + from + word, text + to, (length - to + 1) * sizeof *text);
    memcpy(text + from, s->word, word * sizeof *text);
  }
  return text;
}

static void replace_field_text(HWND edit, const wchar_t *text, DWORD cursor) {
  field_state *s = field_of(edit);
  s->replacing = 1;
  SetWindowTextW(edit, text);
  SendMessageW(edit, EM_SETSEL, cursor, (LPARAM)cursor);
  SendMessageW(edit, EM_SCROLLCARET, 0, 0);
  s->replacing = 0;
}

static int is_high(wchar_t unit) { return unit >= 0xD800 && unit < 0xDC00; }
static int is_low(wchar_t unit) { return unit >= 0xDC00 && unit < 0xE000; }

/* True if text[at] belongs to the character before it. */
static int continues(const wchar_t *text, size_t at) {
  WORD type = 0;
  if (at == 0) return 0;
  if (is_low(text[at]) || text[at] == 0x200D || text[at - 1] == 0x200D) return 1;
  if (is_high(text[at])) return text[at] == 0xD83C && text[at + 1] >= 0xDFFB; /* skin colors */
  return GetStringTypeW(CT_CTYPE3, text + at, 1, &type) && (type & (C3_NONSPACING | C3_DIACRITIC)) && text[at] > 0x7F &&
         !(type & C3_ALPHA);
}

/* Control characters and broken surrogates become spaces, and text that is too long is
 * cut after a whole character. Returns 0 while only the first half of a typed emoji is
 * there; Windows sends the other half in the next message. */
static int tidy_field(HWND edit) {
  wchar_t *text = field_text(edit);
  if (!text) return 0;
  DWORD cursor = 0;
  SendMessageW(edit, EM_GETSEL, 0, (LPARAM)&cursor);
  if (cursor && cursor <= wcslen(text) && is_high(text[cursor - 1]) && !is_low(text[cursor])) {
    free(text);
    return 0;
  }
  int changed = 0;
  size_t bytes = 0;
  for (size_t at = 0; text[at]; ++at) {
    const size_t units = is_high(text[at]) && is_low(text[at + 1]) ? 2 : 1;
    char utf8[8] = "";
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text + at, (int)units, utf8, sizeof utf8, NULL, NULL);
    if (size <= 0 || !axp_wire_valid_line((const uint8_t *)utf8, (size_t)size)) {
      text[at] = L' ';
      changed = 1;
    }
    bytes += size > 0 ? (size_t)size : 1;
    if (bytes > AXP_UI_MAX_FIELD_BYTES) {
      while (continues(text, at)) --at;
      text[at] = 0;
      changed = 1;
      break;
    }
    at += units - 1;
  }
  if (changed) replace_field_text(edit, text, cursor);
  free(text);
  return 1;
}

/* Sends the whole text. While an input method is composing, text the runtime refuses
 * waits until the word is finished. */
static void report_field(HWND edit) {
  field_state *s = field_of(edit);
  const node *n = node_of(edit);
  /* An EDIT often draws its text without a paint message, but the label needs one. */
  const int labelled = !GetWindowTextLengthW(edit) && !s->word[0];
  if (labelled != s->labelled) InvalidateRect(edit, NULL, TRUE);
  s->labelled = labelled;
  if (!g_app || !n || s->replacing) return;
  s->unsent = 1;
  if (!s->word[0] && !tidy_field(edit)) return;
  wchar_t *text = field_text(edit);
  const int size = text ? WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL) : 0;
  char *utf8 = size > 0 ? malloc((size_t)size) : NULL;
  if (utf8 && WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, size, NULL, NULL) == size)
    s->unsent = axp_app_edit(g_app, n->token, s->revision, utf8, (size_t)size - 1) == AXP_UI_QUOTA;
  free(utf8);
  free(text);
}

/* Tells the input method that the word is over. Some insert the word themselves then,
 * also later through messages, and others drop it. */
static void end_composing(HWND edit, int keep) {
  field_state *s = field_of(edit);
  if (!s->word[0]) return;
  wchar_t word[AXP_UI_MAX_FIELD_BYTES + 1u];
  wcscpy(word, s->word);
  s->word[0] = 0;
  wchar_t *before = field_text(edit);
  const int replacing = s->replacing;
  s->replacing = 1;
  HIMC input = ImmGetContext(edit);
  if (input) {
    ImmNotifyIME(input, NI_COMPOSITIONSTR, keep ? CPS_COMPLETE : CPS_CANCEL, 0);
    ImmReleaseContext(edit, input);
  }
  MSG typed;
  while (PeekMessageW(&typed, edit, WM_CHAR, WM_CHAR, PM_REMOVE) || PeekMessageW(&typed, edit, WM_IME_CHAR, WM_IME_CHAR, PM_REMOVE))
    DispatchMessageW(&typed);
  s->word[0] = 0;
  wchar_t *after = field_text(edit);
  if (keep && before && after && wcscmp(before, after) == 0) SendMessageW(edit, EM_REPLACESEL, TRUE, (LPARAM)word);
  s->replacing = replacing;
  free(after);
  free(before);
}

/* Before any press, which must see the text the user sees. */
static void finish_typing(void) {
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
    if (!g_nodes[id].live || g_nodes[id].kind != AXP_NODE_FIELD) continue;
    end_composing(g_nodes[id].hwnd, 1);
    report_field(g_nodes[id].hwnd);
  }
}

static int show_field(HWND edit, const char *text) {
  field_state *s = field_of(edit);
  axp_wire_field guest;
  if (!axp_wire_parse_field((const uint8_t *)text, strlen(text), &guest)) return 0;
  const int label = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)guest.label, (int)guest.label_len,
                                        s->label, (int)AXP_UI_MAX_TEXT_BYTES);
  s->label[label] = 0;
  set_accessible_name(edit, s->label); /* the label is only drawn, and only while empty */
  if (guest.revision != s->revision) {
    wchar_t contents[AXP_UI_MAX_FIELD_BYTES + 1u];
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)guest.contents,
                                           (int)guest.contents_len, contents, (int)AXP_UI_MAX_FIELD_BYTES);
    contents[length] = 0;
    s->revision = guest.revision;
    s->unsent = 0;
    end_composing(edit, 0);
    replace_field_text(edit, contents, (DWORD)length);
  }
  InvalidateRect(edit, NULL, TRUE);
  return 1;
}

/* An EDIT stops at the first line break when it pastes. */
static void paste_line(HWND edit) {
  if (!OpenClipboard(edit)) return;
  HANDLE data = GetClipboardData(CF_UNICODETEXT);
  const wchar_t *text = data ? GlobalLock(data) : NULL;
  wchar_t *line = text ? _wcsdup(text) : NULL;
  if (text) GlobalUnlock(data);
  CloseClipboard();
  if (!line) return;
  wchar_t *out = line;
  for (const wchar_t *at = line; *at; ++at) {
    if (at[0] == L'\r' && at[1] == L'\n') continue;
    *out++ = *at < L' ' || *at == 0x7F ? L' ' : *at;
  }
  *out = 0;
  SendMessageW(edit, EM_REPLACESEL, TRUE, (LPARAM)line);
  free(line);
}

static LRESULT CALLBACK field_proc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
  (void)id;
  (void)data;
  field_state *s = field_of(edit);
  switch (message) {
    case WM_KEYDOWN:
      if (wparam != VK_RETURN) break;
      finish_typing(); /* an Enter that only ends a word arrives as VK_PROCESSKEY */
      if (g_app && node_of(edit)) axp_app_press(g_app, node_of(edit)->token);
      return 0;
    case WM_CHAR:
      /* Enter, Tab and Ctrl+Backspace, which would beep or insert a box. */
      if (wparam == L'\r' || wparam == L'\n' || wparam == L'\t' || wparam == 0x7F) return 0;
      break;
    case WM_PASTE:
      paste_line(edit);
      return 0;
    case WM_IME_COMPOSITION: {
      const LRESULT result = DefSubclassProc(edit, message, wparam, lparam);
      HIMC input = ImmGetContext(edit);
      const LONG size = input ? ImmGetCompositionStringW(input, GCS_COMPSTR, s->word, sizeof s->word - sizeof *s->word) : 0;
      if (input) ImmReleaseContext(edit, input);
      s->word[size > 0 ? (size_t)size / sizeof *s->word : 0] = 0;
      report_field(edit);
      return result;
    }
    case WM_IME_ENDCOMPOSITION: {
      const LRESULT result = DefSubclassProc(edit, message, wparam, lparam);
      s->word[0] = 0;
      report_field(edit);
      return result;
    }
    case WM_PAINT: {
      const LRESULT result = DefSubclassProc(edit, message, wparam, lparam);
      if (GetWindowTextLengthW(edit) || s->word[0]) return result;
      /* EM_SETCUEBANNER needs the version 6 controls. */
      HDC dc = GetDC(edit);
      RECT area;
      SendMessageW(edit, EM_GETRECT, 0, (LPARAM)&area);
      HGDIOBJ old = SelectObject(dc, g_font);
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
      HideCaret(edit);
      DrawTextW(dc, s->label, -1, &area, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      ShowCaret(edit);
      SelectObject(dc, old);
      ReleaseDC(edit, dc);
      return result;
    }
    case WM_DESTROY:
      set_accessible_name(edit, NULL);
      break;
    case WM_NCDESTROY: {
      SetWindowLongPtrW(edit, GWLP_USERDATA, 0);
      RemoveWindowSubclass(edit, field_proc, 0);
      free(s);
      return DefSubclassProc(edit, message, wparam, lparam);
    }
    default: break;
  }
  return DefSubclassProc(edit, message, wparam, lparam);
}

static void discard_parked(void) {
  HWND edit = g_parked;
  g_parked = NULL;
  if (edit) DestroyWindow(edit);
}

static HWND create_field(uint32_t id, int64_t field) {
  if (g_parked && field_of(g_parked)->field == field) {
    HWND edit = g_parked;
    g_parked = NULL;
    SetWindowLongPtrW(edit, GWLP_ID, (LONG_PTR)id);
    return edit;
  }
  field_state *s = calloc(1, sizeof *s);
  if (!s) return NULL;
  s->field = field;
  s->revision = -1;
  /* An EDIT sets its margins for the size it has when it gets its font. */
  HWND edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0,
                              FIELD_WIDTH, FIELD_HEIGHT, g_window, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
  if (!edit || !SetWindowSubclass(edit, field_proc, 0, 0)) {
    if (edit) DestroyWindow(edit);
    free(s);
    return NULL;
  }
  SetWindowLongPtrW(edit, GWLP_USERDATA, (LONG_PTR)s);
  return edit;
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
    if (kind == AXP_NODE_FIELD) {
      n->token = *token;
      n->hwnd = create_field(id, axp_app_field(g_app, *token));
      if (!n->hwnd) return AXP_UI_UNSUPPORTED;
      SendMessageW(n->hwnd, WM_SETFONT, (WPARAM)g_font, TRUE);
      if (!show_field(n->hwnd, text)) return AXP_UI_BAD_ARGUMENT;
      measure(n, wide);
      relayout();
      return AXP_UI_OK;
    }
    const DWORD style = WS_CHILD | WS_VISIBLE | (kind == AXP_NODE_TEXT ? 0 : WS_TABSTOP) |
                        (kind == AXP_NODE_BUTTON   ? BS_PUSHBUTTON
                         : kind == AXP_NODE_SWITCH ? BS_CHECKBOX
                         : kind == AXP_NODE_SLIDER ? TBS_HORZ | TBS_NOTICKS
                                                   : SS_LEFT);
    const wchar_t *cls = kind == AXP_NODE_SLIDER ? TRACKBAR_CLASSW : is_pressable(kind) ? L"BUTTON" : L"STATIC";
    n->hwnd = CreateWindowExW(0, cls, kind == AXP_NODE_SWITCH || kind == AXP_NODE_SLIDER ? L"" : wide, style, 0, 0, 10, 10,
                              g_window, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    if (!n->hwnd) return AXP_UI_UNSUPPORTED;
    if (kind == AXP_NODE_SWITCH && !show_switch(n->hwnd, text)) return AXP_UI_BAD_ARGUMENT;
    if (kind == AXP_NODE_SLIDER && !SetWindowSubclass(n->hwnd, slider_proc, 0, 0)) return AXP_UI_UNSUPPORTED;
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
  if (g_nodes[id].kind == AXP_NODE_FIELD)
    return show_field(g_nodes[id].hwnd, text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  wchar_t wide[AXP_UI_MAX_TEXT_BYTES + 1u];
  if (!to_wide(text, wide, (int)(AXP_UI_MAX_TEXT_BYTES + 1u))) return AXP_UI_BAD_ARGUMENT;
  if (!SetWindowTextW(g_nodes[id].hwnd, wide)) return AXP_UI_UNSUPPORTED;
  measure(&g_nodes[id], wide);
  relayout();
  return AXP_UI_OK;
}

/* A button, switch or slider that is created again is a new control, so it would lose the
 * focus whenever pressing it changes the layout. The runtime doesn't say which new control
 * replaces it, and a wrong guess would make the next key press something else. So the
 * focus only comes back if there are as many controls that look the same as before. */
static struct {
  HWND hwnd; /* NULL outside a commit that removes nodes, or if nothing has the focus */
  int active, gone;
  uint32_t kind, index, count; /* the index-th of `count` controls that look the same */
  int64_t min, max;
  wchar_t text[AXP_UI_MAX_TEXT_BYTES + 1u];
} g_lost;
static int g_removing; /* since the last commit ended */

static int looks_lost(const node *n) {
  if (!n->live || n->kind != g_lost.kind) return 0;
  if (n->kind == AXP_NODE_SLIDER) return n->slider.min == g_lost.min && n->slider.max == g_lost.max;
  if (n->kind != AXP_NODE_BUTTON) return 1; /* a switch has no label */
  wchar_t text[AXP_UI_MAX_TEXT_BYTES + 1u] = L"";
  GetWindowTextW(n->hwnd, text, (int)(AXP_UI_MAX_TEXT_BYTES + 1u));
  return wcscmp(text, g_lost.text) == 0;
}

/* Before the first node of a commit goes. Fields keep their control instead. */
static void remember_focus(void) {
  if (g_removing) return;
  g_removing = 1;
  const HWND focus = GetFocus();
  const node *n = focus ? node_of(focus) : NULL;
  g_lost.active = n != NULL;
  if (!n && g_focus) n = node_of(g_focus); /* the window is not active */
  if (!n || n->kind == AXP_NODE_FIELD) return;
  g_lost.hwnd = n->hwnd;
  g_lost.kind = n->kind;
  g_lost.min = n->slider.min;
  g_lost.max = n->slider.max;
  GetWindowTextW(n->hwnd, g_lost.text, (int)(AXP_UI_MAX_TEXT_BYTES + 1u));
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
    if (!looks_lost(&g_nodes[id])) continue;
    if (g_nodes[id].hwnd == n->hwnd) g_lost.index = g_lost.count;
    ++g_lost.count;
  }
}

static void restore_focus(void) {
  HWND found = NULL;
  uint32_t count = 0;
  for (uint32_t id = 1; g_lost.gone && id <= AXP_UI_MAX_NODES; ++id)
    if (looks_lost(&g_nodes[id]) && count++ == g_lost.index) found = g_nodes[id].hwnd;
  if (g_lost.gone && count != g_lost.count) found = NULL;
  const int gone = g_lost.gone, active = g_lost.active;
  memset(&g_lost, 0, sizeof g_lost);
  g_removing = 0;
  if (!gone) return;
  if (!active) g_focus = found;
  else if (found) SetFocus(found);
}

static axp_ui_result remove_node(void *ctx, uint32_t id) {
  (void)ctx;
  remember_focus();
  HWND hwnd = g_nodes[id].hwnd;
  if (hwnd && hwnd == g_lost.hwnd) g_lost.gone = 1;
  if (hwnd && g_nodes[id].kind == AXP_NODE_FIELD && (GetFocus() == hwnd || g_focus == hwnd)) g_parked = hwnd;
  else if (hwnd) DestroyWindow(hwnd);
  memset(&g_nodes[id], 0, sizeof g_nodes[id]);
  relayout();
  return AXP_UI_OK;
}

/* The order of the window's children is the order for the Tab key and screen readers. A
 * field that was kept while its neighbours were created again is out of place. */
static void order_controls(void) {
  HWND before = NULL;
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
    const HWND hwnd = g_nodes[id].hwnd;
    if (!g_nodes[id].live || !hwnd) continue;
    if (GetWindow(hwnd, GW_HWNDPREV) != before)
      SetWindowPos(hwnd, before ? before : HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    before = hwnd;
  }
}

/* Moves the focus for Tab and Shift+Tab. IsDialogMessage would also take the field's
 * Enter key. While an input method uses Tab, it arrives as VK_PROCESSKEY. */
static int handle_tab(const MSG *msg) {
  if (msg->message != WM_KEYDOWN || msg->wParam != VK_TAB || GetKeyState(VK_CONTROL) < 0) return 0;
  if (msg->hwnd != g_window && !IsChild(g_window, msg->hwnd)) return 0;
  const int back = GetKeyState(VK_SHIFT) < 0;
  const HWND focus = GetFocus();
  /* Going back from NULL finds nothing. From the first child it goes around to the end. */
  const HWND from = focus && IsChild(g_window, focus) ? focus : back ? GetWindow(g_window, GW_CHILD) : NULL;
  const HWND next = GetNextDlgTabItem(g_window, from, back);
  if (!next) return 1;
  SendMessageW(g_window, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0); /* shows where the focus is */
  SetFocus(next);
  if (next != focus && (SendMessageW(next, WM_GETDLGCODE, 0, 0) & DLGC_HASSETSEL)) SendMessageW(next, EM_SETSEL, 0, -1);
  return 1;
}

static void dispatch(const MSG *msg) {
  if (handle_tab(msg)) return;
  TranslateMessage(msg);
  DispatchMessageW(msg);
}

static void committed(void *ctx, uint64_t revision) {
  (void)ctx;
  (void)revision;
  discard_parked();
  order_controls();
  restore_focus();
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (g_nodes[id].live && g_nodes[id].kind == AXP_NODE_FIELD && field_of(g_nodes[id].hwnd)->unsent)
      report_field(g_nodes[id].hwnd);
}

static void quarantined(void *ctx, axp_ui_result why) {
  (void)ctx;
  discard_parked();
  wchar_t message[64];
  swprintf(message, 64, L"This app stopped (error %d).", (int)why);
  CreateWindowExW(0, L"STATIC", message, WS_CHILD | WS_VISIBLE, MARGIN, MARGIN, 320, TEXT_HEIGHT, g_window, NULL,
                  GetModuleHandleW(NULL), NULL);
}

static int smoke_press(void *ctx, uint32_t id) {
  (void)ctx;
  if (id > AXP_UI_MAX_NODES || !g_nodes[id].live) return 0;
  if (g_nodes[id].kind == AXP_NODE_FIELD) {
    const uint32_t before = axp_app_pending_events(g_app);
    SendMessageW(g_nodes[id].hwnd, WM_KEYDOWN, VK_RETURN, 1);
    SendMessageW(g_nodes[id].hwnd, WM_CHAR, L'\r', 1);
    return axp_app_pending_events(g_app) > before;
  }
  if (!is_pressable(g_nodes[id].kind)) return 0;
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
    /* First a drag that loses the mouse: the slider goes back and nothing is reported. */
    const LRESULT shown = SendMessageW(bar, TBM_GETPOS, 0, 0);
    SendMessageW(bar, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(bar, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x / 2, y));
    SetCapture(g_window);
    ReleaseCapture();
    if (SendMessageW(bar, TBM_GETPOS, 0, 0) != shown || axp_app_pending_events(g_app) != before) return 0;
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

/* Goes on typing like a user, without touching the focus or the cursor. Text that isn't
 * ASCII stays an unfinished word until the next call, as with an input method (CI has
 * none), so a field that was rebuilt in between must still be composing. */
static int smoke_type(void *ctx, uint32_t id, const char *text) {
  (void)ctx;
  static int64_t typing_in;
  static int composing;
  wchar_t wanted[AXP_UI_MAX_FIELD_BYTES + 1u];
  if (id > AXP_UI_MAX_NODES || !g_nodes[id].live || g_nodes[id].kind != AXP_NODE_FIELD ||
      !to_wide(text, wanted, (int)(AXP_UI_MAX_FIELD_BYTES + 1u))) return 0;
  const HWND edit = g_nodes[id].hwnd;
  field_state *s = field_of(edit);
  if (typing_in != s->field || (!GetWindowTextLengthW(edit) && !s->word[0])) {
    SetActiveWindow(g_window);
    SetFocus(edit);
    typing_in = s->field;
    composing = 0;
  }
  if (GetFocus() != edit || composing != (s->word[0] != 0)) return 0;
  end_composing(edit, 1);
  for (int n = 0; n < 300; ++n) {
    wchar_t *typed = field_text(edit);
    const size_t length = typed ? wcslen(typed) : 0;
    const int prefix = !length || wcsncmp(typed, wanted, length) == 0;
    free(typed);
    if (prefix) break;
    SendMessageW(edit, WM_CHAR, L'\b', 1);
  }
  for (const wchar_t *at = wanted + GetWindowTextLengthW(edit); *at; ++at) {
    if (*at < 128) {
      SendMessageW(edit, WM_CHAR, *at, 1);
      continue;
    }
    s->word[0] = *at;
    s->word[1] = 0;
    report_field(edit);
  }
  composing = s->word[0] != 0;
  wchar_t *typed = field_text(edit);
  const int same = typed && wcscmp(typed, wanted) == 0;
  free(typed);
  return same;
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
  if (g_nodes[id].kind == AXP_NODE_FIELD) {
    wchar_t *typed = field_text(g_nodes[id].hwnd);
    const int copied = typed && WideCharToMultiByte(CP_UTF8, 0, typed, -1, out, (int)capacity, NULL, NULL) > 0;
    free(typed);
    return copied;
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
          GetParent(g_nodes[id].hwnd) == g_window) {
        finish_typing();
        axp_app_press(g_app, g_nodes[id].token);
      }
      if (HIWORD(wparam) == EN_CHANGE && id >= 1 && id <= AXP_UI_MAX_NODES && lparam &&
          node_of((HWND)lparam) == &g_nodes[id] && g_nodes[id].kind == AXP_NODE_FIELD)
        report_field(g_nodes[id].hwnd);
      return 0;
    }
    case WM_ACTIVATE:
      if (LOWORD(wparam) == WA_INACTIVE) g_focus = IsChild(hwnd, GetFocus()) ? GetFocus() : NULL;
      return DefWindowProcW(hwnd, message, wparam, lparam);
    case WM_SETFOCUS:
      if (g_focus && IsChild(hwnd, g_focus)) SetFocus(g_focus);
      return 0;
    case WM_HSCROLL: {
      /* Letting go of a key sends TB_ENDTRACK and a wheel notch sends only
       * TB_THUMBPOSITION. A drag ends in both: the first puts the slider back, so
       * the second finds nothing to report. An interrupted drag only puts it back.
       * As with WM_COMMAND, the message must name one of our own live sliders. */
      if ((LOWORD(wparam) != TB_ENDTRACK && LOWORD(wparam) != TB_THUMBPOSITION) || !lparam || !g_app) return 0;
      for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
        node *n = &g_nodes[id];
        if (!n->live || n->kind != AXP_NODE_SLIDER || n->hwnd != (HWND)lparam) continue;
        const int64_t picked = n->slider.min + (int64_t)SendMessageW(n->hwnd, TBM_GETPOS, 0, 0);
        SendMessageW(n->hwnd, TBM_SETPOS, TRUE, (LPARAM)(n->slider.value - n->slider.min));
        if (picked != n->slider.value && !g_interrupted) {
          finish_typing();
          axp_app_press_slider(g_app, n->token, picked);
        }
        break;
      }
      return 0;
    }
    case WM_TIMER: {
      static const axp_smoke_driver driver = {NULL, smoke_press, smoke_read, smoke_ready, smoke_pick, smoke_type};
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
  CoInitializeEx(NULL, COINIT_APARTMENTTHREADED); /* for set_accessible_name */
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
      sizeof adapter, 0, NULL, is_ui, post_drain, create_node, set_text, remove_node, committed, quarantined,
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
  while (GetMessageW(&msg, NULL, 0, 0) > 0) dispatch(&msg);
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
