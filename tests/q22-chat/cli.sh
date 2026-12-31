#!/bin/bash
set -euo pipefail
umask 077
t="$PWD/.tmp/q22-chat"
mkdir -p "$t"/{home,tmp,cache}
export HOME="$t/home" CFFIXED_USER_HOME="$t/home" TMPDIR="$t/tmp" CLANG_MODULE_CACHE_PATH="$t/cache"
o=build/desktop/xcode-Debug/dunlin-command/src
lib=build/q21-fx11/libdunlin-test.dylib
cc -std=c11 -D_DARWIN_C_SOURCE -DDUNLIN_CLI_DESKTOP_SDK -Iinclude -isystem build/native-deps/macos26/include -Wall -Wextra -c dunlin-command/src/desktop_providers.c -o "$t/providers.o"
cc -std=c11 -D_DARWIN_C_SOURCE -Iinclude -isystem build/native-deps/macos26/include -c desktop/model_helpers.c -o "$t/helpers.o"
cc -Wl,-dead_strip "$t/helpers.o" "$t/providers.o" "$o"/{main,input,policy,view,desktop_owner,desktop_owner_macos}.o "$lib" -lsqlite3 -ledit -lcurl -framework CoreServices -framework Foundation -framework Security -framework LocalAuthentication -o "$t/cli"
shasum -a 256 "$lib" "$o"/{main,input,policy,view,desktop_owner,desktop_owner_macos}.o "$t/cli"
python3 -IBu tests/q22-chat/private.py "$lib" "$t/cli"
