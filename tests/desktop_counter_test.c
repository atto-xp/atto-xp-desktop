#include "../include/attoxp_desktop_counter.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
typedef struct {
  axp_desktop_counter *state;
  axp_desktop_request *request;
  axp_desktop_status outcome;
} worker_args;
static void *wrong_thread(void *p){
  worker_args *a=(worker_args *)p;int64_t result=0;
  a->outcome=axp_desktop_counter_apply(a->state,a->request,2,1,&result);
  return 0;
}
int main(void) {
 axp_desktop_counter counter;
 axp_desktop_window owner={1,2,3,4,0,1};
 assert(axp_desktop_counter_init(&counter,owner)==AXP_D_PREFLIGHT_ONLY);
 axp_desktop_request q={1,2,3,4,0,5,1,0,1};
 int64_t out=0;
 /* A caller's "true" flag cannot grant a native OS/runtime capability. */
 q.actor_capability_valid=1;
 assert(axp_desktop_counter_apply(&counter,&q,1,42,&out)==AXP_D_DENIED);
 assert(axp_desktop_counter_set_capability(&counter,1)==AXP_D_PREFLIGHT_ONLY);
 assert(axp_desktop_counter_apply(&counter,&q,1,42,&out)==AXP_D_PREFLIGHT_ONLY);
 assert(out==42 && counter.window.revision==1);
 assert(axp_desktop_counter_apply(&counter,&q,1,1,&out)==AXP_D_REVISION);
 q.expected_revision=1;
 q.actor=8;
 assert(axp_desktop_counter_apply(&counter,&q,2,1,&out)==AXP_D_OWNER);
 q.actor=3;q.actor_capability_valid=0;
 assert(axp_desktop_counter_apply(&counter,&q,2,1,&out)==AXP_D_DENIED);
 q.actor_capability_valid=1;
 assert(axp_desktop_counter_set_capability(&counter,0)==AXP_D_PREFLIGHT_ONLY);
 assert(axp_desktop_counter_apply(&counter,&q,2,1,&out)==AXP_D_DENIED);
 assert(axp_desktop_counter_set_capability(&counter,1)==AXP_D_PREFLIGHT_ONLY);
 assert(axp_desktop_counter_apply(&counter,&q,2,1000000,&out)==AXP_D_QUOTA);
 assert(out==42 && counter.window.revision==1);
 worker_args args={&counter,&q,AXP_D_PREFLIGHT_ONLY};
 pthread_t thread;
 assert(pthread_create(&thread,0,wrong_thread,&args)==0);
 assert(pthread_join(thread,0)==0);
 assert(args.outcome==AXP_D_WRONG_THREAD);
 assert(axp_desktop_counter_apply(&counter,&q,2,0,&out)==AXP_D_PREFLIGHT_ONLY);
 assert(out==42 && counter.window.revision==2);
 q.expected_revision=2;
 q.on_platform_ui_thread=1;
 assert(axp_desktop_close(&counter.window,&q)==AXP_D_PREFLIGHT_ONLY);
 assert(axp_desktop_counter_set_capability(&counter,1)==AXP_D_STALE);
 q.expected_revision=2;
 assert(axp_desktop_counter_apply(&counter,&q,3,1,&out)==AXP_D_STALE);
 puts("desktop native headless counter: 42");
 return 0;
}
