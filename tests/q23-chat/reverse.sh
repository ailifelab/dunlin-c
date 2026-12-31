#!/bin/bash
set -euo pipefail
umask 077
tag=${1:?}
[[ "$tag" =~ ^[a-z0-9_-]+$ ]]
export OUT="$PWD/reports/q23/chat/mac2/$tag"
mkdir "$OUT"
exec >"$OUT/reverse.log" 2>&1
date -u
sed -e 's@build/q22-h@build/q23-c@' -e 's@W="$R/.work"@W="$R/.mac2"; R="$OUT"@' tests/q23-chat/env.sh >"$OUT/env.sh"
source "$OUT/env.sh"
verify(){
  (cd "$APP/Contents"; grep -E '^[0-9a-f]{64}  ' "$BASE/reports/q23/lead/mac2.ready" | shasum -a 256 -c -)
  shasum -a 256 -c reports/q23/lead/sdk3.ready
  pin
}
verify
shasum -a 256 "$D"/{Reverse.swift,reverse.py,reverse.sh,peer.py,env.sh,denial.py} tests/{cli_desktop_controls,cli_desktop_inbox,cli_desktop_plans}.py
compiler="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc"
set -x
"$compiler" -parse-as-library -swift-version 5 -target arm64-apple-macosx26.0 -module-cache-path "$W/cache" -I "$(dirname "$APP")" -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$D/Reverse.swift" "$BIN/Dunlin Copilot.debug.dylib" -Xlinker -rpath -Xlinker "$BIN" -o "$W/reverse"
shasum -a 256 "$W/reverse"
otool -L "$W/reverse"
python3 -Bu "$D/reverse.py" "$CLI" "$LIB" "$W/reverse"
set +x
verify
echo exit=0
