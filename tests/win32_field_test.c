/* Text field cases the shared smoke script can't reach, on a real EDIT control in a real
 * window. Includes the adapter to look inside it. Build with the field app from atto-xp-examples. */
#define UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <uiautomation.h>
/* The adapter's message loop runs the checks the first time it asks for a message. */
static BOOL run_then_get_message(MSG *msg, HWND window, UINT first, UINT last);
#define GetMessageW run_then_get_message
#define main adapter_main
#include "../native/windows/attoxp_win32.c"
#undef main
#undef GetMessageW

static int g_failures;

static uint32_t field_id(void) {
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (g_nodes[id].live && g_nodes[id].kind == AXP_NODE_FIELD) return id;
  return 0;
}
static HWND field(void) { return g_nodes[field_id()].hwnd; }

static void pump(void) {
  MSG msg;
  while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) dispatch(&msg);
}

static void check(const char *what, int ok) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failures;
}

/* The field shows `text`, still has the focus, and the guest counted the same bytes. */
static void shows(const char *what, const char *text) {
  pump();
  char typed[1024] = "", status[64] = "", wanted[64];
  smoke_read(NULL, field_id(), typed, sizeof typed);
  for (uint32_t id = AXP_UI_MAX_NODES; id; --id)
    if (g_nodes[id].live) {
      smoke_read(NULL, id, status, sizeof status);
      break;
    }
  snprintf(wanted, sizeof wanted, "len=%u ", (unsigned)strlen(text));
  const int ok = strcmp(typed, text) == 0 && strncmp(status, wanted, strlen(wanted)) == 0 && GetFocus() == field();
  check(what, ok);
  if (!ok) printf("     bytes=%u text=%.60s status=%s focus=%d\n", (unsigned)strlen(typed), typed, status, GetFocus() == field());
}

static void type(const wchar_t *text) {
  for (; *text; ++text) SendMessageW(field(), WM_CHAR, *text, 1);
}

static void paste(const wchar_t *text) {
  const size_t size = (wcslen(text) + 1) * sizeof *text;
  HGLOBAL copy = GlobalAlloc(GMEM_MOVEABLE, size);
  memcpy(GlobalLock(copy), text, size);
  GlobalUnlock(copy);
  for (int tries = 0; !OpenClipboard(g_window) && tries < 100; ++tries) Sleep(20);
  EmptyClipboard();
  check("clipboard", SetClipboardData(CF_UNICODETEXT, copy) != NULL);
  CloseClipboard();
  SendMessageW(field(), WM_PASTE, 0, 0);
}

static void clear(void) {
  SendMessageW(field(), EM_SETSEL, 0, -1);
  SendMessageW(field(), WM_CHAR, L'\b', 1);
  pump();
}

static HWND button(void) {
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (g_nodes[id].live && g_nodes[id].kind == AXP_NODE_BUTTON) return g_nodes[id].hwnd;
  return NULL;
}

/* A Tab key on its way to the control with the focus, or to the window if none has it. */
static void press_tab(int shift) {
  BYTE before[256], keys[256];
  GetKeyboardState(before);
  memcpy(keys, before, sizeof keys);
  keys[VK_SHIFT] = shift ? 0x80 : 0;
  keys[VK_CONTROL] = 0;
  SetKeyboardState(keys);
  PostMessageW(GetFocus() ? GetFocus() : g_window, WM_KEYDOWN, VK_TAB, 1);
  pump();
  SetKeyboardState(before);
}

/* The window's children are in the order of the nodes. */
static int in_order(void) {
  HWND child = GetWindow(g_window, GW_CHILD);
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
    if (!g_nodes[id].live || !g_nodes[id].hwnd) continue;
    if (child != g_nodes[id].hwnd) return 0;
    child = GetWindow(child, GW_HWNDNEXT);
  }
  return child == NULL;
}

/* Two buttons that look the same, rebuilt as `after` of them behind a new text. Returns
 * which one has the focus, from 1, if the second had it before. */
static int focus_after_rebuild(int after) {
  const axp_ui_handle_v1 none = {0};
  const uint32_t first = AXP_UI_MAX_NODES - 4;
  for (uint32_t n = 0; n < 2; ++n) create_node(NULL, first + n, AXP_NODE_BUTTON, 1, "Delete", &none);
  committed(NULL, 0);
  SetFocus(g_nodes[first + 1].hwnd);
  for (uint32_t n = 2; n-- > 0;) remove_node(NULL, first + n);
  create_node(NULL, first, AXP_NODE_TEXT, 1, "new", NULL);
  for (int n = 1; n <= after; ++n) create_node(NULL, first + (uint32_t)n, AXP_NODE_BUTTON, 1, "Delete", &none);
  committed(NULL, 0);
  int focused = 0;
  for (int n = 1; n <= after; ++n)
    if (GetFocus() == g_nodes[first + (uint32_t)n].hwnd) focused = n;
  for (int n = after; n >= 0; --n) remove_node(NULL, first + (uint32_t)n);
  committed(NULL, 0);
  return focused;
}

