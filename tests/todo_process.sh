#!/usr/bin/env bash
# The to-do app on real widgets: it keeps its list from one start to the next and when the user
# quits, and it never writes over a file that it can't read, or over the list of another copy.
# Needs AXP_ATTO_INCLUDE and AXP_ATTO_APP, see README.md.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd -P)"
data="$(mktemp -d)"
copy=
trap '[ -z "$copy" ] || kill -9 "$copy" 2>/dev/null || true; rm -rf "$data"' EXIT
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

# While a copy is open, another one says that it can't save, and changes nothing. The copy
# removes what a kill has left of a save, which also shows here that it has the folder.
list='to-dos 1\n0\tOf the first copy\n'
leftover="$AXP_DATA/.atto-t-0123456789abcdef0123456789abcdef"
printf "$list" > "$AXP_DATA/todos.txt"
touch "$leftover"
AXP_ACTION=build AXP_OUT="$root/.build/copy" bash "$root/scripts/build-unix.sh"
binary="$root/.build/copy/todo"
if [ "$(uname)" = Darwin ]; then binary="$root/.build/copy/todo.app/Contents/MacOS/todo"; fi
"$binary" &
copy=$!
gone() { # gone FILE: waits until it is
  for _ in $(seq 200); do [ -e "$1" ] || return 0; sleep 0.1; done
  echo "$1 is still there" >&2
  exit 1
}
gone "$leftover"
smoke 4
file_is "$list"
kill -0 "$copy" # the first one still runs
kill -9 "$copy"
wait "$copy" || true
copy=

# Without a folder for its data, the app starts and says the same.
AXP_DATA="$AXP_DATA/todos.txt/below" smoke 4
file_is "$list"

# On Linux, opening the app again only shows the window that is open. macOS does so by itself.
if [ "$(uname)" = Linux ]; then
  touch "$leftover"
  mkdir "$data/home"
  ln -s "$AXP_DATA" "$data/home/org.attoxp.todo"
  env -u AXP_DATA XDG_DATA_HOME="$data/home" dbus-run-session -- bash -euo pipefail -c '
    "$1" & first=$!
    trap "kill -9 $first" EXIT
    for _ in $(seq 200); do [ -e "$2" ] || break; sleep 0.1; done
    [ ! -e "$2" ] || { echo "the first one did not start" >&2; exit 1; }
    timeout 20 "$1" # it ends at once
    kill -0 "$first"' - "$binary" "$leftover"
  file_is "$list"
fi
echo 'TODO_PROCESS_TEST PASS'
