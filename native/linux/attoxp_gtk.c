/* GTK4 adapter: AttoXP nodes as real GtkLabel, GtkButton, GtkSwitch, GtkScale and
 * GtkEntry. A GTK widget that changes parent loses the focus and the input method's
 * unfinished word, so all controls are children of one panel. Columns and rows are
 * tracked here and laid out by hand. */
#include <gtk/gtk.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "attoxp_app.h"
#include "attoxp_smoke.h"
#include "attoxp_wire_v1.h"
#include "../shared/attoxp_drain_epoch.h"
#include "../shared/attoxp_lost_focus.h"
#ifdef AXP_APP_PROCESS
#include <glib-unix.h>
#include "attoxp_atto_app.h"
#include "attoxp_screen_smoke.h"
#endif

/* One window, and the adapter's ctx. An app with a guest has one. An app that is an Atto
 * process (AXP_APP_PROCESS) has one for each screen it opens, and g_app and g_screen are
 * not used then. */
typedef struct screen {
  axp_app *app; /* NULL once the app is closed */
  GtkWindow *window;
  GtkWidget *panel;
  GtkWidget *views[AXP_UI_MAX_NODES + 1u]; /* NULL for containers */
  uint32_t kinds[AXP_UI_MAX_NODES + 1u], parents[AXP_UI_MAX_NODES + 1u];
  /* A removed field that the user is typing in. If the same commit creates it again,
   * this widget is used again: a new one would lose the focus, the cursor and any word
   * the input method has not finished. */
  GtkWidget *parked;
  axp_lost_focus lost;
  char *name;
} screen;
static axp_app *g_app;
static axp_drain_epoch g_epoch = AXP_DRAIN_EPOCH_INIT;
static screen g_screen;
static pthread_t g_ui_thread;
#ifndef AXP_APP_PROCESS
static axp_smoke g_smoke;
#endif
static int g_exit_code;

#define GAP 12

/* The screen that a control or its panel is on. Every control is a child of the panel, and
 * is destroyed before its screen. */
static screen *screen_around(GtkWidget *view) {
  for (; view; view = gtk_widget_get_parent(view)) {
    screen *s = g_object_get_data(G_OBJECT(view), "axp-screen");
    if (s) return s;
  }
  return NULL;
}
static axp_app *app_around(gpointer view) {
  const screen *s = screen_around(view);
  return s ? s->app : NULL;
}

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

/* One line of text. The user's typing stays as it is; only a new revision from the
 * guest replaces it. GTK keeps an unfinished word (`preedit`) out of the entry's text. */
typedef struct field_state {
  axp_ui_handle_v1 token;
  int64_t field; /* names the field, also when its node is rebuilt */
  int64_t revision;
  char *preedit;
  int unsent, replacing;
} field_state;

static field_state *field_of(GtkWidget *view) { return view ? g_object_get_data(G_OBJECT(view), "axp-field") : NULL; }

static void free_field(gpointer data) {
  g_free(((field_state *)data)->preedit);
  g_free(data);
}

/* What the user sees. An unfinished word takes the place of the selection. */
static char *field_text(GtkWidget *view) {
  const char *text = gtk_editable_get_text(GTK_EDITABLE(view));
  const char *preedit = field_of(view)->preedit;
  if (!*preedit) return g_strdup(text);
  int from, to;
  gtk_editable_get_selection_bounds(GTK_EDITABLE(view), &from, &to);
  const char *rest = g_utf8_offset_to_pointer(text, to);
  return g_strdup_printf("%.*s%s%s", (int)(g_utf8_offset_to_pointer(text, from) - text), text, preedit, rest);
}

static void replace_field_text(GtkWidget *view, const char *text, int cursor) {
  field_state *s = field_of(view);
  s->replacing = 1;
  gtk_editable_set_text(GTK_EDITABLE(view), text);
  gtk_editable_set_position(GTK_EDITABLE(view), cursor);
  s->replacing = 0;
}

/* Sends the whole text. While an input method is composing, text the runtime refuses
 * waits until the word is finished. */
