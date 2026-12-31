set -eu
umask 077
t=$(mktemp -d /private/tmp/q23-skills.XXXXXXXX)
trap 'rm -rf "$t"' EXIT
export HOME=$t TMPDIR=$t CFFIXED_USER_HOME=$t XDG_DATA_HOME=$t XDG_CACHE_HOME=$t XDG_CONFIG_HOME=$t CLANG_MODULE_CACHE_PATH=$t/cache NO_PROXY=127.0.0.1,localhost,::1
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
cli="$app/dunlin"
lib="$PWD/build/q23-c/libdunlin-test.dylib"
d=tests/q23-skills
test "$(uname -s)" = Darwin
echo bash "$0" "$@"
unset HTTP_PROXY HTTPS_PROXY ALL_PROXY http_proxy https_proxy all_proxy
export SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
shasum -a 256 -c reports/q23/lead/sdk3.ready
shasum -a 256 "$cli" desktop/mcp_tools.c
python3 -IBu "$d/fix3-build.py"
lib="$t/private.dylib"
shasum -a 256 "$lib"
o=build/desktop/xcode-Debug/dunlin-command/src
cc -std=c11 -D_DARWIN_C_SOURCE -DDUNLIN_CLI_DESKTOP_SDK -Iinclude -isystem build/native-deps/macos26/include -Wl,-dead_strip dunlin-command/src/{main,desktop_providers}.c desktop/model_helpers.c "$o"/{input,policy,view,desktop_owner,desktop_owner_macos}.o "$lib" -lsqlite3 -ledit -lcurl -framework CoreServices -framework Foundation -framework Security -framework LocalAuthentication -o "$t/dunlin"
python3 -IB "$d/extract.py" >"$t/main.swift"
cat "$d/actions.swift" >>"$t/main.swift"
swiftc -swift-version 5 -module-cache-path "$t/cache" -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$t/main.swift" "$lib" -o "$t/host"
shasum -a 256 "$t/main.swift" "$t/host" "$t/dunlin"
otool -L "$t/host" "$t/dunlin"
python3 -IBu "$d/fix3.py" "$t/dunlin" "$lib" "$t/host" "$cli"
python3 -IBu "$d/mac2-extra.py" "$t/dunlin" "$lib" "$t/host" isolation limits precision server vault
python3 -IBu "$d/cli.py" "$t/dunlin" "$lib" basic keys identity_race stdio
echo COMPLETE
