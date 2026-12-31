#!/bin/bash
# 复用 Q21 的密钥库边界夹具，仅把测试命令链接到私有目录。
set -eux
test "$(uname -s)" = Darwin
umask 077
d=reports/q23/settings/mac1/.work
o=build/desktop/xcode-Debug
b=build/native-deps/macos26
flags=(-D_DARWIN_C_SOURCE -Iinclude -I"$b/include" -mmacosx-version-min=26.0 -Ddc_macos_vault_copy_access_group=cli_search_fixture_group -Ddc_macos_data_vault_save=cli_search_fixture_save -Ddc_macos_data_vault_load=cli_search_fixture_load)
clang "${flags[@]}" -DDUNLIN_CLI_DESKTOP_SDK -c dunlin-command/src/desktop_providers.c -o "$d/providers.o"
clang "${flags[@]}" -fobjc-arc -c dunlin-command/src/desktop_owner_macos.m -o "$d/owner.o"
clang -Iinclude -mmacosx-version-min=26.0 -c tests/cli_desktop_search_vault.c -o "$d/vault.o"
inputs=("$d"/{providers,owner,vault}.o "$o"/dunlin-command/src/{desktop_owner,input,main,policy,view}.o "$o"/modules/terminal_display/display.o "$o"/libdunlin{,-kernel,-desktop}.a build/native-deps/media-current/lib/libcurl.a "$b"/lib/lib{json-c,ssl,crypto}.a)
shasum -a 256 "${inputs[@]}"
clang -mmacosx-version-min=26.0 "${inputs[@]}" -ledit -framework LocalAuthentication -framework Foundation -framework CoreServices -framework SystemConfiguration -framework Security -framework CoreFoundation -framework ImageIO -framework CoreGraphics -lsqlite3 -lxml2 -liconv -lz -o "$d/dunlin-search-fixture"
shasum -a 256 "$d/dunlin-search-fixture"
