/* A button, switch or slider that is created again is a new control, so it would lose the
 * focus whenever pressing it changes the layout. The runtime doesn't say which new control
 * replaces it, and a wrong guess would make the next key press something else. So the focus
 * only comes back if there are as many controls that look the same as before, and only to a
 * control that the same commit created.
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

/* Fills in a zeroed look. Returns 0 if the node isn't a button, switch or slider. */
typedef int (*axp_look_of)(uint32_t id, axp_look *look);

typedef struct axp_lost_focus {
  uint32_t from;         /* the lowest node that went in this commit, or 0. All from there on are new */
  int gone;              /* the control with the focus went */
  uint32_t id;           /* had the focus; 0 if none of these controls did */
  uint32_t index, count; /* the index-th of `count` controls that look the same */
  axp_look look;
} axp_lost_focus;

static inline int axp_looks_lost(const axp_lost_focus *lost, axp_look_of look_of, uint32_t id) {
  axp_look look = {0};
  return look_of(id, &look) && look.kind == lost->look.kind && look.min == lost->look.min &&
         look.max == lost->look.max && strcmp(look.text, lost->look.text) == 0;
}

/* Before node `id` goes. `focused` is the node with the focus, or 0. */
static inline void axp_focus_removing(axp_lost_focus *lost, axp_look_of look_of, uint32_t focused, uint32_t id) {
  if (!lost->from) {
    lost->from = id;
    if (focused && look_of(focused, &lost->look)) lost->id = focused;
    for (uint32_t n = 1; lost->id && n <= AXP_UI_MAX_NODES; ++n) {
      if (!axp_looks_lost(lost, look_of, n)) continue;
      if (n == lost->id) lost->index = lost->count;
      ++lost->count;
    }
  }
  if (id < lost->from) lost->from = id;
  if (id == lost->id) lost->gone = 1;
}

/* At the end of a commit. Returns the node that gets the focus, or 0 to leave it. */
static inline uint32_t axp_focus_committed(axp_lost_focus *lost, axp_look_of look_of) {
  uint32_t found = 0, count = 0;
  for (uint32_t n = 1; lost->gone && n <= AXP_UI_MAX_NODES; ++n)
    if (axp_looks_lost(lost, look_of, n) && count++ == lost->index) found = n;
  if (count != lost->count || found < lost->from) found = 0;
  memset(lost, 0, sizeof *lost);
  return found;
}
#endif