static void report_field(GtkWidget *view) {
  field_state *s = field_of(view);
  axp_app *app = app_around(view);
  if (!app || s->replacing) return;
  char *text = field_text(view);
  s->unsent = axp_app_edit(app, s->token, s->revision, text, strlen(text)) == AXP_UI_QUOTA;
  g_free(text);
}

static void set_preedit(field_state *s, const char *preedit) {
  char *copy = g_strdup(preedit);
  g_free(s->preedit);
  s->preedit = copy;
}

/* Keeps the characters and tells the input method that the word is over. Some input
 * methods insert the word themselves then, and others drop it. */
static void finish_field(GtkWidget *view) {
  field_state *s = field_of(view);
  if (*s->preedit) {
    char *word = g_strdup(s->preedit), *before = g_strdup(gtk_editable_get_text(GTK_EDITABLE(view)));
    s->replacing = 1;
    gtk_entry_reset_im_context(GTK_ENTRY(view));
    set_preedit(s, "");
    if (strcmp(before, gtk_editable_get_text(GTK_EDITABLE(view))) == 0) {
      gtk_editable_delete_selection(GTK_EDITABLE(view));
      int at = gtk_editable_get_position(GTK_EDITABLE(view));
      gtk_editable_insert_text(GTK_EDITABLE(view), word, -1, &at);
      gtk_editable_set_position(GTK_EDITABLE(view), at);
    }
    s->replacing = 0;
    g_free(before);
    g_free(word);
  }
  report_field(view);
}

/* Before any press, which must see the text the user sees. */
static void finish_typing(gpointer pressed) {
  const screen *on = screen_around(pressed);
  for (uint32_t id = 1; on && id <= AXP_UI_MAX_NODES; ++id)
    if (field_of(on->views[id])) finish_field(on->views[id]);
}

static int show_field(GtkWidget *view, const char *text) {
  field_state *s = field_of(view);
  axp_wire_field guest;
  if (!axp_wire_parse_field((const uint8_t *)text, strlen(text), &guest)) return 0;
  char *label = g_strndup((const char *)guest.label, guest.label_len);
  gtk_entry_set_placeholder_text(GTK_ENTRY(view), label);
  gtk_accessible_update_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  g_free(label);
  if (guest.revision != s->revision) {
    s->revision = guest.revision;
    s->unsent = 0;
    s->replacing = 1;
    if (*s->preedit) gtk_entry_reset_im_context(GTK_ENTRY(view));
    set_preedit(s, "");
    char *contents = g_strndup((const char *)guest.contents, guest.contents_len);
    gtk_editable_set_enable_undo(GTK_EDITABLE(view), FALSE); /* forgets the old text */
    replace_field_text(view, contents, -1);
    gtk_editable_set_enable_undo(GTK_EDITABLE(view), TRUE);
    g_free(contents);
  }
  return 1;
}

/* Pasted line breaks and control characters become spaces, and text that does not fit
 * is cut after a whole character. Doing it here keeps undo working. */
static void on_field_insert(GtkEditable *entry, const char *text, int length, int *position, gpointer data) {
  const size_t used = strlen(gtk_editable_get_text(entry));
  const size_t room = used < AXP_UI_MAX_FIELD_BYTES ? AXP_UI_MAX_FIELD_BYTES - used : 0;
  GString *kept = g_string_new_len(text, length < 0 ? (gssize)strlen(text) : length);
  for (size_t at = 0; at < kept->len;) {
    const size_t size = (size_t)(g_utf8_next_char(kept->str + at) - (kept->str + at));
    if (!axp_wire_valid_line((const uint8_t *)kept->str + at, size)) {
      g_string_erase(kept, (gssize)at, (gssize)size);
      g_string_insert_c(kept, (gssize)at, ' ');
      at += 1;
    } else {
      at += size;
    }
  }
  if (kept->len > room) {
    const int count = (int)g_utf8_strlen(kept->str, -1);
    PangoLogAttr *breaks = g_new0(PangoLogAttr, count + 1);
    pango_get_log_attrs(kept->str, (int)kept->len, -1, pango_language_get_default(), breaks, count + 1);
    size_t whole = 0;
    const char *at = kept->str;
    for (int n = 0; (size_t)(at - kept->str) <= room; ++n, at = g_utf8_next_char(at))
      if (breaks[n].is_cursor_position) whole = (size_t)(at - kept->str);
    g_string_truncate(kept, whole);
    g_free(breaks);
  }
  g_signal_handlers_block_by_func(entry, (gpointer)on_field_insert, data);
  if (kept->len) gtk_editable_insert_text(entry, kept->str, (int)kept->len, position);
  g_signal_handlers_unblock_by_func(entry, (gpointer)on_field_insert, data);
  g_signal_stop_emission_by_name(entry, "insert-text");
  g_string_free(kept, TRUE);
}

