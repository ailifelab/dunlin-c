#!/bin/sh
set -eu
build=${1:?Linux SDK/dependency directory}
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(dirname "$(dirname "$(dirname "$here")")")
linux=$root/dunlin-copilot/linux
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
cc -D_GNU_SOURCE -std=c11 -O1 -g -ffunction-sections -Wall -Wextra -Wno-unused-function \
  -I"$root/include" -I"$linux" -I"$build/deps/include" $(pkg-config --cflags gtk+-3.0 libsecret-1) \
  "$here/dialog_owner.c" "$linux/ui.c" "$linux/appearance.c" "$linux/settings.c" \
  "$linux/provider_models.c" "$linux/deepseek.c" "$linux/native_vault.c" "$linux/mcp.c" \
  "$linux/web_search_settings.c" -L"$build/lib" -l:libdunlin-desktop.so.1 \
  -Wl,--gc-sections -Wl,-rpath,"$build/lib" $(pkg-config --libs gtk+-3.0 libsecret-1) -o "$out/dialog-owner"
"$out/dialog-owner"
