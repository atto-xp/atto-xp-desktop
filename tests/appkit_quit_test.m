/* The user quits an app that is an Atto process, as with Command-Q. Its process is stopped for
 * that, and the app must still end with exit code 0. The workflow checks the exit code. The
 * window stays behind the others, as in appkit_focus_test.m. */
#import <Cocoa/Cocoa.h>
#define makeKeyAndOrderFront orderBack
#define NSApplicationActivationPolicyRegular NSApplicationActivationPolicyProhibited
#define main adapter_main
#include "../native/macos/attoxp_appkit.m"
#undef main

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  __block int waited = 0;
  [NSTimer scheduledTimerWithTimeInterval:0.05 repeats:YES block:^(NSTimer *timer) {
    if (g_windows.count && g_windows[0]->views[1]) {
      [timer invalidate];
      puts("APPKIT_QUIT_TEST quits");
      [NSApp terminate:nil];
    } else if (++waited > 400) {
      puts("APPKIT_QUIT_TEST FAIL: no window");
      exit(3);
    }
  }];
  return adapter_main();
}
