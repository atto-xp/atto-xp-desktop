#!/usr/bin/env bash
# Makes libatto-app.a, an app's Atto process as a library.
# Usage: build-atto-app.sh APP.ll ATTO_LLVM_CHECKOUT OUTPUT_FOLDER
set -euo pipefail
[ "$#" = 3 ] || { echo "usage: $0 APP.ll ATTO_LLVM_CHECKOUT OUTPUT_FOLDER" >&2; exit 2; }
mkdir -p "$3"
clang="${CLANG:-clang}"
# The IR names the computer it was made on; clang uses this one's target instead.
grep -v '^target ' "$1" > "$3/app.ll"
"$clang" -Wno-override-module -O2 -fPIC -c "$3/app.ll" -o "$3/app.o"
ATTO_APP_HOST=1 CLANG="$clang" CXX="${CXX:-$clang++}" bash "$2/scripts/build-native-source-cli.sh" "$3/app.o" "$3"
