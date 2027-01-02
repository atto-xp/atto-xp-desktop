/* appkit_quit_test.m on GTK4: the user types a to-do, presses Add, and the session ends at once.
 * The app must still save it, and end with exit code 0. The workflow checks both. */
#define main adapter_main
#include "../native/linux/attoxp_gtk.c"
#undef main

enum { FIELD = 3, ADD = 4 }; /* of the list screen in apps/todo */

static gboolean type_and_quit(gpointer unused) {
  static int waited;
  (void)unused;
  screen *list = g_screens && g_screens->len ? g_screens->pdata[0] : NULL;
  if (!list || !list->views[ADD] || !smoke_ready(list)) {
    if (++waited < 400) return G_SOURCE_CONTINUE;
    puts("GTK_QUIT_TEST FAIL: no window");
    exit(3);
  }
  if (!smoke_type(list, FIELD, "Last second") || !smoke_press(list, ADD)) {
    puts("GTK_QUIT_TEST FAIL: can't type or press");
    exit(3);
  }
  puts("GTK_QUIT_TEST quits");
  g_application_quit(G_APPLICATION(g_application));
  return G_SOURCE_REMOVE;
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  g_timeout_add(50, type_and_quit, NULL);
  return adapter_main(argc, argv);
}