static void on_field_changed(GtkEditable *entry, gpointer data) {
  (void)data;
  report_field(GTK_WIDGET(entry));
}

static void on_field_preedit(GtkText *text, const char *preedit, gpointer entry) {
  (void)text;
  set_preedit(field_of(entry), preedit);
  report_field(entry);
}

static void on_field_enter(GtkEntry *entry, gpointer data) {
  (void)data;
  field_state *s = field_of(GTK_WIDGET(entry));
  const int composing = *s->preedit != 0; /* then this Enter only ends the word */
  finish_field(GTK_WIDGET(entry));
  axp_app *app = app_around(entry);
  if (!composing && app) axp_app_press(app, s->token);
}

static int has_focus(GtkWidget *view) {
  GtkWidget *focus = gtk_window_get_focus(screen_around(view)->window);
  return focus && gtk_widget_is_ancestor(focus, view);
}

static void discard_parked(screen *on) {
  GtkWidget *view = on->parked;
  on->parked = NULL;
  if (view) gtk_widget_unparent(view);
}

/* Layout. Children get their natural size along the container and its full size across
 * it, as in a GtkBox. */
static int measure_node(const screen *on, uint32_t id, GtkOrientation side) {
  int min, size = 0, gap = 0;
  if (on->views[id]) {
    gtk_widget_measure(on->views[id], side, -1, &min, &size, NULL, NULL);
    return size;
  }
  const int along = (on->kinds[id] == AXP_NODE_COLUMN) == (side == GTK_ORIENTATION_VERTICAL);
  for (uint32_t child = 1; child <= AXP_UI_MAX_NODES; ++child) {
    if (!on->kinds[child] || on->parents[child] != id) continue;
    const int next = measure_node(on, child, side);
    size = along ? size + gap + next : MAX(size, next);
    gap = GAP;
  }
  return size;
}

static void place_node(const screen *on, uint32_t id, int x, int y, int width, int height) {
  if (on->views[id]) {
    if (gtk_widget_get_direction(on->panel) == GTK_TEXT_DIR_RTL) x = gtk_widget_get_width(on->panel) - x - width;
    gtk_widget_size_allocate(on->views[id], &(GtkAllocation){x, y, width, height}, -1);
    return;
  }
  const int column = on->kinds[id] == AXP_NODE_COLUMN;
  for (uint32_t child = 1; child <= AXP_UI_MAX_NODES; ++child) {
    if (!on->kinds[child] || on->parents[child] != id) continue;
    const int size = measure_node(on, child, column ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL);
    place_node(on, child, x, y, column ? width : size, column ? size : height);
    if (column) y += size + GAP;
    else x += size + GAP;
  }
}

static void measure_panel(GtkWidget *panel, GtkOrientation side, int for_size, int *min, int *natural,
                          int *min_baseline, int *natural_baseline) {
  const screen *on = screen_around(panel);
  (void)for_size;
  *min_baseline = *natural_baseline = -1;
  *min = *natural = on->kinds[1] ? measure_node(on, 1, side) : 0;
}

static void allocate_panel(GtkWidget *panel, int width, int height, int baseline) {
  const screen *on = screen_around(panel);
  (void)baseline;
  if (on->kinds[1]) place_node(on, 1, 0, 0, width, height);
}

