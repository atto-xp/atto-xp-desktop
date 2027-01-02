#ifndef ATTOXP_RULES_H
#define ATTOXP_RULES_H
/* The rules compiled from the Atto files in rules/, for native/attoxp_app.c. Included as
 * source, so that no build has to compile another file.
 *
 * Arithmetic in Atto is checked. A failed check calls atto_panic, which must not
 * return and normally ends the process. Here it only ends the rule: the caller
 * gets false. The handler is private to this file, so an app that brings its own
 * atto_panic does not clash with it. */
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

static _Noreturn void axp_rule_panic(int32_t code);
#define atto_panic axp_rule_panic
#include "atto/slider_rule.c"
#undef atto_panic

/* Each thread runs its own rules. NULL when no rule that can fail is running. */
static _Thread_local jmp_buf *axp_rule_exit;

static _Noreturn void axp_rule_panic(int32_t code) {
  (void)code;
  if (!axp_rule_exit) abort();
  longjmp(*axp_rule_exit, 1);
}

/* The action that a slider sends for `value`. False if it does not fit in 64
 * bits; *result is then unchanged. */
static bool axp_rule_slider_action(int64_t action, int64_t value, int64_t min, int64_t *result) {
  jmp_buf here;
  axp_rule_exit = &here;
  if (setjmp(here) != 0) {
    axp_rule_exit = NULL;
    return false;
  }
  *result = atto_attoxp_slider_rule_picked_action(action, value, min);
  axp_rule_exit = NULL;
  return true;
}
#endif
