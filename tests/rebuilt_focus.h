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
  create_node(NULL, FIRST, kind, 1, text, &none);
  create_node(NULL, FIRST + 1, kind, 1, text, &none);
  committed(NULL, 0);
  if (!focus_on(FIRST + 1)) check("the second control takes the focus", 0);
  remove_node(NULL, FIRST + 1);
  remove_node(NULL, FIRST);
  create_node(NULL, FIRST, AXP_NODE_TEXT, 1, "new", NULL);
  for (int n = 1; n <= after; ++n) create_node(NULL, FIRST + (uint32_t)n, kind, 1, new_text, &none);
  committed(NULL, 0);
  pump();
  const uint32_t now = focused();
  for (int n = after; n >= 0; --n) remove_node(NULL, FIRST + (uint32_t)n);
  committed(NULL, 0);
  return now > FIRST ? (int)(now - FIRST) : now ? -1 : 0;
}

/* The first of two stays and only the second is created again. */
static int focus_stays(void) {
  const axp_ui_handle_v1 none = {0};
  create_node(NULL, FIRST, AXP_NODE_BUTTON, 1, "Delete", &none);
  create_node(NULL, FIRST + 1, AXP_NODE_BUTTON, 1, "Delete", &none);
  committed(NULL, 0);
  focus_on(FIRST);
  remove_node(NULL, FIRST + 1);
  create_node(NULL, FIRST + 1, AXP_NODE_BUTTON, 1, "Delete", &none);
  committed(NULL, 0);
  pump();
  const int stays = focused() == FIRST;
  remove_node(NULL, FIRST + 1);
  remove_node(NULL, FIRST);
  committed(NULL, 0);
  return stays;
}

/* The last control goes, and the texts of those that stay change in the same commit.
 * `focus` is the node that has the focus before. Returns the one that has it after. */
static uint32_t focus_after_new_texts(uint32_t focus, const char *const before[3], const char *const after[3]) {
  const axp_ui_handle_v1 none = {0};
  for (uint32_t n = 0; n < 3; ++n) create_node(NULL, FIRST + n, AXP_NODE_BUTTON, 1, before[n], &none);
  committed(NULL, 0);
  if (!focus_on(FIRST + focus)) check("the control takes the focus", 0);
  remove_node(NULL, FIRST + 2);
  for (uint32_t n = 0; n < 2; ++n) set_text(NULL, FIRST + n, after[n]);
  create_node(NULL, FIRST + 2, AXP_NODE_BUTTON, 1, after[2], &none);
  committed(NULL, 0);
  pump();
  const uint32_t now = focused();
  for (uint32_t n = 3; n-- > 0;) remove_node(NULL, FIRST + n);
  committed(NULL, 0);
  return now;
}

static void rebuilt_focus_cases(void) {
  char text[64] = "?";
  check("typing", smoke_type(NULL, find(AXP_NODE_FIELD), "abcd"));
  pump();
  const void *old = control(find(AXP_NODE_BUTTON));
  check("the button takes the focus", focus_on(find(AXP_NODE_BUTTON)));
  press_focused();
  pump();
  smoke_read(NULL, find(AXP_NODE_FIELD), text, sizeof text);
  check("the keyboard presses the button, which is created again", control(find(AXP_NODE_BUTTON)) != old && !*text);
  check("the new button has the focus", focused() && focused() == find(AXP_NODE_BUTTON));

  check("the second of two equal buttons keeps the focus", focus_after_rebuild(AXP_NODE_BUTTON, "Delete", "Delete", 2) == 2);
  check("nothing gets the focus if an equal button is gone", focus_after_rebuild(AXP_NODE_BUTTON, "Delete", "Delete", 1) == 0);
  check("nothing gets the focus if an equal button is new", focus_after_rebuild(AXP_NODE_BUTTON, "Delete", "Delete", 3) == 0);
  check("nothing gets the focus if the text is new", focus_after_rebuild(AXP_NODE_BUTTON, "Delete", "Add", 2) == 0);
  check("a switch keeps the focus", focus_after_rebuild(AXP_NODE_SWITCH, "0", "1", 2) == 2);
  check("a slider keeps the focus", focus_after_rebuild(AXP_NODE_SLIDER, "5 0 10", "6 0 10", 2) == 2);
  check("nothing gets the focus if a slider's range is new", focus_after_rebuild(AXP_NODE_SLIDER, "5 0 10", "5 0 20", 2) == 0);
  check("a button that stays keeps the focus", focus_stays());
  check("a button that stays keeps the focus if its neighbours get new texts",
        focus_after_new_texts(1, (const char *const[]){"Delete", "Delete", "Edit"}, (const char *const[]){"Edit", "Delete", "Delete"}) == FIRST + 1);
  check("a button that stays does not get the focus with the text of one that went",
        focus_after_new_texts(2, (const char *const[]){"Add", "Edit", "Delete"}, (const char *const[]){"Add", "Delete", "Edit"}) == 0);
}