static void on_clicked(GtkButton *button, gpointer data) {
  finish_typing(button);
  axp_app_press(app_around(button), *(const axp_ui_handle_v1 *)data);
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
  finish_typing(view);
  show_switch(view, gtk_switch_get_state(view) ? "1" : "0");
  axp_app_press(app_around(view), *(const axp_ui_handle_v1 *)data);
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
  if (picked == s->guest.value) return;
  finish_typing(view);
  axp_app_press_slider(app_around(view), s->token, picked);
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
  screen *on = ctx;
  GtkWidget *view = NULL;
  switch (kind) {
    case AXP_NODE_COLUMN:
    case AXP_NODE_ROW:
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
    case AXP_NODE_FIELD: {
      const int64_t field = axp_app_field(on->app, *token);
      if (on->parked && field_of(on->parked)->field == field) {
        view = on->parked;
        on->parked = NULL;
      } else {
        view = gtk_entry_new();
        gtk_widget_set_size_request(view, 240, -1);
        gtk_widget_set_halign(view, GTK_ALIGN_START);
        field_state *s = g_new0(field_state, 1);
        s->field = field;
        s->revision = -1;
        s->preedit = g_strdup("");
        g_object_set_data_full(G_OBJECT(view), "axp-field", s, free_field);
        g_signal_connect(view, "changed", G_CALLBACK(on_field_changed), NULL);
        g_signal_connect(view, "activate", G_CALLBACK(on_field_enter), NULL);
        GtkEditable *inner = gtk_editable_get_delegate(GTK_EDITABLE(view));
        g_signal_connect(inner, "preedit-changed", G_CALLBACK(on_field_preedit), view);
        g_signal_connect(inner, "insert-text", G_CALLBACK(on_field_insert), NULL);
      }
      field_of(view)->token = *token;
      if (!show_field(view, text)) return AXP_UI_BAD_ARGUMENT;
      break;
    }
    default:
      return AXP_UI_UNSUPPORTED;
  }
  on->kinds[id] = kind;
  on->parents[id] = parent;
  on->views[id] = view;
  if (view) {
    /* The order of the panel's children is the order for the Tab key and screen readers. */
    uint32_t before = id - 1;
    while (before && !on->views[before]) --before;
    gtk_widget_insert_after(view, on->panel, on->views[before]);
  }
  gtk_widget_queue_resize(on->panel);
  return AXP_UI_OK;
}


