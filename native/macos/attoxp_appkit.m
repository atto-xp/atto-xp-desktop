/* AppKit adapter: AttoXP nodes as real NSStackView, NSTextField, NSButton,
 * NSSwitch and NSSlider. Labels and text fields are both NSTextField. */
#import <Cocoa/Cocoa.h>
#include "attoxp_app.h"
#include "attoxp_smoke.h"
#include "attoxp_wire_v1.h"
#include "../shared/attoxp_drain_epoch.h"
#include "../shared/attoxp_lost_focus.h"

static axp_app *g_app;
static axp_drain_epoch g_epoch = AXP_DRAIN_EPOCH_INIT;
static NSView *g_views[AXP_UI_MAX_NODES + 1u];
static NSWindow *g_window;

@interface AXPButton : NSButton
@property(nonatomic) axp_ui_handle_v1 pressToken;
@end
@implementation AXPButton
@end

/* A click flips an NSSwitch by itself. `guestState` is what the guest last said,
 * so the click can be undone until the guest answers. */
@interface AXPSwitch : NSSwitch
@property(nonatomic) axp_ui_handle_v1 pressToken;
@property(nonatomic) NSControlStateValue guestState;
@end
@implementation AXPSwitch
@end

/* Runs from 0 to max - min, because a double can't hold every i64 exactly. */
@interface AXPSlider : NSSlider
@property(nonatomic) axp_ui_handle_v1 pressToken;
@property(nonatomic) axp_wire_slider guest;
@end
@implementation AXPSlider
/* NSSlider moves by 5% of its range, which rounds to nothing on a short slider
 * and skips values on a long one. Arrow keys and VoiceOver move by one here. */
- (BOOL)stepBy:(int)delta {
  self.doubleValue += delta; /* NSSlider keeps it in range */
  return [self sendAction:self.action to:self.target];
}
- (void)keyDown:(NSEvent *)event {
  const NSEventModifierFlags modified = NSEventModifierFlagCommand | NSEventModifierFlagControl | NSEventModifierFlagOption;
  const int right = self.userInterfaceLayoutDirection == NSUserInterfaceLayoutDirectionRightToLeft ? -1 : 1;
  NSString *typed = event.charactersIgnoringModifiers;
  switch (event.modifierFlags & modified || typed.length != 1 ? 0 : [typed characterAtIndex:0]) {
    case NSRightArrowFunctionKey: [self stepBy:right]; break;
    case NSLeftArrowFunctionKey: [self stepBy:-right]; break;
    case NSUpArrowFunctionKey: [self stepBy:1]; break;
    case NSDownArrowFunctionKey: [self stepBy:-1]; break;
    default: [super keyDown:event];
  }
}
- (BOOL)accessibilityPerformIncrement { return [self stepBy:1]; }
- (BOOL)accessibilityPerformDecrement { return [self stepBy:-1]; }
@end

/* One line of text. The user's typing stays as it is; only a new revision from the
 * guest replaces it. */
@interface AXPField : NSTextField <NSTextFieldDelegate>
@property(nonatomic) axp_ui_handle_v1 pressToken;
@property(nonatomic) int64_t field; /* names the field, also when its node is rebuilt */
@end
@implementation AXPField {
  int64_t _revision;
  BOOL _unsent;
}

- (instancetype)initWithField:(int64_t)field {
  if ((self = [super initWithFrame:NSZeroRect])) {
    _field = field;
    _revision = -1;
    self.delegate = self;
    self.usesSingleLineMode = YES;
    self.cell.scrollable = YES;
    [self.widthAnchor constraintEqualToConstant:240].active = YES;
  }
  return self;
}

/* While the user types, the text is in the window's field editor. */
- (NSTextView *)editor { return (NSTextView *)self.currentEditor; }
- (NSString *)text { return [(self.editor ? self.editor.string : self.stringValue) copy]; }

