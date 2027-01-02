#!/usr/bin/env bash
# Builds a native desktop app on macOS or Linux. `axp` sets these; the defaults
# build a vendored example. AXP_ACTION: build, run or smoke.
#
# An app that is an Atto process comes as the libatto-app.a that scripts/build-atto-app.sh
# makes: name it in AXP_ATTO_APP, and the folder of AttoAppHostV1.h in AXP_ATTO_INCLUDE.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd -P)"
vendor="$root/vendor/attoxp"
app="${AXP_APP_NAME:-counter}"
guest="${AXP_GUEST_LL:-$vendor/atto-xp-examples/guest/$app.ll}"
smoke_c="${AXP_SMOKE_C:-$vendor/atto-xp-examples/apps/$app/smoke.c}"
action="${AXP_ACTION:-build}"
atto_app="${AXP_ATTO_APP:-}"
# Strict consumer mode refuses implicit vendored IR and verifies exact bytes.
bash "$root/scripts/verify-pinned-guest.sh"
case "$(uname -s)" in
  Darwin) platform=macos ;;
  Linux) platform=linux ;;
  *) echo "unsupported host: $(uname -s)" >&2; exit 64 ;;
esac
out="${AXP_OUT:-$root/.build/$platform/$app}"
mkdir -p "$out"

cc="${CC:-clang}"
flags=(-std=c11 -O2 -g -Wall -Wextra -Werror -pedantic
  "-I$vendor/atto-xp-abi/include" "-I$vendor/atto-xp-runtime/include")
sources=(
  "$vendor/atto-xp-abi/native/attoxp_wire.c"
  "$vendor/atto-xp-runtime/native/attoxp_app.c"
  "$vendor/atto-xp-runtime/native/attoxp_handle_table.c"
  "$vendor/atto-xp-runtime/native/attoxp_smoke.c"
  "$smoke_c"
)
if [ -n "$atto_app" ]; then
  flags+=("-I${AXP_ATTO_INCLUDE:?names the folder of AttoAppHostV1.h}")
  for name in process screen_smoke atto_app; do sources+=("$vendor/atto-xp-runtime/native/attoxp_$name.c"); done
else
  sources+=("$vendor/atto-xp-abi/native/attoxp_guest_glue.c")
fi
objects=()
for source in "${sources[@]}"; do
  object="$out/$(basename "$source").o"
  "$cc" "${flags[@]}" -c "$source" -o "$object"
  objects+=("$object")
done
adapter_flags=()
if [ -n "$atto_app" ]; then
  adapter_flags=(-DAXP_APP_PROCESS "-DAXP_APP_ID=\"org.attoxp.$app\"")
  if [ "$platform" = macos ]; then objects+=("$atto_app" -lc++); else objects+=("$atto_app" -lstdc++ -lm); fi
else
  clang -O2 -Wno-override-module -x ir "$guest" -c -o "$out/guest.o"
  objects+=("$out/guest.o")
fi

if [ "$platform" = macos ]; then
  bundle="$out/$app.app"
  mkdir -p "$bundle/Contents/MacOS"
  binary="$bundle/Contents/MacOS/$app"
  clang -fobjc-arc -O2 -g -Wall -Wextra -Werror ${adapter_flags[@]+"${adapter_flags[@]}"} \
    "-I$vendor/atto-xp-abi/include" "-I$vendor/atto-xp-runtime/include" \
    "${AXP_ADAPTER:-$root/native/macos/attoxp_appkit.m}" "${objects[@]}" -framework Cocoa -o "$binary"
  cat > "$bundle/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleExecutable</key><string>$app</string>
  <key>CFBundleIdentifier</key><string>org.attoxp.$app</string>
  <key>CFBundleName</key><string>$app</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>NSHighResolutionCapable</key><true/>
</dict></plist>
PLIST
else
  binary="$out/$app"
  gtk_flags=()
  read -r -a gtk_flags <<< "$(pkg-config --cflags gtk4)"
  gtk_libs=()
  read -r -a gtk_libs <<< "$(pkg-config --libs gtk4)"
  "$cc" -std=gnu11 -O2 -g -Wall -Wextra ${adapter_flags[@]+"${adapter_flags[@]}"} "${gtk_flags[@]}" \
    "-I$vendor/atto-xp-abi/include" "-I$vendor/atto-xp-runtime/include" \
    "${AXP_ADAPTER:-$root/native/linux/attoxp_gtk.c}" "${objects[@]}" "${gtk_libs[@]}" -pthread -o "$binary"
fi

# Detect guest IR replacement between source admission and platform linking.
bash "$root/scripts/verify-pinned-guest.sh"

case "$action" in
  build) echo "built $binary" ;;
  run) exec "$binary" ;;
  smoke) AXP_SMOKE="${AXP_SMOKE:-1}" "$binary" ;; # the app's smoke.c may have more tests, 2 and so on
  *) echo "unknown AXP_ACTION: $action" >&2; exit 64 ;;
esac
