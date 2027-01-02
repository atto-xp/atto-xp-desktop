/* AppKit adapter: AttoXP nodes as real NSStackView, NSTextField, NSButton,
 * NSSwitch and NSSlider. Labels and text fields are both NSTextField. */
#import <Cocoa/Cocoa.h>
#include "attoxp_app.h"
#include "attoxp_smoke.h"
#include "attoxp_wire_v1.h"
#include "../shared/attoxp_drain_epoch.h"
#include "../shared/attoxp_lost_focus.h"
#ifdef AXP_APP_PROCESS
#include "attoxp_atto_app.h"
#include "attoxp_screen_smoke.h"
#endif

/* An app with a guest has one window. An app that is an Atto process (AXP_APP_PROCESS) has
 * one for each screen it opens, and g_app and g_window are not used then. */
static axp_app *g_app;
static axp_drain_epoch g_epoch = AXP_DRAIN_EPOCH_INIT;

/* Counts from the top, so a short view isn't at the bottom of the window. */
@interface AXPContent : NSView
@end
@implementation AXPContent
- (BOOL)isFlipped { return YES; }
@end

@class AXPField;
@interface AXPWindow : NSWindow {
 @public
  axp_app *app; /* NULL once the app is closed */
  NSString *name; /* of the screen */
  NSView *content; /* inside a scroll view, because a view can be longer than the window */
  NSView *views[AXP_UI_MAX_NODES + 1u];
  /* A removed field that the user is typing in. If the same commit creates it again, this
   * view is used again: a new one would lose the focus, the cursor and any word the input
   * method has not finished. */
  AXPField *parked;
  axp_lost_focus lost;
  NSTextView *editor; /* of its own, so that typing in one window leaves the others alone */
}
@end
@implementation AXPWindow
@end
static AXPWindow *g_window;

/* The adapter's ctx. */
static AXPWindow *window_of(void *ctx) { return (__bridge AXPWindow *)ctx; }
static AXPWindow *window_around(NSView *view) { return (AXPWindow *)view.window; }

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
  AXPWindow *window = window_around(self);
  if (!window || !window->app) return;
  if (!self.editor.hasMarkedText) [self tidy];
  const char *bytes = self.text.UTF8String;
  _unsent = axp_app_edit(window->app, self.pressToken, _revision, bytes, strlen(bytes)) == AXP_UI_QUOTA;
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
  AXPWindow *window = window_around(self);
  if (!composing && window && window->app) axp_app_press(window->app, self.pressToken);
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

static AXPField *focused_field(AXPWindow *window) {
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if ([window->views[id] isKindOfClass:[AXPField class]] && ((AXPField *)window->views[id]).currentEditor)
      return (AXPField *)window->views[id];
  return nil;
}

static void discard_parked(AXPWindow *window) {
  AXPField *field = window->parked;
  window->parked = nil;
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
  AXPWindow *window = window_of(ctx);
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
      const int64_t number = axp_app_field(window->app, *token);
      AXPField *parked = window->parked;
      AXPField *field = parked && parked.field == number ? parked : [[AXPField alloc] initWithField:number];
      if (field == parked) window->parked = nil;
      field.pressToken = *token;
      if (![field show:text]) return AXP_UI_BAD_ARGUMENT;
      view = field;
      break;
    }
    default:
      return AXP_UI_UNSUPPORTED;
  }
  window->views[id] = view;
  if (parent == 0) {
    NSView *content = window->content;
    view.translatesAutoresizingMaskIntoConstraints = NO;
    [content addSubview:view];
    [NSLayoutConstraint activateConstraints:@[
      [view.topAnchor constraintEqualToAnchor:content.topAnchor constant:24],
      [view.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:24],
      [view.trailingAnchor constraintLessThanOrEqualToAnchor:content.trailingAnchor constant:-24],
      [view.bottomAnchor constraintLessThanOrEqualToAnchor:content.bottomAnchor constant:-24],
    ]];
  } else {
    /* addArrangedSubview alone takes a parked field out of the window first. */
    [window->views[parent] addSubview:view];
    [(NSStackView *)window->views[parent] addArrangedSubview:view];
  }
  return AXP_UI_OK;
}

