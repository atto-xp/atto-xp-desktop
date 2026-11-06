#!/usr/bin/env bash
# Production-source mutation witnesses: parse/compile failure is NOT evidence.
set -euo pipefail
root="$(pwd -P)"
test -f "$root/native/desktop_preflight.c"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/native"
cp -R "$root/include" "$tmp/include"
src="$root/native/desktop_preflight.c"
orig_sha="$(sha256sum "$src" | cut -d' ' -f1)"
mkdir -p "$root/evidence/formal"
{
  printf 'source_head=%s\n' "$(git -C "$root" rev-parse HEAD)"
  printf 'source_tree=%s\n' "$(git -C "$root" rev-parse HEAD^{tree})"
  printf 'native_sha256=%s\n' "$orig_sha"
  cc --version | head -n1
} > "$root/evidence/formal/preflight-mutants.txt"
# First, compile and run the original. Any missing toolchain is fatal.
cc -std=c11 -O1 -Wall -Wextra -Werror -pedantic -UNDEBUG \
  "$src" "$root/tests/formal_preflight_refinement_test.c" -o "$tmp/baseline"
"$tmp/baseline" > "$root/evidence/formal/baseline.log"
grep -Fq 'DESKTOP_HOST_REFINEMENT_PASS' "$root/evidence/formal/baseline.log"
mutant() {
  local name="$1" old="$2" new="$3"
  ORIGINAL="$src" DEST="$tmp/native/desktop_preflight.c" OLD="$old" NEW="$new" \
    python3 - <<'PY'
import os
s=open(os.environ["ORIGINAL"],encoding="utf-8").read()
old=os.environ["OLD"]
if s.count(old)!=2:
    raise SystemExit("Expected two trusted native checks, got "+str(s.count(old)))
# Mutate only the first (preflight) occurrence. The close path stays original.
open(os.environ["DEST"],"w",encoding="utf-8").write(s.replace(old,os.environ["NEW"],1))
PY
  cc -std=c11 -O1 -Wall -Wextra -Werror -pedantic -UNDEBUG \
    "$tmp/native/desktop_preflight.c" "$root/tests/formal_preflight_refinement_test.c" \
    -o "$tmp/$name" > "$tmp/$name.compile.log" 2>&1 || {
      echo "Compilation error is not an acceptable $name witness" >&2
      cat "$tmp/$name.compile.log" >&2
      return 1
    }
  if "$tmp/$name" > "$root/evidence/formal/$name.log" 2>&1; then
    echo "ESCAPED_MUTANT $name" >&2
    return 1
  fi
  grep -Fq 'REFINEMENT_MISMATCH' "$root/evidence/formal/$name.log" || {
    echo "No executed refinement counterexample for $name" >&2
    return 1
  }
  printf '%s_sha256=%s\n' "$name" "$(sha256sum "$tmp/native/desktop_preflight.c" | cut -d' ' -f1)" \
    >> "$root/evidence/formal/preflight-mutants.txt"
  echo "KILLED $name"
}
mutant wrong_thread_bypass \
  'if (!r->on_platform_ui_thread) return AXP_D_WRONG_THREAD;' \
  'if (0 && !r->on_platform_ui_thread) return AXP_D_WRONG_THREAD;'
mutant actor_grant_bypass \
  'if (!r->actor_capability_valid) return AXP_D_DENIED;' \
  'if (0 && !r->actor_capability_valid) return AXP_D_DENIED;'
test "$(sha256sum "$src" | cut -d' ' -f1)" = "$orig_sha"
printf 'evidence=HOST_NATIVE_FINITE_REFINEMENT\natto_guest=NOT_EXECUTED\n' \
  >> "$root/evidence/formal/preflight-mutants.txt"