- (void)replaceText:(NSString *)text cursor:(NSUInteger)cursor {
  NSTextView *editor = self.editor;
  if (!editor) {
    self.stringValue = text;
    return;
  }
  [self endComposing];
  editor.string = text;
  editor.selectedRange = NSMakeRange(MIN(cursor, text.length), 0);
  [editor.undoManager removeAllActions]; /* they refer to the old text */
}

/* Keeps the characters and tells the input method that the word is over. */
- (void)endComposing {
  NSTextView *editor = self.editor;
  if (!editor.hasMarkedText) return;
  [editor unmarkText];
  [editor.inputContext discardMarkedText];
}

- (BOOL)show:(const char *)text {
  axp_wire_field guest;
  if (!axp_wire_parse_field((const uint8_t *)text, strlen(text), &guest)) return NO;
  NSString *label = [[NSString alloc] initWithBytes:guest.label length:guest.label_len encoding:NSUTF8StringEncoding];
  self.placeholderString = label;
  self.accessibilityLabel = label;
  if (guest.revision != _revision) {
    _revision = guest.revision;
    _unsent = NO;
    NSString *contents = [[NSString alloc] initWithBytes:guest.contents length:guest.contents_len encoding:NSUTF8StringEncoding];
    [self replaceText:contents cursor:contents.length];
  }
  return YES;
}

/* Sends the whole text. While an input method is composing, text the runtime refuses
 * waits until the word is finished. */
- (void)report {
  if (!g_app) return;
  if (!self.editor.hasMarkedText) [self tidy];
  const char *bytes = self.text.UTF8String;
  _unsent = axp_app_edit(g_app, self.pressToken, _revision, bytes, strlen(bytes)) == AXP_UI_QUOTA;
}
- (void)reportAgain {
  if (_unsent) [self report];
}

/* For a press elsewhere, which must see the text the user sees. */
- (void)finish {
  [self endComposing];
  [self report];
}

/* Pasted line breaks and control characters become spaces, and text that is too long
 * is cut after a whole character. */
