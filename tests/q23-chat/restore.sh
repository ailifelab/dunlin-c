#!/bin/bash
source tests/q23-chat/env.sh
tag=${1:?}
F="$R/fix"
src=dunlin-copilot/macos/Sources/DunlinApp/Agent/PermissionModePicker.swift
[[ ! -e "$F/$tag.log" ]]
exec >"$F/$tag.log" 2>&1
date -u
pin
shasum -a 256 "$src" "$D"/{restore.sh,Restore.swift,restore.py,env.sh}
# 私有面板与测试入口同文件编译，保留产品正文和访问控制。
{ echo '@testable import Dunlin_Copilot'; cat "$src"; echo; cat "$D/Restore.swift"; } >"$W/RestoreHost.swift"
compiler="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc"
set -x
"$compiler" -parse-as-library -swift-version 5 -target arm64-apple-macosx26.0 -module-cache-path "$W/cache" -I "$(dirname "$APP")" -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$W/RestoreHost.swift" "$BIN/Dunlin Copilot.debug.dylib" -Xlinker -rpath -Xlinker "$BIN" -o "$W/restore"
shasum -a 256 "$W/RestoreHost.swift" "$W/restore"
otool -L "$W/restore"
python3 -Bu "$D/restore.py" "$CLI" "$LIB" "$W/restore"
set +x
pin
echo exit=0
