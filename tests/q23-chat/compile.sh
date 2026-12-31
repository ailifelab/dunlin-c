#!/bin/bash
source tests/q23-chat/env.sh
tag=${1:?}
[[ ! -e "$R/$tag-build.log" ]]
exec >"$R/$tag-build.log" 2>&1
pin
shasum -a 256 "$D"/Host.swift
compiler="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc"
"$compiler" --version
set -x
"$compiler" -parse-as-library -swift-version 5 -target arm64-apple-macosx26.0 -module-cache-path "$W/cache" -I "$(dirname "$APP")" -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$D/Host.swift" "$BIN/Dunlin Copilot.debug.dylib" -Xlinker -rpath -Xlinker "$BIN" -o "$W/host"
shasum -a 256 "$W/host"
otool -L "$W/host"
