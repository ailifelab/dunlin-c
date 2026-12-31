set -eu
p=tests/q23-sysui
d=reports/q23/sysui
t=$(mktemp -d /private/tmp/i04.XXXXXX)
trap 'rm -rf "$t"' EXIT
export HOME="$t" CFFIXED_USER_HOME="$t" TMPDIR="$t" CLANG_MODULE_CACHE_PATH="$t/cache"
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
lib="$app/Dunlin Copilot.debug.dylib"
set -C
exec >"$d/$1.log" 2>&1
date -u
shasum -a 256 -c "$d/fix-inputs.sha256"
printf '#include "dunlin/knowledge.h"\n#include "dunlin/identity.h"\n' > "$t/bridge.h"
python3 -B "$p/editor.py" "$t" "$2"
if [ "$2" = Race ]; then python3 -B "$p/extend.py" "$t/Test.swift"; fi
swiftc -module-name I04 -swift-version 5 -parse-as-library -target arm64-apple-macosx26.0 -module-cache-path "$t/cache" -I include -import-objc-header "$t/bridge.h" "$t/Test.swift" "$lib" -Xlinker -rpath -Xlinker "$app" -o "$t/test"
shasum -a 256 "$t/Test.swift" "$t/test" "$lib"
otool -L "$t/test" |grep 'Dunlin Copilot.debug'
nm -u "$t/test" >"$t/imports"
if grep -E 'SCContentSharingPicker|SCScreenshotManager|NSPasteboard|SecItem|Authorization(Create|CopyRights|Free)|LAContext|UNUserNotificationCenter|AVCaptureDevice|_dc_macos_.*vault|_dc_account_|_dc_run' "$t/imports"; then exit 4; fi
echo 'PASS no direct system capture, authorization, pasteboard, vault, model or account imports'
mkdir -m 700 "$t/domain"
(cd "$t"; env -i PATH=/usr/bin:/bin HOME="$t" TMPDIR="$t" CFFIXED_USER_HOME="$t" ./test "$t/domain")
shasum -a 256 -c "$d/fix-inputs.sha256"
echo PASS-END
