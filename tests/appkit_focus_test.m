/* rebuilt_focus.h on real AppKit controls. The window stays behind the others and never
 * becomes active, so the test doesn't disturb whoever uses the Mac. */
#import <Cocoa/Cocoa.h>
@interface NSApplication (AXPTest)
- (void)axpStayInactive:(BOOL)ignored;
@end
@implementation NSApplication (AXPTest)
- (void)axpStayInactive:(BOOL)ignored { (void)ignored; }
@end
#define activateIgnoringOtherApps axpStayInactive
#define makeKeyAndOrderFront orderBack
#define NSApplicationActivationPolicyRegular NSApplicationActivationPolicyProhibited
#define main adapter_main
#include "../native/macos/attoxp_appkit.m"
#undef main
#include "rebuilt_focus.h"

static uint32_t find(uint32_t kind) {
  Class class = kind == AXP_NODE_FIELD ? [AXPField class] : [AXPButton class];
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if ([g_window->views[id] isKindOfClass:class]) return id;
  return 0;
}
static const void *control(uint32_t id) { return (__bridge const void *)g_window->views[id]; }

static void *adapter_ctx(void) { return (__bridge void *)g_window; }

static uint32_t focused(void) {
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (g_window->views[id] && g_window.firstResponder == g_window->views[id]) return id;
  return 0;
}
static int focus_on(uint32_t id) { return [g_window makeFirstResponder:g_window->views[id]] && focused() == id; }

static void press_focused(void) {
  [g_window.firstResponder keyDown:[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0
                                                   timestamp:0 windowNumber:g_window.windowNumber context:nil
                                                  characters:@" " charactersIgnoringModifiers:@" " isARepeat:NO keyCode:49]];
}

static void pump(void) {
  for (int n = 0; n < 10; ++n) [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  [NSTimer scheduledTimerWithTimeInterval:0.05 repeats:YES block:^(NSTimer *timer) {
    if (!find(AXP_NODE_FIELD)) return; /* the app is still starting */
    [timer invalidate];
    check("the window is not active", !NSApp.active);
    rebuilt_focus_cases();
    printf("REBUILT_FOCUS_TEST %s\n", g_failures ? "FAIL" : "PASS");
    exit(g_failures != 0);
  }];
  return adapter_main();
}
