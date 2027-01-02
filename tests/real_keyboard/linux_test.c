/* Types on a real Japanese input method (Mozc, through IBus) in the press app, presses a
 * button in the middle of a word and types on. xdotool sends the keys and clicks through
 * the X server. A smoke script can't show this, because it stands in for the input method.
 * Node ids are node index + 1, as in the smoke scripts. */
#define main attoxp_main
#include "../../native/linux/attoxp_gtk.c"
#undef main
#include <gdk/x11/gdkx.h>

enum { FIELD = 2, COUNT = 3, GREETING = 4, STATUS = 5, TICK_MS = 50, STEP_MS = 30000 };

/* One thing the user does, then what the app must show. `word` is the unfinished word. */
typedef struct {
  const char *keys; /* or NULL to click `click` */
  uint32_t click;
  const char *typed, *word, *greeting, *status;
} step;

static const step STEPS[] = {
    {NULL, FIELD, "", "", "Hi !", "pressed=0"},
    /* Switches Mozc from Latin letters to Japanese. */
    {"Hiragana_Katakana", 0, "", "", "Hi !", "pressed=0"},
    {"k a s a", 0, "かさ", "かさ", "Hi かさ!", "pressed=0"},
    /* The press ends the word. An input method that isn't told would send it again. */
    {NULL, COUNT, "かさ", "", "Hi かさ!", "pressed=1"},
    {NULL, FIELD, "かさ", "", "Hi かさ!", "pressed=1"},
    {"End k a", 0, "かさか", "か", "Hi かさか!", "pressed=1"},
    /* Enter accepts the word, and the next press doesn't add it again. */
    {"Return", 0, "かさか", "", "Hi かさか!", "pressed=1"},
    {NULL, COUNT, "かさか", "", "Hi かさか!", "pressed=2"},
};

static size_t g_step;
static int g_sent, g_waited, g_failed = 1;

static void xdotool(const char *arguments) {
  char *line = g_strdup_printf("xdotool %s", arguments);
  GError *error = NULL;
  if (!g_spawn_command_line_async(line, &error)) g_error("%s: %s", line, error->message);
  g_free(line);
}

static void act(const step *s) {
  const unsigned long window = gdk_x11_surface_get_xid(gtk_native_get_surface(GTK_NATIVE(g_screen.window)));
  char *line;
  if (s->keys) {
    line = g_strdup_printf("key --delay 120 %s", s->keys);
  } else {
    GtkWidget *view = g_screen.views[s->click];
    const graphene_point_t middle = {(float)gtk_widget_get_width(view) / 2, (float)gtk_widget_get_height(view) / 2};
    graphene_point_t at;
    double dx, dy;
    g_assert_true(gtk_widget_compute_point(view, GTK_WIDGET(g_screen.window), &middle, &at));
    gtk_native_get_surface_transform(GTK_NATIVE(g_screen.window), &dx, &dy);
    line = g_strdup_printf("windowfocus --sync %lu mousemove --window %lu %d %d click 1", window, window,
                           (int)(at.x + dx), (int)(at.y + dy));
  }
  xdotool(line);
  g_free(line);
}

static int shows(uint32_t node, const char *wanted) {
  char text[512];
  return smoke_read(&g_screen, node, text, sizeof text) && strcmp(text, wanted) == 0;
}

/* A click moves the focus to what was clicked. Keys need the field to have it. */
static int focus_is_on(GtkWidget *view) {
  return gtk_window_get_focus(g_screen.window) == view || has_focus(view);
}

static gboolean tick(gpointer unused) {
  (void)unused;
  if (!g_app || !smoke_ready(&g_screen)) return G_SOURCE_CONTINUE;
  const step *s = &STEPS[g_step];
  const char *word = field_of(g_screen.views[FIELD])->preedit;
  if (!g_sent) {
    act(s);
    g_sent = 1;
    g_waited = 0;
    return G_SOURCE_CONTINUE;
  }
  if (focus_is_on(g_screen.views[s->click ? s->click : FIELD]) && shows(FIELD, s->typed) && strcmp(word, s->word) == 0 &&
      shows(GREETING, s->greeting) && shows(STATUS, s->status)) {
    printf("step %zu ok: \"%s\", unfinished \"%s\", %s\n", g_step + 1, s->typed, word, s->status);
    g_sent = 0;
    if (++g_step < G_N_ELEMENTS(STEPS)) return G_SOURCE_CONTINUE;
    g_failed = 0;
  } else if ((g_waited += TICK_MS) < STEP_MS) {
    return G_SOURCE_CONTINUE;
  } else {
    char typed[512] = "?", greeting[512] = "?", status[512] = "?";
    smoke_read(&g_screen, FIELD, typed, sizeof typed);
    smoke_read(&g_screen, GREETING, greeting, sizeof greeting);
    smoke_read(&g_screen, STATUS, status, sizeof status);
    printf("step %zu FAIL: wanted \"%s\", unfinished \"%s\", %s, %s\n", g_step + 1, s->typed, s->word, s->greeting, s->status);
    printf("  got \"%s\", unfinished \"%s\", %s, %s\n", typed, word, greeting, status);
  }
  g_application_quit(g_application_get_default());
  return G_SOURCE_REMOVE;
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  g_timeout_add(TICK_MS, tick, NULL);
  const int status = attoxp_main(argc, argv);
  printf("AXP_REAL_KEYBOARD %s\n", g_failed || status ? "FAIL" : "PASS");
  return g_failed || status;
}
