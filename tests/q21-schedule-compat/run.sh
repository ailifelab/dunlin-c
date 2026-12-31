#!/bin/bash
# 在本机或已由主线程隔离好的来宾内运行。只读固定包，不启动容器或模型。
set -euo pipefail
umask 077
ulimit -c 0
cd "$(dirname "$0")/../.."
repo=$(pwd -P)
tag=${1:-}
kind=${2:-}
if [[ ! $tag =~ ^[a-z0-9-]{1,28}$ || ( $kind != plain && $kind != sanitize ) ||
      ( $# != 2 && $# != 4 ) ]]; then
    echo 'usage: bash tests/q21-schedule-compat/run.sh TAG plain|sanitize [CLI DESKTOP_TEST_SDK]' >&2
    exit 64
fi
out=reports/q21/compat/"$tag"
work=.tmp/q21-compat/"$tag"
mkdir -p reports/q21/compat .tmp/q21-compat
[[ ! -e "$out" && ! -e "$work" ]]
mkdir "$out" "$work"
exec >"$out/run.log" 2>&1
trap 'rc=$?; date -u +%Y-%m-%dT%H:%M:%SZ; echo "exit_code=$rc"' EXIT
export HOME="$repo/$work/home" TMPDIR="$repo/$work/tmp/" CLANG_MODULE_CACHE_PATH="$repo/$work/clang"
export CFFIXED_USER_HOME="$HOME" XDG_CONFIG_HOME="$HOME/config" XDG_CACHE_HOME="$HOME/cache"
export XDG_STATE_HOME="$HOME/state" XDG_DATA_HOME="$HOME/data" XDG_RUNTIME_DIR="$HOME/run"
mkdir "$HOME" "$TMPDIR" "$XDG_RUNTIME_DIR" "$work/bin" "$work/data"
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH DYLD_LIBRARY_PATH DYLD_INSERT_LIBRARIES
unset PYTHONPATH LD_PRELOAD LD_LIBRARY_PATH
date -u +%Y-%m-%dT%H:%M:%SZ
printf 'command=bash tests/q21-schedule-compat/run.sh'; printf ' %q' "$@"; echo
uname -sm
sdk=${Q21_FIXED_SDK:-dist/dunlin-agent-20261220.1/sdk}
suite=tests/q21-schedule-compat
tool=hosts/agent-sdk/schedule-compat.c
bin="$work/bin"
case $(uname -s) in
    Darwin)
        sw_vers
        export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
        export SDKROOT="$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
        export PATH="$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin:$DEVELOPER_DIR/usr/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
        export ZERO_AR_DATE=1
        cc=clang; cxx=clang++; py=python3.12; digest=(shasum -a 256)
        sqlite=(-lsqlite3); database=(-isysroot "$SDKROOT")
        ;;
    Linux)
        [[ $(uname -m) == aarch64 ]]
        cat /etc/os-release
        export PATH=/usr/bin:/bin:/usr/sbin:/sbin
        cc=gcc; cxx=g++; py=python3; digest=(sha256sum)
        sqlite=("$sdk/lib/libsqlite3.a" -pthread -lm -ldl); database=(-I"$sdk/deps/include")
        ;;
    *) exit 64 ;;
esac
"$cc" --version
"$cxx" --version
"$py" -IB -c 'import platform,sqlite3; print("Python",platform.python_version(),"observer SQLite",sqlite3.sqlite_version)'
inputs=("$tool" modules/content/hash.c modules/schedule_store/store.c modules/schedule_rule/rule.c
        include/dunlin/{content_hash,schedule_rule,schedule_store}.h tests/{schedule_store.c,q21-sdk/schedule-compat.c}
        "$suite"/{run.sh,peer.c,fault.c,check.py,desktop.py} "$sdk"/include/dunlin/{schedule_rule,schedule_store}.h)