/* Asks UI Automation, as Narrator does, from another thread. */
static const GUID UIA = {0xff48dba4, 0x60ef, 0x4201, {0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e}};
static const GUID UIA_IID = {0x30cbe57d, 0xd9d0, 0x452a, {0xab, 0x13, 0x7a, 0xc5, 0xac, 0x48, 0x25, 0xee}};
static wchar_t g_name[128];

static DWORD WINAPI ask_name(void *hwnd) {
  IUIAutomation *automation = NULL;
  IUIAutomationElement *element = NULL;
  BSTR name = NULL;
  CoInitializeEx(NULL, COINIT_MULTITHREADED);
  HRESULT result = CoCreateInstance(&UIA, NULL, CLSCTX_INPROC_SERVER, &UIA_IID, (void **)&automation);
  if (SUCCEEDED(result)) result = automation->lpVtbl->ElementFromHandle(automation, (UIA_HWND)hwnd, &element);
  if (SUCCEEDED(result) && element) result = element->lpVtbl->get_CurrentName(element, &name);
  if (SUCCEEDED(result)) _snwprintf(g_name, 127, L"%ls", name ? name : L"");
  else _snwprintf(g_name, 127, L"<error %08lx>", (unsigned long)result);
  SysFreeString(name);
  if (element) element->lpVtbl->Release(element);
  if (automation) automation->lpVtbl->Release(automation);
  CoUninitialize();
  return 0;
}

static void named(const char *what, HWND hwnd, const wchar_t *name) {
  wcscpy(g_name, L"<no answer>");
  HANDLE asking = CreateThread(NULL, 0, ask_name, hwnd, 0, NULL);
  const ULONGLONG start = GetTickCount64();
  while (asking && GetTickCount64() - start < 20000 &&
         MsgWaitForMultipleObjects(1, &asking, FALSE, 1000, QS_ALLINPUT) != WAIT_OBJECT_0) pump();
  const int ok = asking && WaitForSingleObject(asking, 0) == WAIT_OBJECT_0 && wcscmp(g_name, name) == 0;
  check(what, ok);
  if (!ok) printf("     name=%ls\n", g_name);
  if (asking) CloseHandle(asking);
}

/* Saves what the window shows, for CI to keep, and counts the field's dark pixels. */
static int picture(const char *name) {
  RECT area, inside;
  pump();
  RedrawWindow(g_window, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_ALLCHILDREN);
  GetClientRect(g_window, &area);
  GetClientRect(field(), &inside);
  MapWindowPoints(field(), g_window, (POINT *)&inside, 2);
  HDC screen = GetDC(g_window), dc = CreateCompatibleDC(screen);
  BITMAPINFO info = {.bmiHeader = {sizeof info.bmiHeader, area.right, -area.bottom, 1, 32, BI_RGB, 0, 0, 0, 0, 0}};
  uint32_t *pixels = NULL;
  HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
  HGDIOBJ old = SelectObject(dc, bitmap);
  BitBlt(dc, 0, 0, area.right, area.bottom, screen, 0, 0, SRCCOPY);
  GdiFlush();
  int dark = 0;
  for (int y = inside.top; y < inside.bottom; ++y)
    for (int x = inside.left + 4; x < inside.right; ++x) /* not the caret */
      if ((pixels[y * area.right + x] & 0xFF) < 200) ++dark;
  const DWORD size = (DWORD)(area.right * area.bottom * 4);
  const BITMAPFILEHEADER header = {0x4D42, sizeof header + sizeof info.bmiHeader + size, 0, 0, sizeof header + sizeof info.bmiHeader};
  FILE *file = fopen(name, "wb");
  if (file) {
    fwrite(&header, sizeof header, 1, file);
    fwrite(&info.bmiHeader, sizeof info.bmiHeader, 1, file);
    fwrite(pixels, 1, size, file);
    fclose(file);
  }
  SelectObject(dc, old);
  DeleteObject(bitmap);
  DeleteDC(dc);
  ReleaseDC(g_window, screen);
  printf("     %s: %d dark pixels\n", name, dark);
  return dark;
}