static axp_ui_result set_text(void *ctx, uint32_t id, const char *text) {
  screen *on = ctx;
  GtkWidget *view = on->views[id];
  if (GTK_IS_SWITCH(view)) return show_switch(GTK_SWITCH(view), text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if (GTK_IS_SCALE(view)) return show_slider(view, text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if (field_of(view)) return show_field(view, text) ? AXP_UI_OK : AXP_UI_BAD_ARGUMENT;
  if (GTK_IS_BUTTON(view)) gtk_button_set_label(GTK_BUTTON(view), text);
  else if (GTK_IS_LABEL(view)) gtk_label_set_text(GTK_LABEL(view), text);
  else return AXP_UI_UNSUPPORTED;
  return AXP_UI_OK;
}

static int look_of(void *ctx, uint32_t id, axp_look *look) {
  const screen *on = ctx;
  GtkWidget *view = on->views[id];
  const uint32_t kind = on->kinds[id];
  if (!view || (kind != AXP_NODE_BUTTON && kind != AXP_NODE_SWITCH && kind != AXP_NODE_SLIDER)) return 0;
  look->kind = kind;
  if (look->kind == AXP_NODE_BUTTON) g_strlcpy(look->text, gtk_button_get_label(GTK_BUTTON(view)), sizeof look->text);
  if (look->kind == AXP_NODE_SLIDER) {
    look->min = slider_of(view)->guest.min;
    look->max = slider_of(view)->guest.max;
  }
  return 1;
}

static uint32_t focused_node(const screen *on) {
  GtkWidget *focus = gtk_window_get_focus(on->window);
  for (uint32_t id = 1; focus && id <= AXP_UI_MAX_NODES; ++id)
    if (on->views[id] == focus) return id;
  return 0;
}

static axp_ui_result remove_node(void *ctx, uint32_t id) {
  screen *on = ctx;
  axp_focus_removing(&on->lost, look_of, on, focused_node(on), id);
  GtkWidget *view = on->views[id];
  /* Otherwise GTK moves the focus to some other control. */
  if (view && view == gtk_window_get_focus(on->window)) gtk_window_set_focus(on->window, NULL);
  on->views[id] = NULL;
  on->kinds[id] = 0;
  if (field_of(view) && has_focus(view)) on->parked = view;
  else if (view) gtk_widget_unparent(view);
  gtk_widget_queue_resize(on->panel);
  return AXP_UI_OK;
}

static void committed(void *ctx, uint64_t revision) {
  screen *on = ctx;
  (void)revision;
  discard_parked(on);
  const uint32_t again = axp_focus_committed(&on->lost, look_of, on);
  if (again) gtk_widget_grab_focus(on->views[again]);
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id)
    if (field_of(on->views[id]) && field_of(on->views[id])->unsent) report_field(on->views[id]);
}

static void quarantined(void *ctx, axp_ui_result why) {
  screen *on = ctx;
  discard_parked(on);
  char message[64];
  snprintf(message, sizeof message, "This app stopped (error %d).", why);
  gtk_window_set_child(on->window, gtk_label_new(message));
  on->panel = NULL; /* gone, with every control */
  memset(on->views, 0, sizeof on->views);
}

static int smoke_press(void *ctx, uint32_t node) {
  const screen *on = ctx;
  if (node > AXP_UI_MAX_NODES || !on->views[node]) return 0;
  if (GTK_IS_SWITCH(on->views[node])) {
    /* The property change a pointer toggle ends in; it emits state-set. */
    GtkSwitch *view = GTK_SWITCH(on->views[node]);
    gtk_switch_set_active(view, !gtk_switch_get_active(view));
    return 1;
  }
  if (field_of(on->views[node])) {
    /* What the Enter key is bound to. */
    if (!has_focus(on->views[node])) return 0;
    g_signal_emit_by_name(gtk_editable_get_delegate(GTK_EDITABLE(on->views[node])), "activate");
    return 1;
  }
  if (!GTK_IS_BUTTON(on->views[node])) return 0;
  /* Emits the same signal a pointer click ends in. */
  g_signal_emit_by_name(on->views[node], "clicked");
  return 1;
}

static int smoke_pick(void *ctx, uint32_t node, int64_t value) {
  const screen *on = ctx;
  if (node > AXP_UI_MAX_NODES || !on->views[node] || !GTK_IS_SCALE(on->views[node])) return 0;
  /* The signal a keyboard or scroll wheel change ends in. */
  gboolean handled = FALSE;
  g_signal_emit_by_name(on->views[node], "change-value", GTK_SCROLL_JUMP,
                        (double)(value - slider_of(on->views[node])->guest.min), &handled);
  return handled;
}

/* Goes on typing like a user, without touching the focus or the cursor, through the
 * signals the keys are bound to. Text that isn't ASCII arrives as an input method's
 * unfinished word and stays that way until the next call, so a field that was rebuilt
 * in between must still be composing. */
static int smoke_type(void *ctx, uint32_t node, const char *wanted) {
  const screen *on = ctx;
  static int64_t typing_in;
  static int composing;
  if (node > AXP_UI_MAX_NODES || !field_of(on->views[node])) return 0;
  GtkWidget *view = on->views[node];
  field_state *s = field_of(view);
  GtkEditable *key = gtk_editable_get_delegate(GTK_EDITABLE(view));
  char *text = field_text(view);
  if (typing_in != s->field || !*text) {
    if (!has_focus(view)) gtk_entry_grab_focus_without_selecting(GTK_ENTRY(view));
    typing_in = s->field;
    composing = 0;
  }
  g_free(text);
  if (!has_focus(view) || composing != (*s->preedit != 0)) return 0;
  if (composing) {
    char *word = g_strdup(s->preedit);
    g_signal_emit_by_name(key, "preedit-changed", "");
    g_signal_emit_by_name(key, "insert-at-cursor", word);
    g_free(word);
  }
  const char *typed;
  for (int n = 0; n < 300 && !g_str_has_prefix(wanted, typed = gtk_editable_get_text(key)) && *typed; ++n)
    g_signal_emit_by_name(key, "backspace");
  for (const char *at = wanted + strlen(gtk_editable_get_text(key)); *at; at = g_utf8_next_char(at)) {
    char character[8] = "";
    g_utf8_strncpy(character, at, 1);
    g_signal_emit_by_name(key, (unsigned char)*at < 128 ? "insert-at-cursor" : "preedit-changed", character);
  }
  composing = *s->preedit != 0;
  text = field_text(view);
  const int same = strcmp(text, wanted) == 0;
  g_free(text);
  return same;
}

static int smoke_read(void *ctx, uint32_t node, char *out, size_t capacity) {
  const screen *on = ctx;
  if (node > AXP_UI_MAX_NODES || !on->views[node]) return 0;
  const char *text = NULL;
  if (field_of(on->views[node])) {
    char *typed = field_text(on->views[node]);
    const int fits = strlen(typed) < capacity;
    if (fits) strcpy(out, typed);
    g_free(typed);
    return fits;
  }
  if (GTK_IS_SCALE(on->views[node])) {
    GtkRange *range = GTK_RANGE(on->views[node]);
    const long long min = slider_of(on->views[node])->guest.min;
    const int n = snprintf(out, capacity, "%lld %lld %lld", min + (long long)(gtk_range_get_value(range) + 0.5), min,
                           min + (long long)gtk_adjustment_get_upper(gtk_range_get_adjustment(range)));
    return n > 0 && (size_t)n < capacity;
  }
  if (GTK_IS_SWITCH(on->views[node])) text = gtk_switch_get_active(GTK_SWITCH(on->views[node])) ? "1" : "0";
  else if (GTK_IS_BUTTON(on->views[node])) text = gtk_button_get_label(GTK_BUTTON(on->views[node]));
  else if (GTK_IS_LABEL(on->views[node])) text = gtk_label_get_text(GTK_LABEL(on->views[node]));
  if (!text || strlen(text) >= capacity) return 0;
  strcpy(out, text);
  return 1;
}

static int smoke_ready(void *ctx) {
  const screen *on = ctx;
  return on->panel && on->kinds[1] && gtk_widget_get_mapped(on->panel);
}

#ifndef AXP_APP_PROCESS
static gboolean smoke_tick(gpointer data) {
  static const axp_smoke_driver driver = {&g_screen, smoke_press, smoke_read, smoke_ready, smoke_pick, smoke_type};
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
#endif

/* An empty window, and the adapter that draws on it. */
static axp_adapter_v1 make_window(GtkApplication *application, screen *on, const char *title) {
  on->window = GTK_WINDOW(gtk_application_window_new(application));
  gtk_window_set_title(on->window, title);
  gtk_window_set_default_size(on->window, 480, 320);
  on->panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  g_object_set_data(G_OBJECT(on->panel), "axp-screen", on);
  gtk_widget_set_layout_manager(on->panel, gtk_custom_layout_new(NULL, measure_panel, allocate_panel));
  gtk_widget_set_margin_top(on->panel, 24);
  gtk_widget_set_margin_start(on->panel, 24);
  gtk_widget_set_margin_end(on->panel, 24);
  gtk_widget_set_margin_bottom(on->panel, 24);
  GtkWidget *scroll = gtk_scrolled_window_new(); /* a view can be longer than the window */
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), on->panel);
  gtk_window_set_child(on->window, scroll);
  return (axp_adapter_v1){
      sizeof(axp_adapter_v1), 0, on, is_ui, post_drain, create_node, set_text, remove_node, committed, quarantined,
  };
}

