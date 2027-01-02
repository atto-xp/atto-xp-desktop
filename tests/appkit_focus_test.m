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
#include "two_windows.h"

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

static void *new_window(axp_adapter_v1 *adapter) {
  static NSMutableArray<AXPWindow *> *open;
  if (!open) open = [NSMutableArray array];
  AXPWindow *window = make_window(@"Side");
  [open addObject:window];
  [window makeKeyAndOrderFront:nil];
  *adapter = adapter_for(window);
  return (__bridge void *)window;
}
static void window_gets(void *window, axp_app *app) { window_of(window)->app = app; }
static uint32_t focused_in(void *on) {
  AXPWindow *window = window_of(on);
  AXPField *field = focused_field(window);
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (window->views[id] && (window->views[id] == field || window->views[id] == window.firstResponder)) return id;
  return 0;
}
static int focus_in(void *on, uint32_t id) {
  return [window_of(on) makeFirstResponder:window_of(on)->views[id]] && focused_in(on) == id;
}

/* The action of a control that a new view has taken away. AppKit drops it if it comes from
 * the mouse. */
static void action_after_removal(void) {
  const axp_ui_handle_v1 none = {0};
  const char *const texts[] = {"Go", "0", "5 0 10"};
  const uint32_t kinds[] = {AXP_NODE_BUTTON, AXP_NODE_SWITCH, AXP_NODE_SLIDER};
  for (int n = 0; n < 3; ++n) {
    create_node(adapter_ctx(), FIRST, kinds[n], 1, texts[n], &none);
    committed(adapter_ctx(), 0);
    NSControl *pressed = (NSControl *)g_window->views[FIRST];
    remove_node(adapter_ctx(), FIRST);
    committed(adapter_ctx(), 0);
    if (n == 2) pressed.doubleValue = 7;
    [pressed sendAction:pressed.action to:pressed.target];
    check("the action of a control that went does nothing", pressed.window == nil);
  }
}

/* The message of an app that stopped must not hide what is on the first rows, also after
 * the window gets another size. */
static void stopped_message(void) {
  AXPWindow *window = make_window(@"Stopped");
  create_node((__bridge void *)window, 1, AXP_NODE_COLUMN, 0, "", NULL);
  create_node((__bridge void *)window, 2, AXP_NODE_TEXT, 1, "the first row", NULL);
  quarantined((__bridge void *)window, AXP_UI_QUOTA);
  NSView *around = window.contentView, *message = around.subviews.lastObject;
  check("a stopped app says so", [message isKindOfClass:[NSTextField class]] &&
                                     [((NSTextField *)message).stringValue hasPrefix:@"This app stopped"]);
  const CGFloat heights[] = {320, 200, 600};
  for (int n = 0; n < 3; ++n) {
    [window setContentSize:NSMakeSize(480, heights[n])];
    [window layoutIfNeeded];
    const NSRect at = [message convertRect:message.bounds toView:nil];
    const NSRect row = [window->views[2] convertRect:window->views[2].bounds toView:nil];
    check("the message is below the first row", NSHeight(row) > 0 && NSMaxY(at) < NSMinY(row));
    check("and at the bottom of the window", fabs(NSMinY(at) - 24) < 1);
  }
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  [NSTimer scheduledTimerWithTimeInterval:0.05 repeats:YES block:^(NSTimer *timer) {
    if (!g_window || !find(AXP_NODE_FIELD)) return; /* the app is still starting */
    [timer invalidate];
    check("the window is not active", !NSApp.active);
    rebuilt_focus_cases();
    two_windows_cases();
    action_after_removal();
    stopped_message();
    printf("REBUILT_FOCUS_TEST %s\n", g_failures ? "FAIL" : "PASS");
    exit(g_failures != 0);
  }];
  return adapter_main();
}
