#!/bin/bash
set -eu
test "$(uname)" = Darwin
umask 077
ulimit -c 0
out="$PWD/reports/q23/sdk/${1:?}"
[[ "$1" =~ ^mac[0-9]+$ ]]
mkdir "$out"
work=$(mktemp -d /private/tmp/q23sdk.XXXXXXXX)
trap 'rm -rf "$work"' EXIT
export HOME=$work CFFIXED_USER_HOME=$work TMPDIR=$work XDG_CONFIG_HOME=$work XDG_CACHE_HOME=$work XDG_STATE_HOME=$work XDG_DATA_HOME=$work CLANG_MODULE_CACHE_PATH=$work/modules
dev=/Applications/Xcode.app/Contents/Developer
export SDKROOT="$dev/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
export PATH="$dev/Toolchains/XcodeDefault.xctoolchain/usr/bin:/usr/bin:/bin"
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
cli="$app/dunlin"
lib=build/q23-e/libdunlin-test.dylib
sdk=dist/dunlin-agent-20261220.1/sdk
examples=$sdk/examples
exec >"$out/run.log" 2>&1
set -x
date -u
sw_vers
clang --version
shasum -a 256 "$cli" "$app/Dunlin Copilot" "$app/Dunlin Copilot.debug.dylib" "$lib" "$0" "$examples"/{capabilities,file_delivery,local_action,events,delivery}.c tests/q21-sdk/contention.c hosts/agent-sdk/capabilities.c > "$out/inputs.sha256"
for file in "$cli" "$app/Dunlin Copilot.debug.dylib" "$lib";do
    nm -gU "$file" | grep -E ' _(dunlin_agent_sdk_check_v1|ah_local_action_run_v1|dl_schedule_files_turn_v1|dunlin_set_session_owner)$' || true
done
(cd "$work" && "$cli" --json version >"$out/version.log" && "$cli" --json --help >"$out/help.log")
for cmd in local-action local-action-pending;do
    rc=0
    (cd "$work" && "$cli" --json "$cmd") >"$out/$cmd.log" 2>&1 || rc=$?
    test "$rc" = 64
done
flags=(-UNDEBUG -D_DARWIN_C_SOURCE -I"$sdk/include" -I"$examples" -Ibuild/native-deps/macos26/include -Wall -Wextra -Werror -Wno-misleading-indentation)
clang -std=c11 "${flags[@]}" -c hosts/agent-sdk/capabilities.c -o "$work/check.o"
for name in capabilities file_delivery delivery events local_action cpp contention; do
    src="$examples/$name.c"
    cc=(clang -std=c11)
    set --
    case "$name" in
       cpp) src="$examples/local_action.c";cc=(clang++ -std=c++11 -x c++);;
       contention) src=tests/q21-sdk/contention.c;;
       delivery|events) set -- state;;
    esac
    "${cc[@]}" "${flags[@]}" "$src" -x none "$work/check.o" "$lib" -lsqlite3 -o "$work/$name"
    shasum -a 256 "$work/$name" >>"$out/binaries.sha256"
    mkdir "$work/$name-run"
    (set +x; cd "$work/$name-run"; "$work/$name" "$@") >"$out/$name.log" 2>&1
    grep '^PASS' "$out/$name.log"
done
cmp "$out/local_action.log" "$out/cpp.log"
test "$(grep -c '^case=' "$out/cpp.log")" = 62
shasum -c "$out/inputs.sha256"