#ifdef AXP_APP_PROCESS
/* ---- an app that is an Atto process ---- */
static axp_atto_app *g_process;
static GtkApplication *g_application;
static GPtrArray *g_screens; /* the open ones */
static guint g_watches[2], g_blocked;
static axp_screen_smoke g_steps;
static int g_testing;
#define STOPPED 143 /* the exit code of a process that was asked to stop, see AttoAppHostV1.h */

static gboolean on_close_request(GtkWindow *window, gpointer on) {
  (void)window;
  if (g_process) axp_process_close_screen(axp_atto_app_process(g_process), on);
  return TRUE; /* close_screen has closed it */
}
static axp_ui_result open_screen(void *ctx, const char *name, const char *title, axp_adapter_v1 *adapter) {
  (void)ctx;
  screen *on = g_new0(screen, 1);
  on->name = g_strdup(name);
  *adapter = make_window(g_application, on, title);
  g_signal_connect(on->window, "close-request", G_CALLBACK(on_close_request), on);
  g_ptr_array_add(g_screens, on);
  return AXP_UI_OK;
}
static void opened(void *ctx, void *on, axp_app *app) {
  (void)ctx;
  ((screen *)on)->app = app;
  gtk_window_present(((screen *)on)->window);
}
static void focus_screen(void *ctx, void *on) {
  (void)ctx;
  gtk_window_present(((screen *)on)->window);
}
static void close_screen(void *ctx, void *closed) {
  (void)ctx;
  screen *on = closed;
  on->app = NULL;
  /* A widget that lives a little longer finds no screen. */
  if (on->panel) g_object_set_data(G_OBJECT(on->panel), "axp-screen", NULL);
  gtk_window_destroy(on->window);
  g_ptr_array_remove(g_screens, on);
  g_free(on->name);
  g_free(on);
}
static void log_line(void *ctx, const char *line, size_t len) {
  (void)ctx;
  fprintf(stderr, "%.*s\n", (int)MIN(len, (size_t)G_MAXINT), line);
}

