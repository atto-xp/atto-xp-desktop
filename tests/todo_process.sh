#!/usr/bin/env bash
# The to-do app on real widgets: it keeps its list from one start to the next and when the user
# quits, and it never writes over a file that it can't read.
# Needs AXP_ATTO_INCLUDE and AXP_ATTO_APP, see README.md.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd -P)"
data="$(mktemp -d)"
trap 'rm -rf "$data"' EXIT
export AXP_APP_NAME=todo AXP_DATA="$data/list"
if [ "$(uname)" = Darwin ]; then quit=appkit_quit_test.m; else quit=gtk_quit_test.c; fi
file_is() {
  printf "$1" | cmp - "$AXP_DATA/todos.txt" || { echo "todos.txt is wrong:" >&2; cat "$AXP_DATA/todos.txt" >&2; exit 1; }
}
smoke() { AXP_SMOKE="$1" AXP_ACTION=smoke bash "$root/scripts/build-unix.sh"; }

smoke 1
unset AXP_SCREENSHOT # only of the first start
smoke 2
smoke 3
file_is 'to-dos 1\n1\tMilk 牛\n0\tEggs\n'
AXP_ACTION=run AXP_OUT="$root/.build/quit" AXP_ADAPTER="$root/tests/$quit" bash "$root/scripts/build-unix.sh"
file_is 'to-dos 1\n1\tMilk 牛\n0\tEggs\n0\tLast second\n'
echo 'not a list' > "$AXP_DATA/todos.txt"
smoke 4
file_is 'not a list\n'
echo 'TODO_PROCESS_TEST PASS'
