#!/usr/bin/env bash
# Runs linux_test.c with the Japanese input method Mozc, on a virtual display and a
# session bus of its own. Don't run it as root: Mozc refuses that. Needs: clang
# libgtk-4-dev xvfb xauth dbus ibus ibus-gtk4 ibus-mozc xdotool
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd -P)"
if [ "${1:-}" != inside ]; then
  out="${AXP_OUT:-$root/.build/real-keyboard}"
  mkdir -p "$out"
  AXP_APP_NAME=press AXP_ADAPTER="$root/tests/real_keyboard/linux_test.c" AXP_ACTION=build AXP_OUT="$out" \
    bash "$root/scripts/build-unix.sh"
  # Settings and words learned go to a folder of their own, not to the user's.
  home="$(mktemp -d)"
  trap 'rm -rf "$home"' EXIT
  mkdir -p "$home/.config" "$home/run"
  chmod 700 "$home/run"
  # IBus 1.5.29 loses the message that a word is over in its default mode for GTK 4, so
  # every GTK 4 app shows the word twice after Enter. Mode 2 doesn't.
  env -u WAYLAND_DISPLAY HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_CACHE_HOME="$home/.cache" \
    XDG_RUNTIME_DIR="$home/run" LANG=C.UTF-8 GDK_BACKEND=x11 GSK_RENDERER=cairo GTK_IM_MODULE=ibus \
    IBUS_ENABLE_SYNC_MODE="${IBUS_ENABLE_SYNC_MODE:-2}" \
    timeout 240 xvfb-run -a dbus-run-session -- bash "$0" inside "$out/press"
  exit
fi

ibus-daemon --daemonize --replace --xim --panel disable --config disable
for _ in $(seq 100); do
  if [ "$(ibus engine 2>/dev/null)" = mozc-jp ]; then break; fi
  ibus engine mozc-jp >/dev/null 2>&1 || true
  sleep 0.2
done
echo "input method: $(ibus engine)"
"$2"
