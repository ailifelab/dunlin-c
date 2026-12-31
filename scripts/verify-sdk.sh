#!/bin/sh
# Offline smoke test only. Authenticate the SDK separately before executing.
# Usage: verify-sdk.sh SDK_ROOT NEW_OUTPUT_DIR [SDK_PIN [DSH_ROOT DSH_PIN]]
set -eu
[ "$#" = 2 ] || [ "$#" = 3 ] || [ "$#" = 5 ] || exit 2
dsh=
if [ "$#" = 5 ]; then dsh=$(cd "$4" && pwd -P); fi
sdk=$(cd "$1" && pwd -P)
mkdir -m 700 "$2"
cd "$2"
export HOME="$PWD" TMPDIR="$PWD"
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH LD_LIBRARY_PATH
for name in embedded-agent identity knowledge-graph compact kernel json-c sqlite3; do
    case $name in
        sqlite3) file=libsqlite3.a ;;
        compact) file=libdunlin.a ;;
        json-c) file=libjson-c.a ;;
        *) file=libdunlin-$name.a ;;
    esac
    test -s "$sdk/lib/$file" || { echo "Missing $file" >&2; exit 1; }
done
# Do not execute examples or follow paths supplied by an unverified manifest.
# Inventory the actual tree in the same byte order used by the staging script.
out=$PWD
verify_tree() (
    cd "$1"
    find . ! -type f ! -type d -print -quit >"$out/nonregular"
    test ! -s "$out/nonregular" || { echo 'Non-regular SDK member' >&2; exit 1; }
    digest=$(sha256sum SHA256SUMS)
    digest=${digest%% *}
    if [ "$#" = 2 ]; then
        test "$digest" = "$2" || { echo 'Manifest digest mismatch' >&2; exit 1; }
    else
        echo 'Internal consistency check only. No external manifest digest.' >&2
    fi
    find . -type f ! -path ./SHA256SUMS -print0 >"$out/members"
    LC_ALL=C sort -z "$out/members" >"$out/sorted"
    xargs -0 -r sha256sum <"$out/sorted" >"$out/inventory"
    cmp SHA256SUMS "$out/inventory" || { echo 'Inventory mismatch' >&2; exit 1; }
    echo "Manifest SHA-256 $digest"
)
if [ "$#" = 2 ]; then verify_tree "$sdk"; else verify_tree "$sdk" "$3"; fi
if [ -n "$dsh" ]; then
    # The checked runtime stays immutable. Test only a private, checked copy.
    verify_tree "$dsh" "$5"
    cp -R "$dsh" "$out/runtime"
    verify_tree "$out/runtime" "$5"
    cp -R "$dsh" "$out/candidate"
    verify_tree "$out/candidate" "$5"
