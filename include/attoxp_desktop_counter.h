#ifndef ATTOXP_DESKTOP_COUNTER_H
#define ATTOXP_DESKTOP_COUNTER_H
#include "attoxp_desktop_preflight.h"
#include <pthread.h>
typedef struct {
  axp_desktop_window window;
  pthread_t ui_thread;
  int64_t count;
  uint64_t last_request;
  int capability_enabled; /* trusted host grant; default is deny */
} axp_desktop_counter;
axp_desktop_status axp_desktop_counter_set_capability(axp_desktop_counter *state,
                                                      int enabled);
axp_desktop_status axp_desktop_counter_init(axp_desktop_counter *state,
                                             axp_desktop_window owner);
axp_desktop_status axp_desktop_counter_apply(axp_desktop_counter *state,
                                              const axp_desktop_request *request,
                                              uint64_t request_id,
                                              int64_t delta, int64_t *out);
#endif