static void run(HWND window) {
  SetForegroundWindow(window);
  SetFocus(field());
  pump();
  const int label = picture("win32-field-empty.bmp");
  check("the label shows in an empty field", label > 20);
  named("the label is the field's name", field(), L"Your name");
  type(L"ab");
  shows("typing", "ab");
  check("the controls are in order", in_order());
  type(L"cd");
  shows("typing on after a rebuild", "abcd");
  check("the controls are in order after a rebuild", in_order());
  named("the name stays when the field has text", field(), L"Your name");
  named("a button's name is its text", button(), L"Send");

  press_tab(0);
  check("Tab goes to the button", GetFocus() == button());
  press_tab(0);
  check("Tab goes around to the field", GetFocus() == field());
  DWORD from = 1, to = 0;
  SendMessageW(field(), EM_GETSEL, (WPARAM)&from, (LPARAM)&to);
  check("Tab selects the field's text", from == 0 && to == 4);
  press_tab(1);
  check("Shift+Tab goes back to the button", GetFocus() == button());
  press_tab(1);
  check("Shift+Tab goes back to the field", GetFocus() == field());
  SetFocus(window);
  press_tab(0);
  check("Tab starts at the first control", GetFocus() == field());
  SetFocus(window);
  press_tab(1);
  check("Shift+Tab starts at the last control", GetFocus() == button());
  SetFocus(field());
  SendMessageW(field(), EM_SETSEL, 4, 4);
  shows("Tab leaves the text alone", "abcd");
  picture("win32-field-typed.bmp");
  SendMessageW(field(), WM_CHAR, 0x7F, 1);
  SendMessageW(field(), WM_CHAR, L'\t', 1);
  shows("Ctrl+Backspace and Tab insert nothing", "abcd");

  clear();
  check("the label comes back", picture("win32-field-cleared.bmp") == label);
  type(L"\xD83D");
  pump();
  type(L"\xDE00");
  shows("an emoji typed in two halves", "\xF0\x9F\x98\x80");
  clear();
  paste(L"one\r\ntwo\tx");
  shows("pasted lines become one", "one two x");
  SendMessageW(field(), EM_UNDO, 0, 0);
  shows("undo", "");

  wchar_t big[400];
  char expected[400];
  for (int n = 0; n < 399; ++n) big[n] = L'a', expected[n] = 'a';
  big[399] = expected[AXP_UI_MAX_FIELD_BYTES] = 0;
  paste(big);
  shows("text that is too long is cut", expected);
  clear();
  wcscpy(big + 254, L"e\x0301");
  expected[254] = 0;
  paste(big);
  shows("an accent stays with its letter", expected);
  clear();
  wcscpy(big + 254, L"\xD83D\xDE00");
  paste(big);
  shows("an emoji is not cut in half", expected);
  clear();

  type(L"ab");
  wcscpy(field_of(field())->word, L"\x3042");
  report_field(field());
  shows("an unfinished word", "ab\xE3\x81\x82");
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (g_nodes[id].live && g_nodes[id].kind == AXP_NODE_BUTTON) SendMessageW(g_nodes[id].hwnd, BM_CLICK, 0, 0);
  pump();
  SetFocus(field());
  shows("a press takes the unfinished word along and clears", "");

  type(L"abcd");
  pump();
  SetFocus(button());
  HWND old = button();
  SendMessageW(old, WM_KEYDOWN, VK_SPACE, 1);
  SendMessageW(old, WM_KEYUP, VK_SPACE, (LPARAM)0xC0000001);
  pump();
  check("Space presses the button, which is created again", button() != old && !GetWindowTextLengthW(field()));
  check("the new button has the focus", GetFocus() == button());
  SendMessageW(window, WM_ACTIVATE, WA_INACTIVE, 0);
  SetFocus(NULL);
  old = button();
  type(L"abcd");
  pump();
  check("a rebuild in the background takes no focus", button() != old && GetFocus() == NULL);
  SendMessageW(window, WM_ACTIVATE, WA_ACTIVE, 0);
  SetFocus(window);
  check("the new button gets the focus with the window", GetFocus() == button());
  check("the second of two equal buttons keeps the focus", focus_after_rebuild(2) == 2);
  check("no equal button gets the focus if one is gone", focus_after_rebuild(1) == 0);
  check("no equal button gets the focus if one is new", focus_after_rebuild(3) == 0);
  SetFocus(field());
  clear();

  type(L"xy");
  SendMessageW(window, WM_ACTIVATE, WA_INACTIVE, 0);
  SetFocus(NULL);
  SendMessageW(window, WM_ACTIVATE, WA_ACTIVE, 0);
  SetFocus(window);
  shows("the focus comes back with the window", "xy");

  pump();
  const uint32_t before = axp_app_pending_events(g_app);
  field_of(field())->replacing = 1;
  SetWindowTextW(field(), L"forged");
  field_of(field())->replacing = 0;
  SendMessageW(window, WM_COMMAND, MAKEWPARAM(field_id(), EN_CHANGE), (LPARAM)window);
  SendMessageW(window, WM_COMMAND, MAKEWPARAM(1, EN_CHANGE), (LPARAM)field());
  check("a change message must come from the field itself", axp_app_pending_events(g_app) == before);

  printf("WIN32_FIELD_TEST %s\n", g_failures ? "FAIL" : "PASS");
  g_exit_code = g_failures != 0;
  DestroyWindow(window);
}

static BOOL run_then_get_message(MSG *msg, HWND window, UINT first, UINT last) {
  static int ran;
  if (!ran++) run(g_window);
  return GetMessageW(msg, window, first, last);
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  return adapter_main();
}