fi
platform=$(uname -s)
case $platform in
    Darwin) nm -gU "$sdk"/lib/*.a >symbols ;;
    Linux) nm -g --defined-only "$sdk"/lib/*.a >symbols ;;
    *) echo "Unsupported SDK host" >&2; exit 2 ;;
esac
awk 'NF==3 && $2 ~ /^[TDBR]$/ {print $3}' symbols >definitions
LC_ALL=C sort definitions >ordered
uniq -d ordered >duplicates
test ! -s duplicates || { echo 'Duplicate global definitions' >&2; cat duplicates >&2; exit 1; }
set -x
uname -m
if [ "$platform" = Darwin ]; then sw_vers; else getconf GNU_LIBC_VERSION; fi
# Keep each consumer's archive order explicit. Only system dependencies,
# link-map syntax and binary metadata inspection differ by platform.
link_host() {
    binary=$1
    shift
    if [ "$platform" = Darwin ]; then
        "$@" -lcurl -framework Security -framework CoreFoundation -pthread -lm -Wl,-map,"$binary.map" -o "$binary"
        otool -hvL "$binary"
    else
        "$@" -l:libcurl.so.4 -pthread -lm -Wl,-Map,"$binary.map" -o "$binary"
        readelf -h -d -V "$binary"
    fi
}
cc --version
c++ --version
for lang in c cpp; do
    case $lang in
        c) set -- cc -std=c11 ;;
        cpp) set -- c++ -std=c++11 ;;
    esac
    link_host "$lang" "$@" -I"$sdk/include" -I"$sdk/deps/include" "$sdk/examples/host.$lang" \
        "$sdk/lib/libdunlin-embedded-agent.a" "$sdk/lib/libdunlin-identity.a" \
        "$sdk/lib/libdunlin-knowledge-graph.a" "$sdk/lib/libdunlin.a" \
        "$sdk/lib/libdunlin-kernel.a" "$sdk/lib/libjson-c.a" \
        "$sdk/lib/libsqlite3.a"
    sha256sum "$sdk/examples/host.$lang" "$lang"
    "./$lang"
done

# Exercise the same static archives from outside the build tree. Keep each
# consumer on its own link line to expose undeclared dependencies.
examples="capabilities catalog worker_transport skills switches mcp mcp_catalog delivery file_delivery approval effects events local_action local_action_cpp"
if [ -n "$dsh" ]; then examples="$examples dsh"; fi
for name in $examples; do
    source="$sdk/examples/$name.c"
    # 同一份动作宿主以两种语言独立编译、链接并实跑，状态目录互相隔离。
    if [ "$name" = local_action_cpp ]; then
        source="$sdk/examples/local_action.c"
        set -- c++ -std=c++11 -x c++ "$source" -x none
    else
        set -- cc -std=c11 "$source"
    fi
    set -- "$@" -I"$sdk/include" -I"$sdk/deps/include" "$sdk/lib/libdunlin-embedded-agent.a"
    if [ "$name" = delivery ] || [ "$name" = dsh ]; then set -- "$@" "$sdk/lib/libdunlin-identity.a"; fi
    link_host "$name" "$@" "$sdk/lib/libdunlin.a" \
        "$sdk/lib/libdunlin-kernel.a" "$sdk/lib/libjson-c.a" \
        "$sdk/lib/libsqlite3.a"
    sha256sum "$source" "$name"
    case $name in
        switches|delivery) "./$name" "$PWD/$name.db" ;;
        file_delivery) (mkdir -m 700 delivery-state && cd delivery-state && ../file_delivery) ;;
        local_action|local_action_cpp)
            (mkdir -m 700 "$name-state" && cd "$name-state" && "../$name") ;;
        events) ./events "$PWD/event-state" ;;
        effects) ./effects "$PWD/effect-state" ;;
        dsh) (
            cd "$out/runtime"
            receipt=$(sha256sum receipts.json)
            pin=${receipt%% *}
            target="$out/candidate"
            if [ "$platform" = Darwin ]; then
                node=$(command -v node)
                set -- "$node" "$PWD/worker.mjs" "$pin" --stage "$target" "$node"
            else
                set -- /usr/bin/env "LD_LIBRARY_PATH=$PWD/lib" "$PWD/bin/node" "$PWD/worker.mjs" "$pin" \
                    --stage "$target" /usr/bin/env "LD_LIBRARY_PATH=$target/lib" "$target/bin/node"
            fi
            "$out/dsh" "$@" "$target/worker.mjs" "$pin"
        ) ;;
        *) "./$name" ;;
    esac
done

# The validation drivers use Python 3 and local loopback only.
export NO_PROXY=127.0.0.1,localhost no_proxy=127.0.0.1,localhost
link_host http_retry cc -std=c11 -I"$sdk/include" "$sdk/examples/http_retry.c" \
    "$sdk/lib/libdunlin.a" "$sdk/lib/libjson-c.a"
sha256sum "$sdk/examples/http_retry.c" "$sdk/examples/http_retry.py" http_retry
python3 -B "$sdk/examples/http_retry.py" "$PWD/http_retry"

# The TLS rejection fixture creates a temporary, untrusted certificate.
link_host http_peer cc -std=c11 -I"$sdk/include" "$sdk/examples/http_peer.c" \
    "$sdk/lib/libdunlin-embedded-agent.a" "$sdk/lib/libdunlin.a" "$sdk/lib/libjson-c.a"
sha256sum "$sdk/examples/http_peer.c" "$sdk/examples/http_peer.py" http_peer
python3 -B "$sdk/examples/http_peer.py" "$PWD/http_peer"

# Unchanged e717a6a consumer.
link_host legacy c++ -std=c++17 -I"$sdk/include" "$sdk/examples/reusable_agent_host.cpp" \
    "$sdk/lib/libdunlin-embedded-agent.a" "$sdk/lib/libdunlin.a" \
    "$sdk/lib/libdunlin-kernel.a" "$sdk/lib/libjson-c.a"
sha256sum "$sdk/examples/reusable_agent_host.cpp" "$sdk/examples/reusable_agent_host.py" legacy
python3 -B "$sdk/examples/reusable_agent_host.py" "$PWD/legacy"