static axp_ui_result set_text(void *ctx, uint32_t id, const char *text) {
  NSView *view = window_of(ctx)->views[id];
  if ([view isKindOfClass:[AXPSwitch class]]) return show_switch((AXPSwitch *)view, text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if ([view isKindOfClass:[AXPSlider class]]) return show_slider((AXPSlider *)view, text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if ([view isKindOfClass:[AXPField class]]) return [(AXPField *)view show:text] ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if ([view isKindOfClass:[NSButton class]]) ((NSButton *)view).title = ns(text);
  else if ([view isKindOfClass:[NSTextField class]]) ((NSTextField *)view).stringValue = ns(text);
  else return AXP_UI_UNSUPPORTED;
  return AXP_UI_OK;
}

static int look_of(void *ctx, uint32_t id, axp_look *look) {
  NSView *view = window_of(ctx)->views[id];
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

static uint32_t focused_node(AXPWindow *window) {
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (window->views[id] && window->views[id] == window.firstResponder) return id;
  return 0;
}

static axp_ui_result remove_node(void *ctx, uint32_t id) {
  AXPWindow *window = window_of(ctx);
  axp_focus_removing(&window->lost, look_of, ctx, focused_node(window), id);
  NSView *view = window->views[id];
  if (view && view == focused_field(window)) {
    /* Moving it inside the window keeps it focused, also if its parent goes. */
    window->parked = (AXPField *)view;
    [window->content addSubview:view];
  } else {
    [view removeFromSuperview];
  }
  window->views[id] = nil;
  return AXP_UI_OK;
}

static void committed(void *ctx, uint64_t revision) {
  AXPWindow *window = window_of(ctx);
  (void)revision;
  discard_parked(window);
  const uint32_t again = axp_focus_committed(&window->lost, look_of, ctx);
  if (again) [window makeFirstResponder:window->views[again]];
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if ([window->views[id] isKindOfClass:[AXPField class]]) [(AXPField *)window->views[id] reportAgain];
}

static void quarantined(void *ctx, axp_ui_result why) {
  AXPWindow *window = window_of(ctx);
  discard_parked(window);
  NSTextField *label = [NSTextField labelWithString:[NSString stringWithFormat:@"This app stopped (error %d).", why]];
  /* At the bottom of the window, over the view that stays there. */
  label.frame = NSMakeRect(24, 24, 320, 24);
  label.drawsBackground = YES;
  label.backgroundColor = NSColor.windowBackgroundColor;
  [window.contentView addSubview:label];
}

static AXPWindow *make_window(NSString *title) {
  AXPWindow *window = [[AXPWindow alloc]
      initWithContentRect:NSMakeRect(200, 200, 480, 320)
                styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
                  backing:NSBackingStoreBuffered
                    defer:NO];
  window.title = title;
  window.delegate = g_target;
  window.releasedWhenClosed = NO;
  NSScrollView *scroll = [[NSScrollView alloc] init];
  scroll.hasVerticalScroller = YES;
  scroll.hasHorizontalScroller = YES;
  scroll.autohidesScrollers = YES;
  scroll.drawsBackground = NO;
  NSView *content = [[AXPContent alloc] init];
  content.translatesAutoresizingMaskIntoConstraints = NO;
  scroll.documentView = content;
  /* Beside the scroll view there is room for a message: a scroll view counts from the top, and
   * doesn't move what else is in it when the window changes its size. */
  scroll.frame = window.contentView.bounds;
  scroll.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  [window.contentView addSubview:scroll];
  window->content = content;
  /* As big as the window, or bigger if the view needs it. */
  NSLayoutConstraint *width = [content.widthAnchor constraintEqualToAnchor:scroll.contentView.widthAnchor];
  NSLayoutConstraint *height = [content.heightAnchor constraintEqualToAnchor:scroll.contentView.heightAnchor];
  width.priority = height.priority = NSLayoutPriorityDefaultLow;
  [NSLayoutConstraint activateConstraints:@[
    [content.topAnchor constraintEqualToAnchor:scroll.contentView.topAnchor],
    [content.leadingAnchor constraintEqualToAnchor:scroll.contentView.leadingAnchor],
    [content.widthAnchor constraintGreaterThanOrEqualToAnchor:scroll.contentView.widthAnchor],
    [content.heightAnchor constraintGreaterThanOrEqualToAnchor:scroll.contentView.heightAnchor],
    width, height,
  ]];
  return window;
}

static axp_adapter_v1 adapter_for(AXPWindow *window) {
  return (axp_adapter_v1){
      sizeof(axp_adapter_v1), 0, (__bridge void *)window, is_ui, post_drain, create_node, set_text, remove_node,
      committed, quarantined,
  };
}

static void clear_window(AXPWindow *window) {
  window->app = NULL;
  for (uint32_t id = AXP_UI_MAX_NODES; id >= 1; --id) {
    [window->views[id] removeFromSuperview];
    window->views[id] = nil;
  }
}

static int smoke_ready(void *ctx) {
  AXPWindow *window = window_of(ctx);
  return window.isVisible && window->views[1].window == window;
}

static int smoke_press(void *ctx, uint32_t node) {
  AXPWindow *window = window_of(ctx);
  if (node > AXP_UI_MAX_NODES || window->views[node].window == nil) return 0;
  if ([window->views[node] isKindOfClass:[AXPField class]]) {
    NSTextView *editor = ((AXPField *)window->views[node]).editor;
    [editor keyDown:[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0 timestamp:0
                                 windowNumber:window.windowNumber context:nil characters:@"\r"
                  charactersIgnoringModifiers:@"\r" isARepeat:NO keyCode:36]];
    return editor != nil;
  }
  if (![window->views[node] isKindOfClass:[AXPButton class]] && ![window->views[node] isKindOfClass:[AXPSwitch class]]) return 0;
  [(NSControl *)window->views[node] performClick:nil];
  return 1;
}

static NSEvent *mouse_event(AXPWindow *window, NSEventType type, NSPoint at) {
  return [NSEvent mouseEventWithType:type location:at modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime
                        windowNumber:window.windowNumber context:nil eventNumber:0 clickCount:1
                            pressure:type == NSEventTypeLeftMouseUp ? 0 : 1];
}

static int smoke_pick(void *ctx, uint32_t node, int64_t value) {
  AXPWindow *window = window_of(ctx);
  if (node > AXP_UI_MAX_NODES || window->views[node].window == nil || ![window->views[node] isKindOfClass:[AXPSlider class]]) return 0;
  AXPSlider *slider = (AXPSlider *)window->views[node];
  /* One step up is a real arrow key, one step down is VoiceOver's action and the
   * minimum is a real drag to the far left. A drag can't hit other values exactly
   * on every macOS, so those set the value and send the action a drag ends in. */
  if (value == slider.guest.value + 1) {
    const unichar arrow = NSRightArrowFunctionKey;
    NSString *key = [NSString stringWithCharacters:&arrow length:1];
    [window makeFirstResponder:slider];
    [slider keyDown:[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
                                modifierFlags:NSEventModifierFlagFunction | NSEventModifierFlagNumericPad
                                    timestamp:0 windowNumber:window.windowNumber context:nil
                                   characters:key charactersIgnoringModifiers:key isARepeat:NO keyCode:124]];
    return 1;
  }
  if (value == slider.guest.value - 1) return [slider accessibilityPerformDecrement];
  if (value == slider.guest.min) {
    const uint32_t before = axp_app_pending_events(window->app);
    const NSRect knob = [slider.cell knobRectFlipped:slider.isFlipped];
    const NSPoint from = [slider convertPoint:NSMakePoint(NSMidX(knob), NSMidY(knob)) toView:nil];
    const NSPoint to = [slider convertPoint:NSMakePoint(0, NSMidY(knob)) toView:nil];
    /* On macOS 15 mouseDown reads the rest of the drag from the queue, and uses only
     * the first move in it. On macOS 26 it returns at once and the loop delivers the
     * rest. Count after each event, because fetching the next one can drain the app. */
    [NSApp postEvent:mouse_event(window, NSEventTypeLeftMouseDragged, to) atStart:NO];
    [NSApp postEvent:mouse_event(window, NSEventTypeLeftMouseUp, to) atStart:NO];
    [NSApp sendEvent:mouse_event(window, NSEventTypeLeftMouseDown, from)];
    uint32_t reported = axp_app_pending_events(window->app) - before;
    NSEvent *next;
    while (reported == 0 &&
           (next = [NSApp nextEventMatchingMask:NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseUp untilDate:nil
                                         inMode:NSEventTrackingRunLoopMode dequeue:YES])) {
      [NSApp sendEvent:next];
      reported = axp_app_pending_events(window->app) - before;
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
  AXPWindow *window = window_of(ctx);
  static int64_t typing_in;
  static BOOL composing;
  if (node > AXP_UI_MAX_NODES || window->views[node].window == nil || ![window->views[node] isKindOfClass:[AXPField class]]) return 0;
  AXPField *field = (AXPField *)window->views[node];
  NSString *wanted = ns(text);
  const NSRange here = NSMakeRange(NSNotFound, 0);
  if (typing_in != field.field || field.text.length == 0) {
    if (!field.editor) [window makeFirstResponder:field];
    typing_in = field.field;
    composing = NO;
  }
  NSTextView *editor = field.editor;
  if (!editor || window.firstResponder != editor || editor.hasMarkedText != composing) return 0;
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
  AXPWindow *window = window_of(ctx);
  if (node > AXP_UI_MAX_NODES || window->views[node].window == nil) return 0;
  NSView *view = window->views[node];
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
static void write_screenshot(NSWindow *window, NSString *path) {
  NSView *content = window.contentView;
  NSBitmapImageRep *rep = [content bitmapImageRepForCachingDisplayInRect:content.bounds];
  [content cacheDisplayInRect:content.bounds toBitmapImageRep:rep];
  NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
  [png writeToFile:path atomically:YES];
}

#ifdef AXP_APP_PROCESS
/* ---- an app that is an Atto process ---- */
static axp_atto_app *g_process;
static NSMutableArray<AXPWindow *> *g_windows; /* one for each open screen */
static NSMutableArray<dispatch_source_t> *g_sources;
static dispatch_source_t g_blocked;
static axp_screen_smoke g_screens;
static BOOL g_testing;
#define STOPPED 143 /* the exit code of a process that was asked to stop, see AttoAppHostV1.h */

static axp_ui_result open_screen(void *ctx, const char *name, const char *title, axp_adapter_v1 *adapter) {
  (void)ctx;
  AXPWindow *window = make_window(ns(title));
  window->name = ns(name);
  [window cascadeTopLeftFromPoint:NSMakePoint(200 + 40.0 * g_windows.count, 700 - 40.0 * g_windows.count)];
  [g_windows addObject:window];
  *adapter = adapter_for(window);
  return AXP_UI_OK;
}
static void opened(void *ctx, void *screen, axp_app *app) {
  (void)ctx;
  window_of(screen)->app = app;
  [window_of(screen) makeKeyAndOrderFront:nil];
}
static void focus_screen(void *ctx, void *screen) {
  (void)ctx;
  [window_of(screen) makeKeyAndOrderFront:nil];
}
static void close_screen(void *ctx, void *screen) {
  (void)ctx;
  AXPWindow *window = window_of(screen);
  clear_window(window);
  [window close];
  [g_windows removeObject:window];
}
static void log_line(void *ctx, const char *line, size_t len) {
  (void)ctx;
  fprintf(stderr, "%.*s\n", (int)MIN(len, (size_t)INT_MAX), line);
}

/* `quitting`: the user quits, and the app's process is stopped for that. */
static void end_process(BOOL quitting) {
  if (!g_process) return;
  for (dispatch_source_t source in g_sources) dispatch_source_cancel(source);
  [g_sources removeAllObjects];
  if (g_blocked) dispatch_source_cancel(g_blocked);
  g_blocked = nil;
  int code = axp_atto_app_stop(g_process, 5000);
  g_process = NULL;
  if (quitting && code == STOPPED) code = 0;
  if (!g_testing) exit(code < 0 ? 1 : code);
  axp_screen_smoke_ended(&g_screens, code);
  char line[1024];
  axp_screen_smoke_report(&g_screens, "macos", line, sizeof line);
  puts(line);
  fflush(stdout);
  exit(g_screens.status == AXP_SMOKE_PASS ? 0 : 1);
}

static void run_process(void) {
  if (g_process && !axp_atto_app_run(g_process)) end_process(NO);
}
/* The app reads more slowly than the user acts. */
static void events_waiting(void *ctx, axp_process *process) {
  (void)ctx;
  (void)process;
  const int fd = g_process ? axp_atto_app_blocked_input(g_process) : -1;
  if (fd < 0 || g_blocked) return;
  g_blocked = dispatch_source_create(DISPATCH_SOURCE_TYPE_WRITE, (uintptr_t)fd, 0, dispatch_get_main_queue());
  dispatch_source_set_event_handler(g_blocked, ^{
    dispatch_source_cancel(g_blocked);
    g_blocked = nil;
    run_process();
  });
  dispatch_activate(g_blocked);
}

static void *smoke_screen(void *ctx, const char *name) {
  (void)ctx;
  for (AXPWindow *window in g_windows)
    if ([window->name isEqualToString:ns(name)]) return (__bridge void *)window;
  return NULL;
}
static void smoke_close(void *ctx, void *screen) {
  (void)ctx;
  [window_of(screen) performClose:nil];
}
static void smoke_step(void) {
  static const axp_screen_driver driver = {
      {NULL, smoke_press, smoke_read, smoke_ready, smoke_pick, smoke_type}, NULL, smoke_screen, smoke_close,
  };
  const size_t before = g_screens.step;
  const axp_smoke_status status = axp_screen_smoke_tick(&g_screens, &driver);
  const char *shot = getenv("AXP_SCREENSHOT"); /* a folder here: one picture after each step */
  if (shot && g_screens.step != before)
    for (AXPWindow *window in g_windows)
      write_screenshot(window, [NSString stringWithFormat:@"%s/%02zu-%@.png", shot, g_screens.step, window->name]);
  if (status == AXP_SMOKE_FAIL) end_process(NO);
}

/* Where the app keeps its data: AXP_DATA, or a new folder for a test, or the usual place. */
static NSString *data_folder(void) {
  const char *named = getenv("AXP_DATA");
  if (named) return @(named);
  if (getenv("AXP_SMOKE")) {
    char folder[] = "/tmp/attoxp-test.XXXXXX";
    return mkdtemp(folder) ? @(folder) : nil;
  }
  NSString *base = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
  return [base stringByAppendingPathComponent:NSBundle.mainBundle.bundleIdentifier ?: NSProcessInfo.processInfo.processName];
}

static BOOL start_process(void) {
  g_windows = [NSMutableArray array];
  g_sources = [NSMutableArray array];
  const axp_process_host_v1 host = {
      sizeof host, 0, NULL, open_screen, opened, focus_screen, close_screen, log_line, events_waiting,
  };
  if (axp_atto_app_start_with_data(&host, data_folder().fileSystemRepresentation, &g_process) != AXP_UI_OK) return NO;
  const int read_from[] = {axp_atto_app_output(g_process), axp_atto_app_errors(g_process)};
  for (int i = 0; i < 2; ++i) {
    dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)read_from[i], 0,
                                                      dispatch_get_main_queue());
    dispatch_source_set_event_handler(source, ^{ run_process(); });
    [g_sources addObject:source];
    dispatch_activate(source);
  }
  g_testing = getenv("AXP_SMOKE") != NULL;
  if (g_testing) {
    axp_screen_smoke_begin(&g_screens, axp_screen_smoke_linked());
    [NSTimer scheduledTimerWithTimeInterval:0.02 repeats:YES block:^(NSTimer *timer) {
      (void)timer;
      smoke_step();
    }];
  }
  return YES;
}
#endif

@implementation AXPTarget {
  axp_smoke _smoke;
  axp_smoke_driver _driver;
  NSTimer *_timer;
}

/* A control that a new view has taken away is in no window. If its action still comes, it
 * does nothing. */
- (void)pressed:(AXPButton *)sender {
  AXPWindow *window = window_around(sender);
  if (!window) return;
  [focused_field(window) finish];
  axp_app_press(window->app, sender.pressToken);
}

- (void)toggled:(AXPSwitch *)sender {
  sender.state = sender.guestState;
  AXPWindow *window = window_around(sender);
  if (!window) return;
  [focused_field(window) finish];
  axp_app_press(window->app, sender.pressToken);
}

- (void)slid:(AXPSlider *)sender {
  const axp_wire_slider guest = sender.guest;
  const int64_t picked = guest.min + llround(sender.doubleValue);
  sender.doubleValue = (double)(guest.value - guest.min);
  AXPWindow *window = window_around(sender);
  if (picked == guest.value || !window) return;
  [focused_field(window) finish];
  axp_app_press_slider(window->app, sender.pressToken, picked);
}

- (id)windowWillReturnFieldEditor:(NSWindow *)sender toObject:(id)client {
  if (![client isKindOfClass:[AXPField class]]) return nil;
  AXPWindow *window = (AXPWindow *)sender;
  if (!window->editor) {
    window->editor = [[AXPEditor alloc] init];
    window->editor.fieldEditor = YES;
  }
  return window->editor;
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
  (void)app;
#ifdef AXP_APP_PROCESS
  return NO; /* the app decides */
#else
  return YES;
#endif
}

#ifdef AXP_APP_PROCESS
- (BOOL)windowShouldClose:(NSWindow *)window {
  if (g_process) axp_process_close_screen(axp_atto_app_process(g_process), (__bridge void *)window);
  return NO; /* close_screen has closed it */
}
#endif

- (void)applicationWillTerminate:(NSNotification *)note {
  (void)note;
#ifdef AXP_APP_PROCESS
  end_process(YES);
#endif
  if (!g_app) return;
  axp_app *retiring = g_app;
  g_app = NULL; /* revoke queued dispatch callbacks before destroying */
  axp_drain_retire(&g_epoch, (uintptr_t)retiring);
  axp_app_close(retiring);
  clear_window(g_window);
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
  if (shot) write_screenshot(g_window, ns(shot));
  [NSApp stop:nil];
  exit(status == AXP_SMOKE_PASS ? 0 : 1);
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
  (void)note;
#ifdef AXP_APP_PROCESS
  if (!start_process()) exit(1);
  /* A test leaves the keyboard to whoever is using this Mac. */
  if (!g_testing) [NSApp activateIgnoringOtherApps:YES];
#else
  [self startGuest];
#endif
}

#ifndef AXP_APP_PROCESS
- (void)startGuest {
  g_window = make_window(@"AttoXP");
  const axp_adapter_v1 adapter = adapter_for(g_window);
  const axp_ui_result created = axp_app_create(axp_guest_linked(), &adapter, &g_app);
  axp_ui_result started = created;
  if (created == AXP_UI_OK) {
    g_window->app = g_app;
    started = axp_drain_bind(&g_epoch, (uintptr_t)g_app)
                  ? axp_app_start(g_app) : AXP_UI_BAD_ARGUMENT;
    if (started != AXP_UI_OK) {
      axp_app *retiring = g_app;
      g_app = NULL;
      g_window->app = NULL;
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
    _driver = (axp_smoke_driver){(__bridge void *)g_window, smoke_press, smoke_read, smoke_ready, smoke_pick, smoke_type};
    axp_smoke_begin(&_smoke, axp_smoke_linked());
    _timer = [NSTimer scheduledTimerWithTimeInterval:0.02
                                              target:self
                                            selector:@selector(smokeTick:)
                                            userInfo:nil
                                             repeats:YES];
  }
}
#endif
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
