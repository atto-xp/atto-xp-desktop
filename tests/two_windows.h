/* Two screens of one app, each in its own window. Each has a field and a button that look
 * the same in both, and what happens in one window must leave the other as it is. Include
 * it after rebuilt_focus.h. The test defines: */
static void *new_window(axp_adapter_v1 *adapter); /* shown, and the adapter that draws on it */
static void window_gets(void *window, axp_app *app);
static int focus_in(void *window, uint32_t id);   /* as the Tab key does; returns whether it worked */
static uint32_t focused_in(void *window);         /* 0 if no node has the focus */

typedef struct side {
  void *window;
  axp_app *app;
  int64_t first;  /* its field's action; the button's is the next one */
  char typed[64]; /* the last text that it reported */
  int presses;
} side;

static axp_ui_result side_event(void *ctx, const axp_screen_event *event) {
  side *s = ctx;
  if (event->kind == AXP_SCREEN_PRESSED) ++s->presses;
  if (event->kind == AXP_SCREEN_TYPED && event->text_len < sizeof s->typed) {
    memcpy(s->typed, event->text, event->text_len);
    s->typed[event->text_len] = '\0';
  }
  return AXP_UI_QUEUED;
}

/* A column with a field and a button. With `news`, a label comes before them, so both are
 * created again. Returns the field's node; the button is the next one. */
static uint32_t show_side(side *s, int news) {
  axp_screen_node nodes[4] = {{.kind = AXP_NODE_COLUMN}};
  uint32_t count = 1;
  if (news) nodes[count++] = (axp_screen_node){.kind = AXP_NODE_TEXT, .parent = 1, .text = (const uint8_t *)"news", .text_len = 4};
  const uint32_t field = count + 1;
  nodes[count++] = (axp_screen_node){AXP_NODE_FIELD, 1, s->first, (const uint8_t *)"Name\n0\n", 7};
  nodes[count++] = (axp_screen_node){AXP_NODE_BUTTON, 1, s->first + 1, (const uint8_t *)"Send", 4};
  check("the window shows its view", axp_app_show(s->app, nodes, count) == AXP_UI_OK);
  return field;
}

static void open_side(side *s, int64_t first) {
  axp_adapter_v1 adapter;
  *s = (side){.first = first};
  s->window = new_window(&adapter);
  const axp_screen_v1 events = {.struct_size = sizeof events, .ctx = s, .event = side_event};
  check("a window opens", axp_app_create_screen(&events, &adapter, &s->app) == AXP_UI_OK);
  window_gets(s->window, s->app);
}

static int reads(const side *s, uint32_t node, const char *wanted) {
  char text[64] = "?";
  return smoke_read(s->window, node, text, sizeof text) && strcmp(text, wanted) == 0;
}

static void two_windows_cases(void) {
  static side a, b;
  open_side(&a, 1);
  open_side(&b, 11);
  const uint32_t af = show_side(&a, 0), bf = show_side(&b, 0);
  pump();

  check("each window has its own focus", focus_in(a.window, af + 1) && focus_in(b.window, bf + 1) && focused_in(a.window) == af + 1);
  show_side(&a, 1);
  pump();
  check("a button that is created again keeps the focus in its window", focused_in(a.window) == af + 2);
  check("and the other window keeps its own", focused_in(b.window) == bf + 1);
  show_side(&a, 0);
  pump();

  check("typing in one window", smoke_type(a.window, af, "one") && reads(&a, af, "one") && strcmp(a.typed, "one") == 0);
  check("typing in the other", smoke_type(b.window, bf, "two") && reads(&b, bf, "two") && strcmp(b.typed, "two") == 0);
  pump();
  check("the first window keeps its text", reads(&a, af, "one") && strcmp(a.typed, "one") == 0);
  check("the first window's field keeps the focus", focused_in(a.window) == af);
  show_side(&a, 1);
  pump();
  check("a field that is created again keeps text and focus", reads(&a, af + 1, "one") && focused_in(a.window) == af + 1);
  check("and the other window's field keeps its own", reads(&b, bf, "two") && focused_in(b.window) == bf);
  show_side(&a, 0);
  check("typing goes on in the first window", smoke_type(a.window, af, "one more") && strcmp(a.typed, "one more") == 0);
  check("and in the other", smoke_type(b.window, bf, "two more") && strcmp(b.typed, "two more") == 0);
  check("nothing went to the wrong window", reads(&a, af, "one more") && strcmp(a.typed, "one more") == 0);
  check("a press goes to its own window", smoke_press(b.window, bf + 1) && b.presses == 1 && a.presses == 0);
}