if [[ $# == 4 ]]; then
    inputs+=("$3" "$4" desktop/schedules.c dunlin-command/src/desktop_schedules.inc
        tests/cli_desktop_{schedules,controls,schedule_owner}.py tests/desktop_{skill_draft_management,fixture_sqlite}.py
        tests/desktop_{catalog_native_fixture,goal_tools,plan_review,schedule_delivery}.py)
fi
flags=(-UNDEBUG -std=c11 -Wall -Wextra -Werror -O2)
if [[ $kind == sanitize ]]; then
    flags+=(-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all)
    export ASAN_OPTIONS=abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1
fi
pin() { printf '%s  %s\n' "$1" "$2" | "${digest[@]}" -c -; }
pin d5922630ff179b48b50ae393b50dee85ccab5597a1321222c16f65c06dd0db51 "$sdk/include/dunlin/schedule_store.h"
pin fb700ba03d755c781bd660e84c9a8dcb9e6d1c73c58ffb6ed1b70cb0cd026052 "$sdk/include/dunlin/schedule_rule.h"
if [[ $(uname -s) == Darwin ]]; then
    # 旧版只取固定发布提交中的三个文件。Linux ELF 不在 Mac 上执行。
    release=d8e8a11dab8b6a7a9281b3894d27ae69e92affbc
    echo "fixed_source=$release"
    fixed_include="$work/fixed/include"
    mkdir -p "$fixed_include/dunlin"
    for h in schedule_store.h schedule_rule.h; do
        git show "$release:include/dunlin/$h" >"$fixed_include/dunlin/$h"
        cmp "$fixed_include/dunlin/$h" "$sdk/include/dunlin/$h"
    done
    git show "$release:modules/schedule_store/store.c" >"$work/fixed/store.c"
    pin aaea65f9075c10a506786741601db732f7e38a83be41e3d6e262640fe5ec9a90 "$work/fixed/store.c"
    fixed_lib="$bin/libfixed.a"
    inputs+=("$work/fixed/store.c" "$fixed_include"/dunlin/{schedule_store,schedule_rule}.h)
else
    # ARM64 直接重链 .1 的原归档。两代使用同一份配套 SQLite，避免 Bionic 系统头过旧。
    fixed_include="$sdk/include"
    fixed_lib="$sdk/lib/libdunlin-embedded-agent.a"
    pin 99bf4e365ab6341c3c107f475d3e5ae064abc4a2067f50a1c548ce890ba0abbd "$fixed_lib"
    pin bca91f15cc8e1b1737a80c1ec4699a20e429ccb81eaf43075c37f8712b732fdc "$sdk/lib/libsqlite3.a"
    pin d6c84557261893439b341d2e6c35187ae3ea24fbfd843ad94616f72d89242b8c "$sdk/deps/include/sqlite3.h"
    inputs+=("$fixed_lib" "$sdk/lib/libsqlite3.a" "$sdk/deps/include/sqlite3.h")
fi
"${digest[@]}" "${inputs[@]}" >"$out/inputs.sha256"
(
    set -x
    if [[ $(uname -s) == Darwin ]]; then
        "$cc" "${flags[@]}" -I"$fixed_include" -c "$work/fixed/store.c" -o "$work/fixed.o"
        ar rcs "$fixed_lib" "$work/fixed.o"
    fi
    "$cc" "${flags[@]}" -Iinclude "${database[@]}" -c modules/schedule_store/store.c -o "$work/current.o"
    ar rcs "$bin/libcurrent.a" "$work/current.o"
    "$cc" "${flags[@]}" -Iinclude -c modules/content/hash.c -o "$work/hash.o"
    common=(-Iinclude "${database[@]}")
    link=("$work/hash.o" "$bin/libcurrent.a" "${sqlite[@]}")
    "$cc" "${flags[@]}" "${common[@]}" "$tool" "${link[@]}" -o "$bin/schedule-compat"
    "$cc" "${flags[@]}" "${common[@]}" -Dsqlite3_exec=q21_exec -c "$tool" -o "$work/inject.o"
    "$cc" "${flags[@]}" "${common[@]}" "$suite/fault.c" "$work/inject.o" "${link[@]}" -o "$bin/fault"
    "$cc" "${flags[@]}" "${common[@]}" tests/schedule_store.c modules/schedule_rule/rule.c \
        "$bin/libcurrent.a" "${sqlite[@]}" -o "$bin/store"
    for lang in c cpp; do
        compiler=("$cc" "${flags[@]}")
        if [[ $lang == cpp ]]; then
            compiler=("$cxx" "${flags[@]:0:1}" -std=c++11 "${flags[@]:2}" -x c++)
        fi
        for version in fixed current; do
            include=(-I"$fixed_include"); library="$fixed_lib"
            if [[ $version == current ]]; then include=(-DTEST_PAUSED -Iinclude); library="$bin/libcurrent.a"; fi
            for probe in original peer; do
                src="$suite/peer.c"
                if [[ $probe == original ]]; then src=tests/q21-sdk/schedule-compat.c; fi
                "${compiler[@]}" "${include[@]}" "${database[@]}" "$src" -x none "$library" \
                    "${sqlite[@]}" -o "$bin/$version-$lang-$probe"
            done
        done
    done
) >"$out/build.log" 2>&1
find "$bin" -type f | LC_ALL=C sort | xargs "${digest[@]}" >"$out/binaries.sha256"
"$bin/store" "$work/data/store.db"
"$py" -IB "$suite/check.py" "$work"
if [[ $# == 4 ]]; then
    "$py" -IB "$suite/desktop.py" "$3" "$4" "$work"
fi
"${digest[@]}" -c "$out/inputs.sha256"
"${digest[@]}" -c "$out/binaries.sha256"
echo 'PASS entire migration suite'
