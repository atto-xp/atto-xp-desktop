/* GTK4 adapter: AttoXP nodes as real GtkBox, GtkLabel and GtkButton. */
#include <gtk/gtk.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "attoxp_app.h"
#include "attoxp_smoke.h"
#include "attoxp_wire_v1.h"

static axp_app *g_app;
static GtkWidget *g_views[AXP_UI_MAX_NODES + 1u];
static GtkWindow *g_window;
static pthread_t g_ui_thread;
static axp_smoke g_smoke;
static int g_exit_code;

static int is_ui(void *ctx) { (void)ctx; return pthread_equal(pthread_self(), g_ui_thread); }

static gboolean drain_idle(gpointer app) {
  /* Do not dereference an idle-task pointer after the GTK application stops. */
  if (g_app && g_app == (axp_app *)app) axp_app_drain(g_app);
  return G_SOURCE_REMOVE;
}
static void post_drain(void *ctx, axp_app *app) {
  (void)ctx;
  g_idle_add(drain_idle, app);
}

static void on_clicked(GtkButton *button, gpointer data) {
  (void)button;
  axp_app_press(g_app, *(const axp_ui_handle_v1 *)data);
}

static axp_ui_result create_node(void *ctx, uint32_t id, uint32_t kind, uint32_t parent,
                                 const char *text, const axp_ui_handle_v1 *token) {
  (void)ctx;
  GtkWidget *view;
  switch (kind) {
    case AXP_NODE_COLUMN:
      view = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
      break;
    case AXP_NODE_ROW:
      view = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
      break;
    case AXP_NODE_TEXT:
      view = gtk_label_new(text);
      gtk_label_set_xalign(GTK_LABEL(view), 0.0f);
      break;
    case AXP_NODE_BUTTON: {
      view = gtk_button_new_with_label(text);
      axp_ui_handle_v1 *copy = g_new(axp_ui_handle_v1, 1);
      *copy = *token;
      g_signal_connect_data(view, "clicked", G_CALLBACK(on_clicked), copy,
                            (GClosureNotify)g_free, 0);
      break;
    }
    default:
      return AXP_UI_UNSUPPORTED;
  }
  g_views[id] = view;
  if (parent == 0) {
    gtk_widget_set_margin_top(view, 24);
    gtk_widget_set_margin_start(view, 24);
    gtk_widget_set_margin_end(view, 24);
    gtk_widget_set_margin_bottom(view, 24);
    gtk_window_set_child(g_window, view);
  } else {
    gtk_box_append(GTK_BOX(g_views[parent]), view);
  }
  return AXP_UI_OK;
}

static axp_ui_result set_text(void *ctx, uint32_t id, const char *text) {
  (void)ctx;
  GtkWidget *view = g_views[id];
  if (GTK_IS_BUTTON(view)) gtk_button_set_label(GTK_BUTTON(view), text);
  else if (GTK_IS_LABEL(view)) gtk_label_set_text(GTK_LABEL(view), text);
  else return AXP_UI_UNSUPPORTED;
  return AXP_UI_OK;
}

static axp_ui_result remove_node(void *ctx, uint32_t id) {
  (void)ctx;
  GtkWidget *view = g_views[id];
  GtkWidget *parent = gtk_widget_get_parent(view);
  if (GTK_IS_BOX(parent)) gtk_box_remove(GTK_BOX(parent), view);
  else gtk_window_set_child(g_window, NULL);
  g_views[id] = NULL;
  return AXP_UI_OK;
}

static void quarantined(void *ctx, axp_ui_result why) {
  (void)ctx;
  char message[64];
  snprintf(message, sizeof message, "This app stopped (error %d).", why);
  gtk_window_set_child(g_window, gtk_label_new(message));
}

static int smoke_press(void *ctx, uint32_t node) {
  (void)ctx;
  if (node > AXP_UI_MAX_NODES || !g_views[node] || !GTK_IS_BUTTON(g_views[node])) return 0;
  /* Emits the same signal a pointer click ends in. */
  g_signal_emit_by_name(g_views[node], "clicked");
  return 1;
}

static int smoke_read(void *ctx, uint32_t node, char *out, size_t capacity) {
  (void)ctx;
  if (node > AXP_UI_MAX_NODES || !g_views[node]) return 0;
  const char *text = NULL;
  if (GTK_IS_BUTTON(g_views[node])) text = gtk_button_get_label(GTK_BUTTON(g_views[node]));
  else if (GTK_IS_LABEL(g_views[node])) text = gtk_label_get_text(GTK_LABEL(g_views[node]));
  if (!text || strlen(text) >= capacity) return 0;
  strcpy(out, text);
  return 1;
}

static int smoke_ready(void *ctx) {
  (void)ctx;
  return g_views[1] && gtk_widget_get_mapped(g_views[1]);
}

static gboolean smoke_tick(gpointer data) {
  static const axp_smoke_driver driver = {NULL, smoke_press, smoke_read, smoke_ready};
  const axp_smoke_status status = axp_smoke_tick(&g_smoke, g_app, &driver);
  if (status == AXP_SMOKE_RUNNING) return G_SOURCE_CONTINUE;
  char line[512];
  axp_smoke_report(&g_smoke, g_app, "linux", line, sizeof line);
  puts(line);
  fflush(stdout);
  g_exit_code = status == AXP_SMOKE_PASS ? 0 : 1;
  g_application_quit(G_APPLICATION(data));
  return G_SOURCE_REMOVE;
}

static void activate(GtkApplication *application, gpointer unused) {
  (void)unused;
  g_ui_thread = pthread_self();
  g_window = GTK_WINDOW(gtk_application_window_new(application));
  gtk_window_set_title(g_window, "AttoXP");
  gtk_window_set_default_size(g_window, 480, 320);
  const axp_adapter_v1 adapter = {
      sizeof adapter, 0, NULL, is_ui, post_drain, create_node, set_text, remove_node, NULL, quarantined,
  };
  const axp_ui_result created = axp_app_create(axp_guest_linked(), &adapter, &g_app);
  const axp_ui_result started = created == AXP_UI_OK ? axp_app_start(g_app) : created;
  gtk_window_present(g_window);
  if (started != AXP_UI_OK) {
    fprintf(stderr, "AXP_SMOKE FAIL start status=%d\n", started);
    g_exit_code = 1;
    if (getenv("AXP_SMOKE")) g_application_quit(G_APPLICATION(application));
    return;
  }
  if (getenv("AXP_SMOKE")) {
    axp_smoke_begin(&g_smoke, axp_smoke_linked());
    g_timeout_add(20, smoke_tick, application);
  }
}

int main(int argc, char **argv) {
  GtkApplication *application = gtk_application_new("org.attoxp.desktop", G_APPLICATION_NON_UNIQUE);
  g_signal_connect(application, "activate", G_CALLBACK(activate), NULL);
  const int status = g_application_run(G_APPLICATION(application), argc, argv);
  if (g_app) {
    axp_app *retiring = g_app;
    g_app = NULL;
    axp_app_close(retiring);
    axp_app_destroy(retiring);
  }
  g_object_unref(application);
  return status != 0 ? status : g_exit_code;
}
