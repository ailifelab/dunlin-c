#!/bin/bash
set -euo pipefail
umask 077
BASE="$PWD"
D="$BASE/tests/q23-chat"
R="$BASE/reports/q23/chat"
APP="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app"
BIN="$APP/Contents/MacOS"
CLI="$BIN/dunlin"
LIB="$BASE/build/q22-h/libdunlin-test.dylib"
MOD="$(dirname "$APP")/Dunlin_Copilot.swiftmodule/arm64-apple-macos.swiftmodule"
W="$R/.work"
mkdir -p "$W"/{tmp,home,cache}
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export HOME="$W/home" CFFIXED_USER_HOME="$W/home" TMPDIR="$W/tmp/" XDG_CONFIG_HOME="$W/home" XDG_DATA_HOME="$W/home" XDG_CACHE_HOME="$W/cache" CLANG_MODULE_CACHE_PATH="$W/cache" NO_PROXY=127.0.0.1 no_proxy=127.0.0.1
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
ulimit -c 0
pin(){ shasum -a 256 "$CLI" "$BIN/Dunlin Copilot" "$BIN/Dunlin Copilot.debug.dylib" "$MOD" "$LIB"; }
