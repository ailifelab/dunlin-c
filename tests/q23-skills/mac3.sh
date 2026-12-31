set -eu
umask 077
t=$(mktemp -d /private/tmp/q23-skills.XXXXXXXX)
trap 'rm -rf "$t"' EXIT
export HOME=$t TMPDIR=$t CFFIXED_USER_HOME=$t XDG_DATA_HOME=$t XDG_CACHE_HOME=$t XDG_CONFIG_HOME=$t CLANG_MODULE_CACHE_PATH=$t/cache NO_PROXY=127.0.0.1,localhost,::1
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
cli="$app/dunlin"
lib="$PWD/build/q23-e/libdunlin-test.dylib"
d=tests/q23-skills
set -o pipefail
unset http_proxy https_proxy all_proxy HTTP_PROXY HTTPS_PROXY ALL_PROXY
test "$(uname -s)" = Darwin
repo=$PWD
debug="$app/Dunlin Copilot.debug.dylib"
verify_artifacts(){
 (cd "$app/.." && grep -E '^[a-f0-9]{64}  ' "$repo/reports/q23/lead/mac3.ready" | shasum -a 256 -c -)
 shasum -a 256 -c reports/q23/lead/sdk5.ready
 shasum -a 256 "$cli" "$debug" "$lib"
}
uname -sm
sw_vers
echo bash "$0" "$@"
verify_artifacts
mode=$1
shift
case "$mode" in
cli) python3 -IBu "$d/cli.py" "$cli" "$lib" "$@" ;;
swift|extra)
dev=/Applications/Xcode.app/Contents/Developer
python3 -IB "$d/extract.py" > "$t/main.swift"
driver="$d/cross.py"
if test "$mode" = extra; then
 driver="$d/mac2-extra.py"
 awk '/case "recipient":/{system("cat tests/q23-skills/mac2-edges.swift")} {print}' "$d/actions.swift" >>"$t/main.swift"
else
 cat "$d/actions.swift" >>"$t/main.swift"
fi
shasum -a 256 "$t/main.swift"
export SDKROOT="$dev/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
"$dev/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc" -swift-version 5 -module-cache-path "$t/cache" -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$t/main.swift" "$debug" -Xlinker -rpath -Xlinker "$app" -o "$t/host"
shasum -a 256 "$t/host"
otool -L "$t/host"
if test "$mode" = swift; then
 o=build/desktop/xcode-Debug/dunlin-command/src
 shasum -a 256 "$o"/{input,policy,view,desktop_owner,desktop_owner_macos}.o desktop/mcp_tools.c
 "$dev/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang" -std=c11 -D_DARWIN_C_SOURCE -DDUNLIN_CLI_DESKTOP_SDK -Iinclude -isystem build/native-deps/macos26/include -Wl,-dead_strip dunlin-command/src/{main,desktop_providers}.c desktop/model_helpers.c "$o"/{input,policy,view,desktop_owner,desktop_owner_macos}.o "$lib" -lsqlite3 -ledit -lcurl -framework CoreServices -framework Foundation -framework Security -framework LocalAuthentication -o "$t/dunlin"
 shasum -a 256 "$t/dunlin"
 otool -L "$t/dunlin"
 python3 -IBu "$d/fix3.py" "$t/dunlin" "$lib" "$t/host" "$cli"
 python3 -IBu "$d/mac2-extra.py" "$cli" "$lib" "$t/host" isolation
fi
python3 -IBu "$driver" "$cli" "$lib" "$t/host" "$@"
;; vault)
o=build/desktop/xcode-Debug/dunlin-command/src
mkdir -p "$t/q21-tools/private"
bin="$t/q21-tools/private/dunlin-tools-vault"
src=dunlin-command/src
cc=(/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang -isysroot /Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk -std=c11 -Iinclude -D_DARWIN_C_SOURCE -DDUNLIN_CLI_DESKTOP_SDK -isystem build/native-deps/macos26/include)
shasum -a 256 "$src"/{main.c,desktop_tools.inc,desktop_providers.c} "$o"/{input,policy,view,desktop_owner,desktop_owner_macos}.o tests/cli_desktop_tools_vault.c
"${cc[@]}" -c "$src/desktop_providers.c" -Ddc_macos_vault_save=cli_tools_fixture_save -Dcli_desktop_owner_macos_mcp_load=cli_tools_fixture_load -o "$t/providers.o"
nm -u "$t/providers.o" > "$t/refs"
grep _cli_tools_fixture_save "$t/refs"
grep _cli_tools_fixture_load "$t/refs"
if grep -E '_dc_macos_vault_save|_cli_desktop_owner_macos_mcp_load' "$t/refs"; then exit 2; fi
"${cc[@]}" -Wl,-dead_strip "$src/main.c" desktop/model_helpers.c tests/cli_desktop_tools_vault.c "$t/providers.o" "$o"/{input,policy,view,desktop_owner,desktop_owner_macos}.o "$lib" -lsqlite3 -ledit -lcurl -framework CoreServices -framework Foundation -framework Security -framework LocalAuthentication -o "$bin"
shasum -a 256 "$bin"
python3 -IBu "$d/cli.py" "$bin" "$lib" vault
;; core) (
failed=0
for f in desktop_skill_draft_proposal desktop_skill_draft_suggestion desktop_mcp_budget; do
  echo "RUN $f"
  python3 -Bu "tests/$f.py" "$lib" core || { echo "FAIL $f"; failed=1; }
done
exit "$failed"
) ;;
*) exit 2 ;;
esac
verify_artifacts
echo COMPLETE
