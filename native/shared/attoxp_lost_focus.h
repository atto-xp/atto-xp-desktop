/* A button, switch or slider that is created again is a new control, so it would lose the
 * focus whenever pressing it changes the layout. The runtime doesn't say which new control
 * replaces it, and a wrong guess would make the next key press something else. So the focus
 * only comes back if the commit creates as many controls that look the same as it removes.
 * A commit removes the last nodes, from one of them on, and creates new ones from there.
 * Fields are not handled here: the adapters keep the control of a focused field. */
#ifndef ATTOXP_LOST_FOCUS_H
#define ATTOXP_LOST_FOCUS_H
#include <stdint.h>
#include <string.h>
#include "attoxp_wire_v1.h"

typedef struct axp_look {
  uint32_t kind;
  int64_t min, max;                     /* of a slider, otherwise 0 */
  char text[AXP_UI_MAX_TEXT_BYTES + 1u]; /* of a button, otherwise empty */
} axp_look;

/* Fills in a zeroed look. Returns 0 if the node isn't a button, switch or slider. `ctx` is
 * the adapter's own, for adapters with more than one window. */
typedef int (*axp_look_of)(void *ctx, uint32_t id, axp_look *look);

typedef struct axp_lost_focus {
  uint32_t from;         /* the lowest node that went in this commit, or 0 */
  uint32_t id;           /* had the focus; 0 if none of these controls did */
  uint32_t index, count; /* the index-th of `count` removed controls that look the same */
  axp_look look;
} axp_lost_focus;

static inline int axp_looks_lost(const axp_lost_focus *lost, axp_look_of look_of, void *ctx, uint32_t id) {
  axp_look look = {0};
  return look_of(ctx, id, &look) && look.kind == lost->look.kind && look.min == lost->look.min &&
         look.max == lost->look.max && strcmp(look.text, lost->look.text) == 0;
}

/* Before node `id` goes. `focused` is the node with the focus, or 0. */
static inline void axp_focus_removing(axp_lost_focus *lost, axp_look_of look_of, void *ctx, uint32_t focused, uint32_t id) {
  if (!lost->from) {
    lost->from = id;
    if (focused && look_of(ctx, focused, &lost->look)) lost->id = focused;
  }
  if (id < lost->from) lost->from = id;
  if (!lost->id || !axp_looks_lost(lost, look_of, ctx, id)) return;
  ++lost->count;
  if (id < lost->id) ++lost->index;
}

/* At the end of a commit. Returns the node that gets the focus, or 0 to leave it. */
static inline uint32_t axp_focus_committed(axp_lost_focus *lost, axp_look_of look_of, void *ctx) {
  uint32_t found = 0, count = 0;
  const int gone = lost->id && lost->id >= lost->from;
  for (uint32_t n = lost->from; gone && n <= AXP_UI_MAX_NODES; ++n)
    if (axp_looks_lost(lost, look_of, ctx, n) && count++ == lost->index) found = n;
  if (count != lost->count) found = 0;
  memset(lost, 0, sizeof *lost);
  return found;
}
#endif