static void remove_watch(guint *watch) {
  if (*watch) g_source_remove(*watch);
  *watch = 0;
}
/* `quitting`: the session or the user ends the app, and its process is stopped for that. */
static void end_process(int quitting) {
  if (!g_process) return;
  remove_watch(&g_watches[0]);
  remove_watch(&g_watches[1]);
  remove_watch(&g_blocked);
  int code = axp_atto_app_stop(g_process, 5000);
  g_process = NULL;
  if (quitting && code == STOPPED) code = 0;
  g_exit_code = code < 0 ? 1 : code;
  if (g_testing) {
    g_exit_code = axp_screen_smoke_ended(&g_steps, code) == AXP_SMOKE_PASS ? 0 : 1;
    char line[1024];
    axp_screen_smoke_report(&g_steps, "linux", line, sizeof line);
    puts(line);
    fflush(stdout);
  }
  if (code < 0) exit(1); /* its threads still run */
  g_application_quit(G_APPLICATION(g_application));
}

static gboolean on_process(int fd, GIOCondition condition, gpointer unused) {
  (void)fd;
  (void)condition;
  (void)unused;
  if (g_process && !axp_atto_app_run(g_process)) end_process(0);
  return G_SOURCE_CONTINUE;
}
static gboolean on_unblocked(int fd, GIOCondition condition, gpointer unused) {
  g_blocked = 0; /* end_process must not remove a source that removes itself */
  on_process(fd, condition, unused);
  return G_SOURCE_REMOVE;
}
/* The app reads more slowly than the user acts. */
static void events_waiting(void *ctx, axp_process *process) {
  (void)ctx;
  (void)process;
  const int fd = g_process ? axp_atto_app_blocked_input(g_process) : -1;
  if (fd >= 0 && !g_blocked) g_blocked = g_unix_fd_add(fd, G_IO_OUT | G_IO_ERR | G_IO_HUP, on_unblocked, NULL);
}

static void *smoke_screen(void *ctx, const char *name) {
  (void)ctx;
  for (guint i = 0; i < g_screens->len; ++i)
    if (strcmp(((screen *)g_screens->pdata[i])->name, name) == 0) return g_screens->pdata[i];
  return NULL;
}
static void smoke_close(void *ctx, void *on) {
  (void)ctx;
  gtk_window_close(((screen *)on)->window);
}
static gboolean smoke_step(gpointer unused) {
  (void)unused;
  static const axp_screen_driver driver = {
      {NULL, smoke_press, smoke_read, smoke_ready, smoke_pick, smoke_type}, NULL, smoke_screen, smoke_close,
  };
  if (!g_process) return G_SOURCE_REMOVE;
  if (axp_screen_smoke_tick(&g_steps, &driver) != AXP_SMOKE_FAIL) return G_SOURCE_CONTINUE;
  end_process(0);
  return G_SOURCE_REMOVE;
}

