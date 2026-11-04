#include "../include/attoxp_desktop_counter.h"
#include <stdint.h>

/* Standalone C ABI helper for separately authored LLVM IR. Headless state. */
int axp_desktop_counter_42_v1(void) {
  const axp_desktop_window owner = {1,2,3,4,0,1};
  axp_desktop_counter state;
  if(axp_desktop_counter_init(&state,owner)!=AXP_D_PREFLIGHT_ONLY) return 125;
  if(axp_desktop_counter_set_capability(&state,1)!=AXP_D_PREFLIGHT_ONLY)
    return 125;
  const axp_desktop_request req={1,2,3,4,0,5,1,0,1};
  int64_t result=-1;
  if(axp_desktop_counter_apply(&state,&req,1,42,&result)!=AXP_D_PREFLIGHT_ONLY ||
     result!=42 || state.window.revision!=1) return 125;
  axp_desktop_request close_req = req;
  close_req.expected_revision = state.window.revision;
  close_req.on_platform_ui_thread = 1;
  if(axp_desktop_close(&state.window,&close_req)!=AXP_D_PREFLIGHT_ONLY)
    return 125;
  return 42;
}
