/* What happens to the focus when a control is created again. Each platform's test includes
 * its adapter, to look inside it, and runs these cases in the field app from
 * atto-xp-examples, whose Send button is created again when it clears the field.
 * The test defines: */
static uint32_t find(uint32_t kind);  /* the first node of a kind */
static int focus_on(uint32_t id);     /* as the Tab key does; returns whether it worked */
static uint32_t focused(void);        /* 0 if no node has the focus */
static void press_focused(void);      /* as the keyboard does */
static void pump(void);               /* handles all events that wait */
static const void *control(uint32_t id);
static void *adapter_ctx(void);       /* what the adapter's calls get */

static int g_failures;

static void check(const char *what, int ok) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failures;
}

enum { FIRST = AXP_UI_MAX_NODES - 4 };

/* Puts two controls that look the same after the app's own and focuses the second. Then
 * creates them again as `after` controls behind a new label. Returns which one has the
 * focus, from 1; 0 if nothing has it; -1 if something else has it. */
static int focus_after_rebuild(uint32_t kind, const char *text, const char *new_text, int after) {
  const axp_ui_handle_v1 none = {0};
  create_node(adapter_ctx(), FIRST, kind, 1, text, &none);
  create_node(adapter_ctx(), FIRST + 1, kind, 1, text, &none);
  committed(adapter_ctx(), 0);
  if (!focus_on(FIRST + 1)) check("the second control takes the focus", 0);
  remove_node(adapter_ctx(), FIRST + 1);
  remove_node(adapter_ctx(), FIRST);
  create_node(adapter_ctx(), FIRST, AXP_NODE_TEXT, 1, "new", NULL);
  for (int n = 1; n <= after; ++n) create_node(adapter_ctx(), FIRST + (uint32_t)n, kind, 1, new_text, &none);
  committed(adapter_ctx(), 0);
  pump();
  const uint32_t now = focused();
  for (int n = after; n >= 0; --n) remove_node(adapter_ctx(), FIRST + (uint32_t)n);
  committed(adapter_ctx(), 0);
  return now > FIRST ? (int)(now - FIRST) : now ? -1 : 0;
}

/* Four buttons, or labels if the text starts with #. The first `stay` of them stay and the
 * rest are created again, all with the texts in `after`. Returns which one has the focus,
 * from 1, if `focus` had it before; 0 if nothing has it. */
static uint32_t focus_moves(uint32_t focus, uint32_t stay, const char *const before[4], const char *const after[4]) {
  const axp_ui_handle_v1 none = {0};
  for (uint32_t n = 0; n < 4; ++n)
    create_node(adapter_ctx(), FIRST + n, *before[n] == '#' ? AXP_NODE_TEXT : AXP_NODE_BUTTON, 1, before[n], &none);
  committed(adapter_ctx(), 0);
  if (!focus_on(FIRST + focus - 1)) check("the control takes the focus", 0);
  for (uint32_t n = 4; n-- > stay;) remove_node(adapter_ctx(), FIRST + n);
  for (uint32_t n = 0; n < stay; ++n) set_text(adapter_ctx(), FIRST + n, after[n]);
  for (uint32_t n = stay; n < 4; ++n)
    create_node(adapter_ctx(), FIRST + n, *after[n] == '#' ? AXP_NODE_TEXT : AXP_NODE_BUTTON, 1, after[n], &none);
  committed(adapter_ctx(), 0);
  pump();
  const uint32_t now = focused();
  for (uint32_t n = 4; n-- > 0;) remove_node(adapter_ctx(), FIRST + n);
  committed(adapter_ctx(), 0);
  return now ? now - FIRST + 1 : 0;
}
#define TEXTS(...) ((const char *const[4]){__VA_ARGS__})

static void rebuilt_focus_cases(void) {
  char text[64] = "?";
  check("typing", smoke_type(adapter_ctx(), find(AXP_NODE_FIELD), "abcd"));
  pump();
  const void *old = control(find(AXP_NODE_BUTTON));
  check("the button takes the focus", focus_on(find(AXP_NODE_BUTTON)));
  press_focused();
  pump();
  smoke_read(adapter_ctx(), find(AXP_NODE_FIELD), text, sizeof text);
  check("the keyboard presses the button, which is created again", control(find(AXP_NODE_BUTTON)) != old && !*text);
  check("the new button has the focus", focused() && focused() == find(AXP_NODE_BUTTON));

  check("the second of two equal buttons keeps the focus", focus_after_rebuild(AXP_NODE_BUTTON, "Delete", "Delete", 2) == 2);
  check("nothing gets the focus if an equal button is gone", focus_after_rebuild(AXP_NODE_BUTTON, "Delete", "Delete", 1) == 0);
  check("nothing gets the focus if an equal button is new", focus_after_rebuild(AXP_NODE_BUTTON, "Delete", "Delete", 3) == 0);
  check("nothing gets the focus if the text is new", focus_after_rebuild(AXP_NODE_BUTTON, "Delete", "Add", 2) == 0);
  check("a switch keeps the focus", focus_after_rebuild(AXP_NODE_SWITCH, "0", "1", 2) == 2);
  check("a slider keeps the focus", focus_after_rebuild(AXP_NODE_SLIDER, "5 0 10", "6 0 10", 2) == 2);
  check("nothing gets the focus if a slider's range is new", focus_after_rebuild(AXP_NODE_SLIDER, "5 0 10", "5 0 20", 2) == 0);
  check("a button that stays keeps the focus",
        focus_moves(1, 1, TEXTS("Delete", "Delete", "#", "#"), TEXTS("Delete", "Delete", "#", "#")) == 1);
  check("a button that stays keeps the focus if its neighbours get new texts",
        focus_moves(2, 3, TEXTS("Delete", "Delete", "Edit", "#"), TEXTS("Edit", "Delete", "Delete", "Add")) == 2);
  check("a button that stays does not get the focus with the text of one that went",
        focus_moves(4, 3, TEXTS("#", "Add", "Edit", "Delete"), TEXTS("#", "Add", "Delete", "Edit")) == 0);
  check("a button that stays does not count if it gets a new text",
        focus_moves(3, 1, TEXTS("Delete", "#", "Delete", "#"), TEXTS("Edit", "#", "Delete", "Delete")) == 0);
  check("a new button keeps the focus if one that stays gets a new text",
        focus_moves(3, 1, TEXTS("Delete", "#", "Delete", "#"), TEXTS("Edit", "#", "Delete", "#")) == 3);
}
