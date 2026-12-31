#!/bin/bash
set -euo pipefail
umask 077
d=tests/q22-chat
t="$PWD/.tmp/q22-chat"
mkdir -p "$t"/{home,cache,tmp}
export HOME="$t/home" CFFIXED_USER_HOME="$t/home" TMPDIR="$t/tmp" CLANG_MODULE_CACHE_PATH="$t/cache"
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export PATH="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin:$PATH" SDKROOT="$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
export DYLD_LIBRARY_PATH="$PWD/build/q21-fx11"
a=dunlin-copilot/macos/Sources/DunlinApp
flags=(-swift-version 5 -target arm64-apple-macosx26.0 -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude -module-cache-path "$t/cache")
swiftc --version
ulimit -c 0
if [[ ${1:-all} == previous ]]; then
  swiftc "${flags[@]}" "$a/Settings/CommandRequestRead.swift" reports/q21/final-deliver/query/main.swift "$DYLD_LIBRARY_PATH/libdunlin-test.dylib" -o "$t/previous"
  "$t/previous" "$(mktemp -d "$t/tmp/old-XXXXXX")" &
  pid=$!
  wait "$pid"
  rmdir "/tmp/test-$pid-$(id -u)"
  exit 0
fi
if [[ ${1:-all} != views ]]; then
[[ -x "$t/cli" ]] || bash "$d/cli.sh"
cc -mmacosx-version-min=26.0 -I. -Iinclude -isystem build/native-deps/macos26/include -c "$d/Fixture.c" -o "$t/fixture.o"
swiftc "${flags[@]}" "$a/Settings/CommandRequestRead.swift" "$a/Workspace/ChatFollowups.swift" "$d/Host.swift" "$d/main.swift" -import-objc-header "$d/Fixture.h" "$t/fixture.o" -lsqlite3 "$DYLD_LIBRARY_PATH/libdunlin-test.dylib" -o "$t/check"
"$t/check" "$(mktemp -d "$t/tmp/state-XXXXXX")" "$t/cli"
fi
if [[ ${1:-all} != core ]]; then
swiftc "${flags[@]}" -typecheck "$a/Settings/CommandRequestRead.swift" "$a/Settings/SettingsCommandEnvironment.swift" "$a/Workspace/ChatFollowups.swift" "$a/Workspace/QueuedMessagesView.swift" "$d/Host.swift" "$d/Views.swift"
echo 'PASS targeted SwiftUI typecheck'
fi