- (void)tidy {
  NSString *typed = self.text;
  NSMutableString *kept = [NSMutableString string];
  __block size_t size = 0;
  [typed enumerateSubstringsInRange:NSMakeRange(0, typed.length)
                            options:NSStringEnumerationByComposedCharacterSequences
                         usingBlock:^(NSString *character, NSRange range, NSRange around, BOOL *stop) {
                           (void)range;
                           (void)around;
                           NSData *bytes = [character dataUsingEncoding:NSUTF8StringEncoding];
                           if (!bytes || !axp_wire_valid_line(bytes.bytes, bytes.length)) character = @" ";
                           size += [character lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
                           if (size > AXP_UI_MAX_FIELD_BYTES) *stop = YES;
                           else [kept appendString:character];
                         }];
  if (![kept isEqualToString:typed]) [self replaceText:kept cursor:self.editor.selectedRange.location];
}

- (void)controlTextDidChange:(NSNotification *)note {
  (void)note;
  [self report];
}
- (void)controlTextDidEndEditing:(NSNotification *)note {
  (void)note;
  [self report];
}
- (BOOL)control:(NSControl *)control textView:(NSTextView *)editor doCommandBySelector:(SEL)command {
  (void)control;
  if (command != @selector(insertNewline:)) return NO;
  const BOOL composing = editor.hasMarkedText; /* then this Enter only ends the word */
  [self finish];
  if (!composing && g_app) axp_app_press(g_app, self.pressToken);
  return YES;
}
@end

/* AppKit says nothing about changes while an input method is composing. */
@interface AXPEditor : NSTextView
@end
@implementation AXPEditor
- (void)setMarkedText:(id)string selectedRange:(NSRange)selected replacementRange:(NSRange)replaced {
  [super setMarkedText:string selectedRange:selected replacementRange:replaced];
  [(AXPField *)self.delegate report];
}
@end

/* A removed field that the user is typing in. If the same commit creates it again,
 * this view is used again: a new one would lose the focus, the cursor and any word
 * the input method has not finished. */
static AXPField *g_parked;

static AXPField *focused_field(void) {
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if ([g_views[id] isKindOfClass:[AXPField class]] && ((AXPField *)g_views[id]).currentEditor) return (AXPField *)g_views[id];
  return nil;
}

static void discard_parked(void) {
  AXPField *field = g_parked;
  g_parked = nil;
  [field removeFromSuperview];
}

@interface AXPTarget : NSObject <NSApplicationDelegate, NSWindowDelegate>
- (void)pressed:(AXPButton *)sender;
- (void)toggled:(AXPSwitch *)sender;
- (void)slid:(AXPSlider *)sender;
@end

static AXPTarget *g_target;

static NSString *ns(const char *text) { return [NSString stringWithUTF8String:text] ?: @""; }

static int show_switch(AXPSwitch *view, const char *text) {
  if (strcmp(text, "0") != 0 && strcmp(text, "1") != 0) return 0;
  view.guestState = text[0] == '1' ? NSControlStateValueOn : NSControlStateValueOff;
  view.state = view.guestState;
  return 1;
}

static int show_slider(AXPSlider *view, const char *text) {
  axp_wire_slider guest;
  if (!axp_wire_parse_slider((const uint8_t *)text, strlen(text), &guest)) return 0;
  view.guest = guest;
  view.minValue = 0;
  view.maxValue = (double)(guest.max - guest.min);
  view.doubleValue = (double)(guest.value - guest.min);
  return 1;
}

static int is_ui(void *ctx) { (void)ctx; return [NSThread isMainThread]; }

static void post_drain(void *ctx, axp_app *app) {
  (void)ctx;
  axp_drain_ticket ticket;
  /* Snapshot before posting; passing the raw pointer as a future authority
   * would let a retired callback drain a newly allocated app at same address. */
  if (!axp_drain_snapshot(&g_epoch, (uintptr_t)app, &ticket)) return;
  dispatch_async(dispatch_get_main_queue(), ^{
    if (g_app && axp_drain_accepts(&g_epoch, ticket, (uintptr_t)g_app))
      axp_app_drain(g_app);
  });
}

static axp_ui_result create_node(void *ctx, uint32_t id, uint32_t kind, uint32_t parent,
                                 const char *text, const axp_ui_handle_v1 *token) {
  (void)ctx;
  NSView *view;
  switch (kind) {
    case AXP_NODE_COLUMN:
    case AXP_NODE_ROW: {
      NSStackView *stack = [[NSStackView alloc] init];
      stack.orientation = kind == AXP_NODE_COLUMN ? NSUserInterfaceLayoutOrientationVertical
                                                  : NSUserInterfaceLayoutOrientationHorizontal;
      stack.alignment = kind == AXP_NODE_COLUMN ? NSLayoutAttributeLeading : NSLayoutAttributeCenterY;
      stack.spacing = 12;
      view = stack;
      break;
    }
    case AXP_NODE_TEXT:
      view = [NSTextField labelWithString:ns(text)];
      break;
    case AXP_NODE_BUTTON: {
      AXPButton *button = [AXPButton buttonWithTitle:ns(text) target:g_target action:@selector(pressed:)];
      button.pressToken = *token;
      view = button;
      break;
    }
    case AXP_NODE_SWITCH: {
      AXPSwitch *toggle = [[AXPSwitch alloc] init];
      if (!show_switch(toggle, text)) return AXP_UI_BAD_ARGUMENT;
      toggle.pressToken = *token;
      toggle.target = g_target;
      toggle.action = @selector(toggled:);
      view = toggle;
      break;
    }
    case AXP_NODE_SLIDER: {
      AXPSlider *slider = [[AXPSlider alloc] init];
      if (!show_slider(slider, text)) return AXP_UI_BAD_ARGUMENT;
      slider.pressToken = *token;
      slider.target = g_target;
      slider.action = @selector(slid:);
      slider.continuous = NO; /* one action, when the user lets go */
      [slider.widthAnchor constraintEqualToConstant:200].active = YES;
      view = slider;
      break;
    }
    case AXP_NODE_FIELD: {
      const int64_t number = axp_app_field(g_app, *token);
      AXPField *field = g_parked && g_parked.field == number ? g_parked : [[AXPField alloc] initWithField:number];
      if (field == g_parked) g_parked = nil;
      field.pressToken = *token;
      if (![field show:text]) return AXP_UI_BAD_ARGUMENT;
      view = field;
      break;
    }
    default:
      return AXP_UI_UNSUPPORTED;
  }
  g_views[id] = view;
  if (parent == 0) {
    NSView *content = g_window.contentView;
    view.translatesAutoresizingMaskIntoConstraints = NO;
    [content addSubview:view];
    [NSLayoutConstraint activateConstraints:@[
      [view.topAnchor constraintEqualToAnchor:content.topAnchor constant:24],
      [view.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:24],
      [view.trailingAnchor constraintLessThanOrEqualToAnchor:content.trailingAnchor constant:-24],
    ]];
  } else {
    /* addArrangedSubview alone takes a parked field out of the window first. */
    [g_views[parent] addSubview:view];
    [(NSStackView *)g_views[parent] addArrangedSubview:view];
  }
  return AXP_UI_OK;
}

static axp_ui_result set_text(void *ctx, uint32_t id, const char *text) {
  (void)ctx;
  NSView *view = g_views[id];
  if ([view isKindOfClass:[AXPSwitch class]]) return show_switch((AXPSwitch *)view, text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if ([view isKindOfClass:[AXPSlider class]]) return show_slider((AXPSlider *)view, text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if ([view isKindOfClass:[AXPField class]]) return [(AXPField *)view show:text] ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if ([view isKindOfClass:[NSButton class]]) ((NSButton *)view).title = ns(text);
  else if ([view isKindOfClass:[NSTextField class]]) ((NSTextField *)view).stringValue = ns(text);
  else return AXP_UI_UNSUPPORTED;
  return AXP_UI_OK;
}

static axp_lost_focus g_lost;

static int look_of(uint32_t id, axp_look *look) {
  NSView *view = g_views[id];
  if ([view isKindOfClass:[AXPButton class]]) {
    look->kind = AXP_NODE_BUTTON;
    strlcpy(look->text, ((AXPButton *)view).title.UTF8String, sizeof look->text);
  } else if ([view isKindOfClass:[AXPSwitch class]]) {
    look->kind = AXP_NODE_SWITCH;
  } else if ([view isKindOfClass:[AXPSlider class]]) {
    look->kind = AXP_NODE_SLIDER;
    look->min = ((AXPSlider *)view).guest.min;
    look->max = ((AXPSlider *)view).guest.max;
  }
  return look->kind != 0;
}

static uint32_t focused_node(void) {
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (g_views[id] && g_views[id] == g_window.firstResponder) return id;
  return 0;
}

static axp_ui_result remove_node(void *ctx, uint32_t id) {
  (void)ctx;
  axp_focus_removing(&g_lost, look_of, focused_node(), id);
  if (g_views[id] == focused_field() && g_views[id]) {
    /* Moving it inside the window keeps it focused, also if its parent goes. */
    g_parked = (AXPField *)g_views[id];
    [g_window.contentView addSubview:g_parked];
  } else {
    [g_views[id] removeFromSuperview];
  }
  g_views[id] = nil;
  return AXP_UI_OK;
}

static void committed(void *ctx, uint64_t revision) {
  (void)ctx;
  (void)revision;
  discard_parked();
  const uint32_t again = axp_focus_committed(&g_lost, look_of);
  if (again) [g_window makeFirstResponder:g_views[again]];
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if ([g_views[id] isKindOfClass:[AXPField class]]) [(AXPField *)g_views[id] reportAgain];
}


static void quarantined(void *ctx, axp_ui_result why) {
  (void)ctx;
  discard_parked();
  NSTextField *label = [NSTextField labelWithString:[NSString stringWithFormat:@"This app stopped (error %d).", why]];
  label.frame = NSMakeRect(24, 24, 320, 24);
  [g_window.contentView addSubview:label];
}

static int smoke_ready(void *ctx) {
  (void)ctx;
  return g_window.isVisible && g_views[1].window == g_window;
}

static int smoke_press(void *ctx, uint32_t node) {
  (void)ctx;
  if (node > AXP_UI_MAX_NODES || g_views[node].window == nil) return 0;
  if ([g_views[node] isKindOfClass:[AXPField class]]) {
    NSTextView *editor = ((AXPField *)g_views[node]).editor;
    [editor keyDown:[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0 timestamp:0
                                 windowNumber:g_window.windowNumber context:nil characters:@"\r"
                  charactersIgnoringModifiers:@"\r" isARepeat:NO keyCode:36]];
    return editor != nil;
  }
  if (![g_views[node] isKindOfClass:[AXPButton class]] && ![g_views[node] isKindOfClass:[AXPSwitch class]]) return 0;
  [(NSControl *)g_views[node] performClick:nil];
  return 1;
}

static NSEvent *mouse_event(NSEventType type, NSPoint at) {
  return [NSEvent mouseEventWithType:type location:at modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime
                        windowNumber:g_window.windowNumber context:nil eventNumber:0 clickCount:1
                            pressure:type == NSEventTypeLeftMouseUp ? 0 : 1];
}

static int smoke_pick(void *ctx, uint32_t node, int64_t value) {
  (void)ctx;
  if (node > AXP_UI_MAX_NODES || g_views[node].window == nil || ![g_views[node] isKindOfClass:[AXPSlider class]]) return 0;
  AXPSlider *slider = (AXPSlider *)g_views[node];
  /* One step up is a real arrow key, one step down is VoiceOver's action and the
   * minimum is a real drag to the far left. A drag can't hit other values exactly
   * on every macOS, so those set the value and send the action a drag ends in. */
  if (value == slider.guest.value + 1) {
    const unichar arrow = NSRightArrowFunctionKey;
    NSString *key = [NSString stringWithCharacters:&arrow length:1];
    [g_window makeFirstResponder:slider];
    [slider keyDown:[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
                                modifierFlags:NSEventModifierFlagFunction | NSEventModifierFlagNumericPad
                                    timestamp:0 windowNumber:g_window.windowNumber context:nil
                                   characters:key charactersIgnoringModifiers:key isARepeat:NO keyCode:124]];
    return 1;
  }
  if (value == slider.guest.value - 1) return [slider accessibilityPerformDecrement];
  if (value == slider.guest.min) {
    const uint32_t before = axp_app_pending_events(g_app);
    const NSRect knob = [slider.cell knobRectFlipped:slider.isFlipped];
    const NSPoint from = [slider convertPoint:NSMakePoint(NSMidX(knob), NSMidY(knob)) toView:nil];
    const NSPoint to = [slider convertPoint:NSMakePoint(0, NSMidY(knob)) toView:nil];
    /* On macOS 15 mouseDown reads the rest of the drag from the queue, and uses only
     * the first move in it. On macOS 26 it returns at once and the loop delivers the
     * rest. Count after each event, because fetching the next one can drain the app. */
    [NSApp postEvent:mouse_event(NSEventTypeLeftMouseDragged, to) atStart:NO];
    [NSApp postEvent:mouse_event(NSEventTypeLeftMouseUp, to) atStart:NO];
    [NSApp sendEvent:mouse_event(NSEventTypeLeftMouseDown, from)];
    uint32_t reported = axp_app_pending_events(g_app) - before;
    NSEvent *next;
    while (reported == 0 &&
           (next = [NSApp nextEventMatchingMask:NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseUp untilDate:nil
                                         inMode:NSEventTrackingRunLoopMode dequeue:YES])) {
      [NSApp sendEvent:next];
      reported = axp_app_pending_events(g_app) - before;
    }
    return reported == 1;
  }
  slider.doubleValue = (double)(value - slider.guest.min);
  return [slider sendAction:slider.action to:slider.target];
}

/* Goes on typing like a user, without touching the focus or the cursor. Text that
 * isn't ASCII goes in the way an input method does it, and stays unfinished until the
 * next call, so a field that was rebuilt in between must still be composing. */
static int smoke_type(void *ctx, uint32_t node, const char *text) {
  (void)ctx;
  static int64_t typing_in;
  static BOOL composing;
  if (node > AXP_UI_MAX_NODES || g_views[node].window == nil || ![g_views[node] isKindOfClass:[AXPField class]]) return 0;
  AXPField *field = (AXPField *)g_views[node];
  NSString *wanted = ns(text);
  const NSRange here = NSMakeRange(NSNotFound, 0);
  if (typing_in != field.field || field.text.length == 0) {
    if (!field.editor) [g_window makeFirstResponder:field];
    typing_in = field.field;
    composing = NO;
  }
  NSTextView *editor = field.editor;
  if (!editor || g_window.firstResponder != editor || editor.hasMarkedText != composing) return 0;
  [editor unmarkText];
  for (int n = 0; n < 300 && ![wanted hasPrefix:field.text] && field.text.length; ++n) [editor deleteBackward:nil];
  for (NSUInteger at = field.text.length; at < wanted.length; ++at) {
    NSString *character = [wanted substringWithRange:NSMakeRange(at, 1)];
    if ([character characterAtIndex:0] < 128) [editor insertText:character replacementRange:here];
    else [editor setMarkedText:character selectedRange:NSMakeRange(1, 0) replacementRange:here];
  }
  composing = editor.hasMarkedText;
  return [field.text isEqualToString:wanted];
}

static int smoke_read(void *ctx, uint32_t node, char *out, size_t capacity) {
  (void)ctx;
  if (node > AXP_UI_MAX_NODES || g_views[node].window == nil) return 0;
  NSView *view = g_views[node];
  NSString *text = nil;
  if ([view isKindOfClass:[AXPSwitch class]]) text = ((AXPSwitch *)view).state == NSControlStateValueOn ? @"1" : @"0";
  else if ([view isKindOfClass:[AXPSlider class]]) {
    AXPSlider *slider = (AXPSlider *)view;
    const long long min = slider.guest.min;
    text = [NSString stringWithFormat:@"%lld %lld %lld", min + llround(slider.doubleValue), min,
                                      min + llround(slider.maxValue)];
  } else if ([view isKindOfClass:[NSButton class]]) text = ((NSButton *)view).title;
  else if ([view isKindOfClass:[AXPField class]]) text = ((AXPField *)view).text;
  else if ([view isKindOfClass:[NSTextField class]]) text = ((NSTextField *)view).stringValue;
  if (!text) return 0;
  return [text getCString:out maxLength:capacity encoding:NSUTF8StringEncoding];
}

/* Renders the content view itself, so no screen-recording permission is needed. */
static void write_screenshot(NSString *path) {
  NSView *content = g_window.contentView;
  NSBitmapImageRep *rep = [content bitmapImageRepForCachingDisplayInRect:content.bounds];
  [content cacheDisplayInRect:content.bounds toBitmapImageRep:rep];
  NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
  [png writeToFile:path atomically:YES];
}

@implementation AXPTarget {
  axp_smoke _smoke;
  axp_smoke_driver _driver;
  NSTimer *_timer;
  AXPEditor *_editor;
}

- (void)pressed:(AXPButton *)sender {
  [focused_field() finish];
  axp_app_press(g_app, sender.pressToken);
}

- (void)toggled:(AXPSwitch *)sender {
  sender.state = sender.guestState;
  [focused_field() finish];
  axp_app_press(g_app, sender.pressToken);
}

- (void)slid:(AXPSlider *)sender {
  const axp_wire_slider guest = sender.guest;
  const int64_t picked = guest.min + llround(sender.doubleValue);
  sender.doubleValue = (double)(guest.value - guest.min);
  if (picked == guest.value) return;
  [focused_field() finish];
  axp_app_press_slider(g_app, sender.pressToken, picked);
}

- (id)windowWillReturnFieldEditor:(NSWindow *)window toObject:(id)client {
  (void)window;
  if (![client isKindOfClass:[AXPField class]]) return nil;
  if (!_editor) {
    _editor = [[AXPEditor alloc] init];
    _editor.fieldEditor = YES;
  }
  return _editor;
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
  (void)app;
  return YES;
}

- (void)applicationWillTerminate:(NSNotification *)note {
  (void)note;
  if (!g_app) return;
  axp_app *retiring = g_app;
  g_app = NULL; /* revoke queued dispatch callbacks before destroying */
  axp_drain_retire(&g_epoch, (uintptr_t)retiring);
  axp_app_close(retiring);
  for (uint32_t id = AXP_UI_MAX_NODES; id >= 1; --id) {
    [g_views[id] removeFromSuperview];
    g_views[id] = nil;
  }
  axp_app_destroy(retiring);
}

- (void)smokeTick:(NSTimer *)timer {
  const axp_smoke_status status = axp_smoke_tick(&_smoke, g_app, &_driver);
  if (status == AXP_SMOKE_RUNNING) return;
  [timer invalidate];
  char line[512];
  axp_smoke_report(&_smoke, g_app, "macos", line, sizeof line);
  puts(line);
  fflush(stdout);
  const char *shot = getenv("AXP_SCREENSHOT");
  if (shot) write_screenshot(ns(shot));
  [NSApp stop:nil];
  exit(status == AXP_SMOKE_PASS ? 0 : 1);
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
  (void)note;
  const axp_adapter_v1 adapter = {
      sizeof adapter, 0, NULL, is_ui, post_drain, create_node, set_text, remove_node, committed, quarantined,
  };
  g_window = [[NSWindow alloc]
      initWithContentRect:NSMakeRect(200, 200, 480, 320)
                styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
                  backing:NSBackingStoreBuffered
                    defer:NO];
  g_window.title = @"AttoXP";
  g_window.delegate = self;
  g_window.releasedWhenClosed = NO;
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
  [g_window makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
  if (started != AXP_UI_OK) {
    fprintf(stderr, "AXP_SMOKE FAIL start status=%d\n", started);
    if (getenv("AXP_SMOKE")) exit(1);
    return;
  }
  if (getenv("AXP_SMOKE")) {
    _driver = (axp_smoke_driver){NULL, smoke_press, smoke_read, smoke_ready, smoke_pick, smoke_type};
    axp_smoke_begin(&_smoke, axp_smoke_linked());
    _timer = [NSTimer scheduledTimerWithTimeInterval:0.02
                                              target:self
                                            selector:@selector(smokeTick:)
                                            userInfo:nil
                                             repeats:YES];
  }
}
@end

/* Without an Edit menu, Command-V and the others do nothing in a text field. */
static NSMenu *main_menu(void) {
  NSMenu *bar = [[NSMenu alloc] init], *app = [[NSMenu alloc] init], *edit = [[NSMenu alloc] initWithTitle:@"Edit"];
  [app addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
  [edit addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
  [edit addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"Z"];
  [edit addItem:NSMenuItem.separatorItem];
  [edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
  [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
  [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
  [edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
  for (NSMenu *menu in @[ app, edit ]) [bar addItemWithTitle:menu.title action:nil keyEquivalent:@""].submenu = menu;
  return bar;
}

int main(void) {
  @autoreleasepool {
    NSApplication *app = [NSApplication sharedApplication];
    app.activationPolicy = NSApplicationActivationPolicyRegular;
    g_target = [[AXPTarget alloc] init];
    app.delegate = g_target;
    app.mainMenu = main_menu();
    [app run];
  }
  return 0;
}
