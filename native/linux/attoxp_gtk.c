/* GTK4 adapter: AttoXP nodes as real GtkBox, GtkLabel and GtkButton. */
#include <gtk/gtk.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "attoxp_app.h"
#include "attoxp_smoke.h"
#include "attoxp_wire_v1.h"
#include "../shared/attoxp_drain_epoch.h"

static axp_app *g_app;
static axp_drain_epoch g_epoch = AXP_DRAIN_EPOCH_INIT;
static GtkWidget *g_views[AXP_UI_MAX_NODES + 1u];
static GtkWindow *g_window;
static pthread_t g_ui_thread;
static axp_smoke g_smoke;
static int g_exit_code;

static int is_ui(void *ctx) { (void)ctx; return pthread_equal(pthread_self(), g_ui_thread); }

static gboolean drain_idle(gpointer data) {
  const axp_drain_ticket *ticket = (const axp_drain_ticket *)data;
  /* Revalidate both allocation address and never-reused generation on the
   * GTK UI thread before touching native state; same-address ABA is denied. */
  if (g_app && axp_drain_accepts(&g_epoch, *ticket, (uintptr_t)g_app))
    axp_app_drain(g_app);
  return G_SOURCE_REMOVE;
}
static void post_drain(void *ctx, axp_app *app) {
  (void)ctx;
  axp_drain_ticket ticket;
  if (!axp_drain_snapshot(&g_epoch, (uintptr_t)app, &ticket)) return;
  axp_drain_ticket *owned = g_try_new(axp_drain_ticket, 1);
  if (!owned) return; /* Allocation failure is not evidence of a drained event. */
  *owned = ticket;
  /* g_free is invoked after dispatch or source cancellation; queued data
   * owns only ticket bytes and never owns the native app allocation. */
  if (!g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, drain_idle, owned, g_free))
    g_free(owned);
}

static void on_clicked(GtkButton *button, gpointer data) {
  (void)button;
  axp_app_press(g_app, *(const axp_ui_handle_v1 *)data);
}

static gboolean on_state_set(GtkSwitch *view, gboolean on, gpointer data);

/* Shows the guest's value without reporting it back as a user toggle. */
static int show_switch(GtkSwitch *view, const char *text) {
  if (strcmp(text, "0") != 0 && strcmp(text, "1") != 0) return 0;
  g_signal_handlers_block_matched(view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)on_state_set, NULL);
  gtk_switch_set_active(view, text[0] == '1');
  gtk_switch_set_state(view, text[0] == '1');
  g_signal_handlers_unblock_matched(view, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, (gpointer)on_state_set, NULL);
  return 1;
}

/* The user flipped the switch. `state` still holds the guest's value, so put the
 * switch back and let the guest decide. */
static gboolean on_state_set(GtkSwitch *view, gboolean on, gpointer data) {
  (void)on;
  show_switch(view, gtk_switch_get_state(view) ? "1" : "0");
  axp_app_press(g_app, *(const axp_ui_handle_v1 *)data);
  return TRUE;
}

/* A GtkScale runs from 0 to max - min, because a double can't hold every i64
 * exactly. GTK has no "let go" signal, so on_slider_event watches for it. */
typedef struct slider_state {
  axp_ui_handle_v1 token;
  axp_wire_slider guest;
  int dragging;
} slider_state;

static slider_state *slider_of(GtkWidget *view) { return g_object_get_data(G_OBJECT(view), "axp-slider"); }

static int show_slider(GtkWidget *view, const char *text) {
  slider_state *s = slider_of(view);
  if (!axp_wire_parse_slider((const uint8_t *)text, strlen(text), &s->guest)) return 0;
  gtk_range_set_range(GTK_RANGE(view), 0, (double)(s->guest.max - s->guest.min));
  gtk_range_set_value(GTK_RANGE(view), (double)(s->guest.value - s->guest.min));
  return 1;
}

/* Puts the slider back and lets the guest decide. */
static void slider_picked(GtkWidget *view, double offset) {
  slider_state *s = slider_of(view);
  const int64_t span = s->guest.max - s->guest.min;
  const int64_t steps = offset <= 0 ? 0 : offset >= (double)span ? span : (int64_t)(offset + 0.5);
  const int64_t picked = s->guest.min + steps;
  gtk_range_set_value(GTK_RANGE(view), (double)(s->guest.value - s->guest.min));
  if (picked != s->guest.value) axp_app_press_slider(g_app, s->token, picked);
}

/* Only user input emits change-value. During a drag let the thumb follow. */
static gboolean on_change_value(GtkRange *range, GtkScrollType scroll, double offset, gpointer data) {
  (void)scroll;
  (void)data;
  if (slider_of(GTK_WIDGET(range))->dragging) return FALSE;
  slider_picked(GTK_WIDGET(range), offset); /* keyboard or scroll wheel */
  return TRUE;
}

