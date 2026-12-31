#!/bin/bash
set -eu
test "$(uname -s)" = Darwin
umask 077
ulimit -c 0
t=tests/q23-settings/a16
r=reports/q23/settings/a16
d="$Q23_SETTINGS_OUTPUT/.work"
mkdir -p "$d/home" "$d/tmp"
export HOME="$d/home" TMPDIR="$d/tmp" CFFIXED_USER_HOME="$d/home" CLANG_MODULE_CACHE_PATH="$d/cache" SWIFT_MODULECACHE_PATH="$d/cache"
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export PATH="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin:$PATH" SDKROOT="$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
run=$(mktemp -d "$d/tmp/use.XXXXXX")
lib=build/q23-e/libdunlin-test.dylib
shasum -a 256 -c reports/q23/lead/sdk5.ready
python3.12 -B - <<'PY'
import hashlib
from pathlib import Path
manifest=Path("build/q23-e/inputs.json").read_text()
for name in ("desktop/internal.h","desktop/remote_hosts.c"):
    sha=hashlib.sha256(Path(name).read_bytes()).hexdigest()
    assert '"path": "'+name+'",\n      "sha256": "'+sha+'"' in manifest
PY
shasum -a 256 "$t/use.c" desktop/internal.h desktop/remote_hosts.c "$lib"
if test "$1" = mac3; then
 bundle="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents"
 ready="$PWD/reports/q23/lead/mac3.ready"
 (cd "$bundle" && grep -E '^[[:xdigit:]]{64}  ' "$ready" | shasum -a 256 -c -)
 lib="$bundle/MacOS/Dunlin Copilot.debug.dylib"
 shasum -a 256 "$lib"
 set -- swift
else bundle="$PWD/build/q23-e"; fi
case "$1" in
 before) set -- -DBEFORE "$r/before/remote_hosts.c";;
 sdk) set -- ;;
 cli|swift)
 if test "$1" = swift; then
  python3.12 -B "$t/swift.py" "$run/Issue.swift"
  swiftc -target arm64-apple-macosx26.0 -swift-version 5 -emit-library -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$run/Issue.swift" "$lib" -Xlinker -rpath -Xlinker "$bundle/MacOS" -o "$run/Issue.dylib"
  shasum -a 256 "$run/Issue.swift" "$run/Issue.dylib" dunlin-copilot/macos/Sources/DunlinApp/Settings/RemoteHostsSettingsView.swift
  set -- -DA16_SWIFT "$run/Issue.dylib"
 else set --; fi
 set -- -DA16_CLI "$t/cli.c" -Wl,-dead_strip "$@"
 shasum -a 256 "$t/cli.c" dunlin-command/src/desktop_{providers.c,remote_settings.inc} ;;
 *) exit 2;;
esac
set -x
clang -std=c11 -D_DARWIN_C_SOURCE -mmacosx-version-min=26.0 -Iinclude -Idesktop -Ibuild/native-deps/macos26/include "$t/use.c" "$@" "$lib" -Wl,-rpath,"$bundle/MacOS" -lsqlite3 -o "$run/use"
shasum -a 256 "$run/use"
mkdir "$run/root"
"$run/use" "$run/root"
