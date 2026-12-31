/* Temporary: prints what a Win32 trackbar tells its parent for each kind of input. */
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>

static HWND bar;
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  static const char *const names[] = {"LINEUP", "LINEDOWN", "PAGEUP", "PAGEDOWN", "THUMBPOSITION", "THUMBTRACK", "TOP", "BOTTOM", "ENDTRACK"};
  if (m == WM_HSCROLL) {
    printf(" %s@%ld", LOWORD(w) < 9 ? names[LOWORD(w)] : "?", (long)SendMessageW(bar, TBM_GETPOS, 0, 0));
    return 0;
  }
  if (m == WM_MOUSEWHEEL) { printf(" (wheel reached parent)"); return 0; }
  return DefWindowProcW(h, m, w, l);
}
static void begin(const char *what, int max) {
  SendMessageW(bar, TBM_SETRANGEMIN, FALSE, 0);
  SendMessageW(bar, TBM_SETRANGEMAX, FALSE, max);
  SendMessageW(bar, TBM_SETPOS, TRUE, max / 2);
  printf("PROBE 0..%d %s: start@%d", max, what, max / 2);
}
static void end(void) { printf(" => %ld\n", (long)SendMessageW(bar, TBM_GETPOS, 0, 0)); fflush(stdout); }
static void wheel(int delta) { SendMessageW(bar, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(short)delta), 0); }

int main(void) {
  const INITCOMMONCONTROLSEX c = {sizeof c, ICC_BAR_CLASSES};
  InitCommonControlsEx(&c);
  WNDCLASSW cls = {0};
  cls.lpfnWndProc = proc;
  cls.hInstance = GetModuleHandleW(NULL);
  cls.lpszClassName = L"Probe";
  RegisterClassW(&cls);
  HWND w = CreateWindowExW(0, L"Probe", L"Probe", WS_OVERLAPPEDWINDOW, 50, 50, 400, 200, NULL, NULL, cls.hInstance, NULL);
  bar = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, 10, 10, 200, 32, w, NULL, cls.hInstance, NULL);
  ShowWindow(w, SW_SHOW);
  UINT lines = 0;
  SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
  printf("PROBE wheel lines=%u\n", lines);
  static const int ranges[] = {4, 100, 1000000};
  for (int i = 0; i < 3; ++i) {
    const int max = ranges[i];
    begin("one notch up", max); wheel(120); end();
    begin("one notch down", max); wheel(-120); end();
    begin("four quarter notches up", max); for (int k = 0; k < 4; ++k) wheel(30); end();
    begin("arrow held 3 then released", max);
    for (int k = 0; k < 3; ++k) SendMessageW(bar, WM_KEYDOWN, VK_RIGHT, 1);
    SendMessageW(bar, WM_KEYUP, VK_RIGHT, 1); end();
    begin("drag", max);
    RECT t; SendMessageW(bar, TBM_GETTHUMBRECT, 0, (LPARAM)&t);
    const int x = (t.left + t.right) / 2, y = (t.top + t.bottom) / 2;
    SendMessageW(bar, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(bar, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x + 20, y));
    SendMessageW(bar, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x + 40, y));
    SendMessageW(bar, WM_LBUTTONUP, 0, MAKELPARAM(x + 40, y)); end();
  }
  return 0;
}
