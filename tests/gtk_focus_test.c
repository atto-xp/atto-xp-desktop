/* rebuilt_focus.h on real GTK4 controls. */
#define main adapter_main
#include "../native/linux/attoxp_gtk.c"
#undef main
#include "rebuilt_focus.h"

static uint32_t find(uint32_t kind) {
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (g_screen.kinds[id] == kind) return id;
  return 0;
}
static const void *control(uint32_t id) { return g_screen.views[id]; }

static void *adapter_ctx(void) { return &g_screen; }

static uint32_t focused(void) {
  GtkWidget *focus = gtk_window_get_focus(g_screen.window);
  for (uint32_t id = 1; focus && id <= AXP_UI_MAX_NODES; ++id)
    if (g_screen.views[id] && (focus == g_screen.views[id] || gtk_widget_is_ancestor(focus, g_screen.views[id]))) return id;
  return 0;
}
static int focus_on(uint32_t id) { return gtk_widget_grab_focus(g_screen.views[id]) && focused() == id; }
static void press_focused(void) { gtk_widget_activate(gtk_window_get_focus(g_screen.window)); }

/* Long enough for a few frames, in which GTK may move the focus, and for the moment that
 * a button stays down when the keyboard presses it. */
static void pump(void) {
  const gint64 end = g_get_monotonic_time() + 600 * 1000;
  while (g_get_monotonic_time() < end)
    if (!g_main_context_iteration(NULL, FALSE)) g_usleep(1000);
}

static gboolean run(gpointer unused) {
  (void)unused;
  if (!find(AXP_NODE_FIELD)) return G_SOURCE_CONTINUE; /* the app is still starting */
  rebuilt_focus_cases();
  printf("REBUILT_FOCUS_TEST %s\n", g_failures ? "FAIL" : "PASS");
  exit(g_failures != 0);
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  g_timeout_add(50, run, NULL);
  return adapter_main(argc, argv);
}
