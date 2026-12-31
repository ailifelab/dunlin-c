set -eu
umask 077
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app"
cli="$app/Contents/MacOS/dunlin"
lib="$PWD/build/q23-a/libdunlin-test.dylib"
r="$PWD/reports/q23/models"
t="$PWD/tests/q23-models"
base="$(mktemp -d /private/tmp/q23models.XXXXXX)"
trap 'case "$base" in /private/tmp/q23models.??????) /bin/rm -rf -- "$base";; esac' EXIT
mkdir -m 700 "$base"/{home,config,state,cache,data,tmp,modules}
export HOME="$base/home" CFFIXED_USER_HOME="$base/home" XDG_CONFIG_HOME="$base/config" XDG_STATE_HOME="$base/state" XDG_DATA_HOME="$base/data" XDG_CACHE_HOME="$base/cache" TMPDIR="$base/tmp/"
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export PATH="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin:/opt/homebrew/bin:/usr/bin:/bin"
export SDKROOT="$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk" CLANG_MODULE_CACHE_PATH="$base/modules" SWIFT_MODULECACHE_PATH="$base/modules"
export NO_PROXY=127.0.0.1 no_proxy=127.0.0.1
test "$(uname -s)" = Darwin
test -f "$r/../lead/mac1.ready"
test -f "$r/../lead/sdk1.ready"
shasum -a 256 -c "$r/mac1-pin.sha256"