#ifndef AXP_APP_ID
#define AXP_APP_ID "org.attoxp.desktop"
#endif
/* Where the app keeps its data: AXP_DATA, or a new folder for a test, or the usual place. */
static char *data_folder(void) {
  const char *named = getenv("AXP_DATA");
  if (named) return g_strdup(named);
  if (getenv("AXP_SMOKE")) return g_dir_make_tmp("attoxp-test.XXXXXX", NULL);
  return g_build_filename(g_get_user_data_dir(), AXP_APP_ID, NULL);
}

static int start_process(GtkApplication *application) {
  g_application = application;
  g_screens = g_ptr_array_new();
  g_application_hold(G_APPLICATION(application)); /* the app decides when it ends */
  const axp_process_host_v1 host = {
      sizeof host, 0, NULL, open_screen, opened, focus_screen, close_screen, log_line, events_waiting,
  };
  char *folder = data_folder();
  const axp_ui_result started = axp_atto_app_start_with_data(&host, folder, &g_process);
  g_free(folder);
  if (started != AXP_UI_OK) return 0;
  const GIOCondition readable = G_IO_IN | G_IO_ERR | G_IO_HUP;
  g_watches[0] = g_unix_fd_add(axp_atto_app_output(g_process), readable, on_process, NULL);
  g_watches[1] = g_unix_fd_add(axp_atto_app_errors(g_process), readable, on_process, NULL);
  g_testing = getenv("AXP_SMOKE") != NULL;
  if (g_testing) {
    axp_screen_smoke_begin(&g_steps, axp_screen_smoke_linked());
    g_timeout_add(20, smoke_step, NULL);
  }
  return 1;
}

static void activate(GtkApplication *application, gpointer unused) {
  (void)unused;
  if (g_application) { /* the user opened the app again */
    for (guint i = 0; i < g_screens->len; ++i) gtk_window_present(((screen *)g_screens->pdata[i])->window);
    return;
  }
  g_ui_thread = pthread_self();
  if (start_process(application)) return;
  g_exit_code = 1;
  g_application_quit(G_APPLICATION(application));
}
#else
static void activate(GtkApplication *application, gpointer unused) {
  (void)unused;
  g_ui_thread = pthread_self();
  const axp_adapter_v1 adapter = make_window(application, &g_screen, "AttoXP");
  const axp_ui_result created = axp_app_create(axp_guest_linked(), &adapter, &g_app);
  axp_ui_result started = created;
  if (created == AXP_UI_OK) {
    g_screen.app = g_app;
    started = axp_drain_bind(&g_epoch, (uintptr_t)g_app)
                  ? axp_app_start(g_app) : AXP_UI_BAD_ARGUMENT;
    if (started != AXP_UI_OK) {
      axp_app *retiring = g_app;
      g_app = g_screen.app = NULL;
      axp_drain_retire(&g_epoch, (uintptr_t)retiring);
      axp_app_close(retiring);
      axp_app_destroy(retiring);
    }
  }
  gtk_window_present(g_screen.window);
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
#endif

int main(int argc, char **argv) {
#ifdef AXP_APP_PROCESS
  /* A second start only shows the windows of the first one, unless it has data of its own. */
  const gboolean alone = getenv("AXP_DATA") || getenv("AXP_SMOKE");
  GtkApplication *application =
      gtk_application_new(AXP_APP_ID, alone ? G_APPLICATION_NON_UNIQUE : G_APPLICATION_DEFAULT_FLAGS);
#else
  GtkApplication *application = gtk_application_new("org.attoxp.desktop", G_APPLICATION_NON_UNIQUE);
#endif
  g_signal_connect(application, "activate", G_CALLBACK(activate), NULL);
  const int status = g_application_run(G_APPLICATION(application), argc, argv);
#ifdef AXP_APP_PROCESS
  end_process(1); /* if the session ended first */
#endif
  if (g_app) {
    axp_app *retiring = g_app;
    g_app = g_screen.app = NULL;
    axp_drain_retire(&g_epoch, (uintptr_t)retiring);
    axp_app_close(retiring);
    axp_app_destroy(retiring);
  }
  g_object_unref(application);
  return status != 0 ? status : g_exit_code;
}
