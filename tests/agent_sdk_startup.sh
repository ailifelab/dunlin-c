#!/bin/sh
# 在已验包的 Linux 消费目录运行。只给测试宿主注入不兼容的要求，不改交付头库。
set -eu
umask 077
test "$#" = 2
sdk=$(cd "$1" && pwd -P)
mkdir "$2"
cd "$2"
export HOME="$PWD" TMPDIR="$PWD"
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH LD_LIBRARY_PATH
cat >require.h <<'EOF'
#include <dunlin/agent_sdk.h>
#if CASE == 1
#undef AK_ABI
#define AK_ABI 2u
#elif CASE == 2
#undef DUNLIN_AGENT_ABI
#define DUNLIN_AGENT_ABI 2u
#elif CASE == 3
#undef DL_SDK_VERSION_V1
#define DL_SDK_VERSION_V1 2u
#elif CASE == 4
#undef DL_SDK_REQUIRED_V1
#define DL_SDK_REQUIRED_V1 (UINT64_C(1) << 63)
#endif
EOF
for lang in c cpp; do
    case "$lang" in
        c) set -- cc -std=c11; denied=3 ;;
        cpp) set -- c++ -std=c++11; denied=6 ;;
    esac
    for i in 0 1 2 3 4; do
        exe="$lang-$i"
        "$@" -DCASE="$i" -I"$sdk/include" -I"$sdk/deps/include" -include require.h \
            "$sdk/examples/host.$lang" "$sdk/lib/libdunlin-embedded-agent.a" \
            "$sdk/lib/libdunlin-identity.a" "$sdk/lib/libdunlin-knowledge-graph.a" \
            "$sdk/lib/libdunlin.a" "$sdk/lib/libdunlin-kernel.a" "$sdk/lib/libjson-c.a" \
            "$sdk/lib/libsqlite3.a" -l:libcurl.so.4 -pthread -lm -o "$exe"
        rc=0
        "./$exe" >"$exe.log" 2>&1 || rc=$?
        echo "$exe rc=$rc"
        if test "$i" = 0; then
            test "$rc" = 0 && grep '^PASS ' "$exe.log" || exit 1
        else
            test "$rc" = "$denied"
            test ! -s "$exe.log"
        fi
    done
done
echo 'PASS C11 and C++11 hosts reject incompatible kernel, agent, SDK and unsupported feature'
