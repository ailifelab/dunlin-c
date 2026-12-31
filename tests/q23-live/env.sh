set -eu
umask 077
r=reports/q23/live
s=tests/q23-live
d=${LIVE_ROOT:?}
test -d "$d"
export HOME="$d" CFFIXED_USER_HOME="$d" TMPDIR="$d" CLANG_MODULE_CACHE_PATH="$d/cache"
export SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app"
bin="$app/Contents/MacOS"
cli="$bin/dunlin"
lib="$bin/Dunlin Copilot.debug.dylib"
# 偏好接口同名而 ABI 不同。根据头文件选择整套已就绪的产物，不能仅检查导出符号。
if grep -Eq 'dc_read_macos_preferences\([^)]*,' include/dunlin/desktop.h; then
  version=3
  prefs_flag=Q23_PREFS_V2
else
  version=1
  prefs_flag=Q23_PREFS_V1
  cmp include/dunlin/desktop.h "$r/mac1/final/sources/desktop.h"
fi
ready=reports/q23/lead/mac$version.ready
sdk_version=$version
if [ "$version" = 3 ]; then sdk_version=5; fi
sdk_ready=reports/q23/lead/sdk$sdk_version.ready
test -s "$ready" && test -s "$sdk_ready" || { echo "waiting for mac$version and sdk$sdk_version" >&2; exit 1; }
sdk=$(awk '$2 ~ /^build\/[a-zA-Z0-9_-]+\/libdunlin-test[.]dylib$/ {print $2; exit}' "$sdk_ready")
test -f "$sdk"
verify_live_inputs(){
  shasum -a 256 -c "$sdk_ready"
  (cd "$app/Contents" && grep -E '^[0-9a-f]{64}  (MacOS|Helpers)/' "$OLDPWD/$ready" | shasum -a 256 -c -)
}
verify_live_inputs
swiftc=/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc
py=/opt/homebrew/opt/python@3.12/bin/python3.12
identity_hash(){
  shasum -a 256 "$bin/Dunlin Copilot" "$lib" "$cli" "$app/Contents/Helpers/Dunlin Command.app/Contents/MacOS/dunlin" "${app%/*}/Dunlin_Copilot.swiftmodule/arm64-apple-macos.swiftmodule" "$sdk"
}
