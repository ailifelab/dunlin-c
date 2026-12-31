#!/bin/sh
# Internal HV-AGENT-1 integration build. Never publish this staging directory.
# Run at repository root on the target. No download, install or implicit sysroot.
# Inputs are trusted and hash-checked by the caller. JSON_PREFIX supplies
# include/json-c and lib/libjson-c.a. SQLITE_DIR contains the pinned amalgamation.
# CURL_INCLUDE supplies curl/ headers matching the target libcurl.
set -eu
[ "$#" -eq 5 ] || { echo "usage: $0 WORK OUTPUT JSON_PREFIX SQLITE_DIR CURL_INCLUDE" >&2; exit 2; }
test -f include/dunlin/compact/runtime.h
work=$1
out=$2
json=$3
sqlite=$4
curl=$5
test -f "$json/lib/libjson-c.a"
test -f "$sqlite/sqlite3.c"
test -f "$curl/curl/curl.h"
# These paths are also interpolated by Make.
for path in "$@"; do
    case "$path" in ''|-*|*[!A-Za-z0-9_./-]*) echo "Unsupported build path" >&2; exit 2;; esac
done
case $(uname -s) in
    Darwin)
        features=-D_DARWIN_C_SOURCE
        # Apple ar otherwise embeds timestamps and local uid/gid in the SDK.
        export ZERO_AR_DATE=1
        ;;
    Linux) features=-D_POSIX_C_SOURCE=200809L ;;
    *) echo "Unsupported SDK host" >&2; exit 2 ;;
esac
umask 077
mkdir "$work" "$out"
mkdir "$out/lib" "$out/include" "$out/include/dunlin" "$out/deps" "$out/deps/include" "$out/licenses"
# Keep Make's serial default and honor any job limit set by the build host.
# Compact's normal debug info embeds the build directory. Match the other
# SDK archives without changing the host's optimization or the desktop build.
CFLAGS="${CFLAGS:--O2} -g0" \
make BUILD="$work" DESKTOP_CFLAGS="$features -I$json/include -I$curl" \
    "$work/libdunlin.a" "$work/libdunlin-kernel.a"
cp "$work/libdunlin.a" "$work/libdunlin-kernel.a" "$json/lib/libjson-c.a" "$out/lib/"
cp -R "$json/include/json-c" "$out/include/"
cc -O2 -fPIC -DSQLITE_ENABLE_FTS5 -DSQLITE_THREADSAFE=1 -DSQLITE_OMIT_LOAD_EXTENSION \
    -c "$sqlite/sqlite3.c" -o "$work/sqlite3.o"
ar rcs "$out/lib/libsqlite3.a" "$work/sqlite3.o"
cp "$sqlite/sqlite3.h" "$out/deps/include/"
cp -R include/dunlin/compact "$out/include/dunlin/"
for h in agent_sdk model_credentials provider_catalog approval live_stream trajectory tool_catalog tool_origin extension_switch grant_broker skill_dependencies agent_presentation \
    static_config mcp_config agent_policy agent_schema agent_progress agent_scheduler grant_cancellation \
    catalog_plan plugin_port dsh_profile hooks worker_resources schedule_rule schedule_store schedule_files schedule_calendar \
    schedule_posix_zone schedule_zone_name mcp mcp_http identity knowledge_graph host_knowledge_graph tool_batch
do
    cp "include/dunlin/$h.h" "$out/include/dunlin/"
done

archive() {
    lib=$1
    shift
    # Replace each source argument with its object, preserving archive order.
    for src do
        obj="$work/$(echo "$src" | tr / _).o"
        case $src in
            vendor/libyaml/*|modules/config_yaml/*) yaml='-Ivendor/libyaml/include -include modules/config_yaml/build_config.h' ;;
            *) yaml='' ;;
        esac
        cc -O2 -std=c11 "$features" $yaml -Iinclude -I"$json/include" -I"$sqlite" -I"$curl" -c "$src" -o "$obj"
        shift
        set -- "$@" "$obj"
    done
    ar rcs "$out/lib/libdunlin-$lib.a" "$@"
}
# Compact already owns tool_batch. Keep json-c and SQLite in their own archives.
archive embedded-agent hosts/agent-sdk/capabilities.c modules/model_credentials/credentials.c modules/provider_catalog/selection.c \
    modules/live_stream/live_stream.c modules/trajectory/trajectory.c \
    modules/content/hash.c modules/extensions/switch.c hosts/dsh-offline/management.c hosts/dsh-offline/grant.c \
    modules/extensions/tool_catalog.c modules/extensions/tool_origin.c \
    modules/agent_presentation/presentation.c modules/grants/approval.c modules/grants/leases.c modules/skills/dependencies.c \
    modules/mcp/projection.c modules/mcp/settings.c modules/mcp/config.c modules/config_yaml/static_yaml.c vendor/libyaml/src/*.c \
    modules/extensions/worker.c modules/extensions/worker_resources.c modules/agent_policy/policy.c \
    modules/agent_schema/schema.c modules/agent_progress/progress.c modules/grants/cancellation.c \
    modules/catalog/plan.c modules/mcp/client.c modules/mcp/http.c modules/agent_scheduler/scheduler.c \
    modules/schedule_store/store.c modules/schedule_store/files.c modules/schedule_rule/*.c
archive identity modules/identity/identity.c
archive knowledge-graph modules/knowledge/graph_store.c modules/knowledge/host_graph.c
cp vendor/libyaml/License "$out/licenses/libyaml"
cp "${JSON_LICENSE:-$json/licenses/json-c.txt}" "$out/licenses/json-c.txt"
test -s "$out/licenses/json-c.txt"
sed -n '1,/^\*\*\*\*/p' "$sqlite/sqlite3.h" >"$out/licenses/sqlite.txt"
grep -q 'author disclaims copyright' "$out/licenses/sqlite.txt"
cp -R tests/embedded_agent "$out/examples"
cp tests/reusable_agent_host.cpp tests/reusable_agent_host.py tests/worker_transport.c "$out/examples/"
cp scripts/verify-sdk.sh "$out/"
echo "Internal validation only. Incomplete HV-AGENT-1. No distribution." >"$out/INTERNAL"
(cd "$out" && find . -type f ! -path ./SHA256SUMS -print0 | LC_ALL=C sort -z | xargs -0 sha256sum > SHA256SUMS)
