#include "../include/attoxp_desktop_counter.h"
#include <limits.h>
axp_desktop_status axp_desktop_counter_init(axp_desktop_counter *state,
                                             axp_desktop_window owner) {
  if(!state || !owner.app || !owner.window || !owner.actor ||
     !owner.generation || !owner.alive || owner.revision!=0)
    return AXP_D_INVALID;
  *state=(axp_desktop_counter){0};
  state->window=owner;
  state->ui_thread=pthread_self();
  state->capability_enabled=0; /* a guest assertion can never grant capability */
  return AXP_D_PREFLIGHT_ONLY;
}
/* Trusted adapter-only capability update: never bind this to guest data. */
axp_desktop_status axp_desktop_counter_set_capability(axp_desktop_counter *state,
                                                      int enabled) {
  if(!state || (enabled!=0 && enabled!=1)) return AXP_D_INVALID;
  if(!pthread_equal(state->ui_thread,pthread_self())) return AXP_D_WRONG_THREAD;
  if(!state->window.alive) return AXP_D_STALE;
  state->capability_enabled=enabled;
  return AXP_D_PREFLIGHT_ONLY;
}
axp_desktop_status axp_desktop_counter_apply(axp_desktop_counter *state,
                                              const axp_desktop_request *request,
                                              uint64_t request_id,
                                              int64_t delta, int64_t *out) {
  if(!state || !request || !out) return AXP_D_INVALID;
  axp_desktop_request trusted=*request;
  /* Never trust caller-provided UI-thread assertion. */
  trusted.on_platform_ui_thread=pthread_equal(state->ui_thread,pthread_self());
  trusted.actor_capability_valid =
    state->capability_enabled && request->actor_capability_valid;
  const axp_desktop_status s=axp_desktop_preflight(&state->window,&trusted);
  if(s!=AXP_D_PREFLIGHT_ONLY) return s;
  if(!request_id || request_id<=state->last_request ||
     state->window.revision==UINT64_MAX) return AXP_D_REVISION;
  if(trusted.operation_count!=1 || trusted.payload_bytes!=5 ||
     delta < -1000000LL || delta > 1000000LL) return AXP_D_QUOTA;
  const int64_t next=state->count+delta;
  if(next < -1000000LL || next > 1000000LL) return AXP_D_QUOTA;
  state->count=next;
  state->window.revision++;
  state->last_request=request_id;
  *out=next;
  return AXP_D_PREFLIGHT_ONLY; /* committed to headless host state only */
}
