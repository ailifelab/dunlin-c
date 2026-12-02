#!/bin/sh
# Assemble a new tree outside the app. Publish complete directories on their own volumes.
set -eu
if [ "$#" -ne 3 ]; then
    printf '%s\n' 'Usage: stage-macos-dsh-assets.sh CORE_BUILD PRODUCT_DIR RESOURCE_DIR' >&2
    exit 2
fi
cd "$(dirname "$0")/.."
root=$(pwd -P)
core=$(cd "$1" && pwd -P)
product=$(cd "$2" && pwd -P)
resources=$(cd "$3" && pwd -P)
case "$core" in "$root/build/"*) ;; *) exit 2;; esac
case "$resources" in "$product/"*) ;; *) exit 2;; esac

cache_stage=
product_stage=
cleanup() {
    if [ -n "$product_stage" ]; then rm -rf "$product_stage"; fi
    if [ -n "$cache_stage" ]; then rm -rf "$cache_stage"; fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
cache_stage=$(mktemp -d "$core/.dunlin-extension-assets.XXXXXXXX")
product_stage=$(mktemp -d "$product/.dunlin-extension-assets.XXXXXXXX")
manifest="$cache_stage/manifest"
xcrun --sdk macosx clang -std=c11 -D_DARWIN_C_SOURCE -O2 -Wall -Wextra -Werror \
    -framework CoreFoundation scripts/macos-dsh-asset-manifest.c -lsqlite3 -o "$manifest"
python3 -B scripts/prepare-dsh-assets.py "$cache_stage/extension-assets" --macos-manifest-tool "$manifest"
cp -R "$cache_stage/extension-assets" "$product_stage/ExtensionAssets"
"$manifest" publish "$cache_stage/extension-assets" "$core/extension-assets"
"$manifest" publish "$product_stage/ExtensionAssets" "$resources/ExtensionAssets"
# Clear the scratch path used by earlier builds after the new resources are installed.
rm -rf "$resources/ExtensionAssets.next"
