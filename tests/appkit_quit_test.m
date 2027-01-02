/* The user types a to-do, presses Add and quits at once, as with Command-Q. The app must still
 * save it, and end with exit code 0. The workflow checks the exit code and the file. The
 * window stays behind the others, as in appkit_focus_test.m. */
#import <Cocoa/Cocoa.h>
#define makeKeyAndOrderFront orderBack
#define NSApplicationActivationPolicyRegular NSApplicationActivationPolicyProhibited
#define main adapter_main
#include "../native/macos/attoxp_appkit.m"
#undef main

enum { FIELD = 3, ADD = 4 }; /* of the list screen in apps/todo */

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  __block int waited = 0;
  [NSTimer scheduledTimerWithTimeInterval:0.05 repeats:YES block:^(NSTimer *timer) {
    if (g_windows.count && g_windows[0]->views[ADD]) {
      [timer invalidate];
      void *list = (__bridge void *)g_windows[0];
      if (!smoke_type(list, FIELD, "Last second") || !smoke_press(list, ADD)) {
        puts("APPKIT_QUIT_TEST FAIL: can't type or press");
        exit(3);
      }
      puts("APPKIT_QUIT_TEST quits");
      [NSApp terminate:nil];
    } else if (++waited > 400) {
      puts("APPKIT_QUIT_TEST FAIL: no window");
      exit(3);
    }
  }];
  return adapter_main();
}