static gboolean on_slider_event(GtkEventControllerLegacy *controller, GdkEvent *event, gpointer data) {
  (void)data;
  GtkWidget *view = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
  slider_state *s = slider_of(view);
  switch (gdk_event_get_event_type(event)) {
    case GDK_BUTTON_PRESS:
    case GDK_TOUCH_BEGIN:
      s->dragging = 1;
      break;
    case GDK_BUTTON_RELEASE:
    case GDK_TOUCH_END:
      if (s->dragging) {
        s->dragging = 0;
        slider_picked(view, gtk_range_get_value(GTK_RANGE(view)));
      }
      break;
    case GDK_TOUCH_CANCEL:
    case GDK_GRAB_BROKEN:
      s->dragging = 0;
      gtk_range_set_value(GTK_RANGE(view), (double)(s->guest.value - s->guest.min));
      break;
    default:
      break;
  }
  return FALSE; /* GtkScale still handles the event */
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
    case AXP_NODE_SWITCH: {
      if (strcmp(text, "0") != 0 && strcmp(text, "1") != 0) return AXP_UI_BAD_ARGUMENT;
      view = gtk_switch_new();
      gtk_widget_set_halign(view, GTK_ALIGN_START);
      gtk_widget_set_valign(view, GTK_ALIGN_CENTER);
      axp_ui_handle_v1 *copy = g_new(axp_ui_handle_v1, 1);
      *copy = *token;
      g_signal_connect_data(view, "state-set", G_CALLBACK(on_state_set), copy,
                            (GClosureNotify)g_free, 0);
      show_switch(GTK_SWITCH(view), text);
      break;
    }
    case AXP_NODE_SLIDER: {
      axp_wire_slider range;
      if (!axp_wire_parse_slider((const uint8_t *)text, strlen(text), &range)) return AXP_UI_BAD_ARGUMENT;
      view = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 1);
      gtk_scale_set_draw_value(GTK_SCALE(view), FALSE);
      gtk_widget_set_size_request(view, 200, -1);
      gtk_widget_set_halign(view, GTK_ALIGN_START);
      slider_state *s = g_new0(slider_state, 1);
      s->token = *token;
      g_object_set_data_full(G_OBJECT(view), "axp-slider", s, g_free);
      show_slider(view, text);
      g_signal_connect(view, "change-value", G_CALLBACK(on_change_value), NULL);
      GtkEventController *events = gtk_event_controller_legacy_new();
      gtk_event_controller_set_propagation_phase(events, GTK_PHASE_CAPTURE);
      g_signal_connect(events, "event", G_CALLBACK(on_slider_event), NULL);
      gtk_widget_add_controller(view, events);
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
  if (GTK_IS_SWITCH(view)) return show_switch(GTK_SWITCH(view), text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if (GTK_IS_SCALE(view)) return show_slider(view, text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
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
  if (node > AXP_UI_MAX_NODES || !g_views[node]) return 0;
  if (GTK_IS_SWITCH(g_views[node])) {
    /* The property change a pointer toggle ends in; it emits state-set. */
    GtkSwitch *view = GTK_SWITCH(g_views[node]);
    gtk_switch_set_active(view, !gtk_switch_get_active(view));
    return 1;
  }
  if (!GTK_IS_BUTTON(g_views[node])) return 0;
  /* Emits the same signal a pointer click ends in. */
  g_signal_emit_by_name(g_views[node], "clicked");
  return 1;
}

static int smoke_pick(void *ctx, uint32_t node, int64_t value) {
  (void)ctx;
  if (node > AXP_UI_MAX_NODES || !g_views[node] || !GTK_IS_SCALE(g_views[node])) return 0;
  /* The signal a keyboard or scroll wheel change ends in. */
  gboolean handled = FALSE;
  g_signal_emit_by_name(g_views[node], "change-value", GTK_SCROLL_JUMP,
                        (double)(value - slider_of(g_views[node])->guest.min), &handled);
  return handled;
}

static int smoke_read(void *ctx, uint32_t node, char *out, size_t capacity) {
  (void)ctx;
  if (node > AXP_UI_MAX_NODES || !g_views[node]) return 0;
  const char *text = NULL;
  if (GTK_IS_SCALE(g_views[node])) {
    GtkRange *range = GTK_RANGE(g_views[node]);
    const long long min = slider_of(g_views[node])->guest.min;
    const int n = snprintf(out, capacity, "%lld %lld %lld", min + (long long)(gtk_range_get_value(range) + 0.5), min,
                           min + (long long)gtk_adjustment_get_upper(gtk_range_get_adjustment(range)));
    return n > 0 && (size_t)n < capacity;
  }
  if (GTK_IS_SWITCH(g_views[node])) text = gtk_switch_get_active(GTK_SWITCH(g_views[node])) ? "1" : "0";
  else if (GTK_IS_BUTTON(g_views[node])) text = gtk_button_get_label(GTK_BUTTON(g_views[node]));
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
  static const axp_smoke_driver driver = {NULL, smoke_press, smoke_read, smoke_ready, smoke_pick};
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
    axp_drain_retire(&g_epoch, (uintptr_t)retiring);
    axp_app_close(retiring);
    axp_app_destroy(retiring);
  }
  g_object_unref(application);
  return status != 0 ? status : g_exit_code;
}
