source tests/q23-skills/env.sh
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
