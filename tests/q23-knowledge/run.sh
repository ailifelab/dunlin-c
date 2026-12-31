#!/bin/bash
set -eu
umask 077
cd "$(dirname "$0")/../.."
repo=$PWD
test=$repo/tests/q23-knowledge
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
cli=$app/dunlin
lib=$repo/build/q22-h/libdunlin-test.dylib
src=$repo/dunlin-copilot/macos/Sources/DunlinApp
case "${1:-}" in cli|cross|auth|bearer|swift|graph) ;; *) exit 2;; esac
out=$(mktemp -d "$repo/reports/q23/knowledge/$1.XXXXXX")
echo "$out"
work=$out/excerpt/x/work
mkdir -p "$work"/{home,tmp}
cd "$work"
export HOME=$work/home TMPDIR=$work/tmp
export CFFIXED_USER_HOME=$HOME XDG_CONFIG_HOME=$HOME XDG_CACHE_HOME=$HOME XDG_DATA_HOME=$HOME XDG_STATE_HOME=$HOME CLANG_MODULE_CACHE_PATH=$out/cache SWIFT_MODULECACHE_PATH=$out/cache
export MACOSX_DEPLOYMENT_TARGET=26.0
exec >"$out/run.log" 2>&1
set -x
mkdir "$out/inputs"
cp "$test"/* "$out/inputs/"
date -u
sw_vers
inputs=("$repo/modules/knowledge/knowledge.c" "$repo/modules/knowledge/vector_store.c" "$repo/modules/knowledge/local_index_host.c" "$repo/reports/q22/4/next/test.py" "$cli" "$lib" "$app/Dunlin Copilot.debug.dylib" "$test"/* "$repo"/tests/{cli_desktop_knowledge.py,cli_desktop_graph.py,desktop_fixture_sqlite.py,q22-excerpt/excerpt.py,macos_local_index_host.*,desktop_local_embedding.py} "$src"/Workspace/WorkspaceStore.swift "$src"/Knowledge/*.swift "$src"/../CDesktop/module.modulemap)
shasum -a 256 "${inputs[@]}" >"$out/start.sha"
trap 'r=$?; shasum -a 256 "${inputs[@]}" >"$out/end.sha"; diff "$out/"{start,end}.sha; echo exit=$r' EXIT
case "$1" in
bearer)
 obj=$repo/build/desktop/xcode-Debug
 owner=$repo/dunlin-command/src/desktop_owner_macos.m
 fixture=$repo/tests/cli_desktop_knowledge_bearer
 objects=("$obj"/dunlin-command/src/{desktop_owner,desktop_providers,input,main,policy,view}.o "$obj"/libdunlin{,-kernel,-desktop}.a)
 shasum -a 256 "$owner" "$fixture".{c,py} "${objects[@]}" >"$out/link.sha"
 cc -fobjc-arc -I"$repo/include" -Dcli_desktop_owner_macos_embedding_load=unused_embedding_load -c "$owner" -o "$out/owner.o"
 cc -c "$fixture.c" -o "$out/stub.o"
 cc "$out/owner.o" "$out/stub.o" "${objects[@]}" "$lib" -ledit -lsqlite3 -lxml2 -liconv -lcurl -lz -framework LocalAuthentication -framework Foundation -framework CoreServices -framework Security -framework SystemConfiguration -framework ImageIO -framework CoreGraphics -o "$out/fixture-cli"
 sed -e '/^def link(base):/,/^def exercise(base, server):/{ /^def exercise(base, server):/!d; }' -e '/^    link(base)$/d' "$fixture.py" >"$out/bearer.py"
 shasum -a 256 "$out/fixture-cli" "$out/bearer.py"
 PYTHONPATH="$repo/tests" python3.12 -Bu "$out/bearer.py" "$out/fixture-cli" "$lib"
 shasum -a 256 -c "$out/link.sha";;
cli)
 for f in cli_desktop_knowledge cli_desktop_graph q22-excerpt/excerpt;do
 python3.12 -IBu "$repo/tests/$f.py" "$cli" "$lib"
 done;;
swift|cross|auth|graph)
 python3.12 -IB "$test/extract.py" "$src" "$out"
 link=("$lib")
 if [[ $1 = graph ]];then
   sdk=$repo/build/desktop/xcode-Debug
   deps=$repo/build/native-deps/macos26
   libs=("$sdk"/libdunlin{,-kernel,-desktop}.a "$deps"/lib/libjson-c.a "$deps"/lib/libcrypto.a)
   objects=("$sdk/modules/terminal_display/display.o" "$sdk"/dunlin-command/src/{desktop_owner,desktop_owner_macos,input,main,policy,view}.o)
   sources=("$repo/desktop/desktop.c" "$repo/dunlin-command/src/desktop_providers.c" "$repo/dunlin-command/src/desktop_knowledge.inc")
   shasum -a 256 "${libs[@]}" "${objects[@]}" "${sources[@]}" > "$out/link.sha"
   flags=(-std=c11 -D_DARWIN_C_SOURCE -Wall -Wextra -Werror=deprecated-declarations -I"$repo/include" -I"$deps/include")
   cc "${flags[@]}" -DDUNLIN_WITH_DSH -I"$repo/vendor/libyaml/include" -include "$repo/modules/config_yaml/build_config.h" -c "${sources[0]}" -o "$out/desktop.o"
   cc "${flags[@]}" -DDUNLIN_CLI_DESKTOP_SDK -c "${sources[1]}" -o "$out/commands.o"
   cc -std=c11 -Wall -Wextra -Werror -I"$repo/include" -I"$deps/include" -c "$repo/modules/knowledge/knowledge.c" -o "$out/knowledge.o"
   link=("$out/desktop.o" "$out/knowledge.o" "${libs[@]}" -lsqlite3 -lxml2 -liconv -lcurl -lz -framework LocalAuthentication -framework Foundation -framework CoreServices -framework Security -framework SystemConfiguration -framework ImageIO -framework CoreGraphics)
 fi
 common=(-swift-version 5 -I "$src/../CDesktop" -Xcc "-I$repo/include" "$out/Base.swift" "$src/Knowledge/LocalIndexWorker.swift" "${link[@]}")
 swiftc "${common[@]}" "$src/Knowledge/KnowledgeSource.swift" "$out/Probe.swift" -o "$out/probe"
 shasum -a 256 "$out"/*.swift "$out/probe"
 if [[ $1 = swift ]];then
   swiftc "${common[@]}" "$repo/tests/macos_local_index_host.swift" -o "$out/worker"
   shasum -a 256 "$out/worker"
   sed "s@str(r/'sdkbuild/dunlin')@sys.argv[1]@" "$repo/reports/q22/4/next/test.py" >"$out/edit.py"
   shasum -a 256 "$out/edit.py"
   python3.12 -IBu "$out/edit.py" "$cli"
   python3.12 -Bu "$repo/tests/macos_local_index_host.py" "$lib" "$out/worker"
 fi
 if [[ $1 = graph ]];then
   shasum -a 256 -c "$out/link.sha"
   nm -gU "$out/probe" | grep -E ' _dc_(knowledge_request|identity_knowledge_call)$'
   cc "$out/commands.o" "${objects[@]}" "${link[@]}" -ledit -o "$out/dunlin"
   shasum -a 256 "$out/dunlin" "$out"/*.o
   python3.12 -IBu "$repo/tests/cli_desktop_graph.py" "$out/dunlin" "$lib"
   python3.12 -IBu "$test/graph.py" "$out/dunlin" "$lib" "$out/probe" "$cli"
   shasum -a 256 -c "$out/link.sha"
 elif [[ $1 = auth ]];then
   python3.12 -IBu "$test/auth.py" "$cli" "$lib" "$out/probe"
 elif [[ $1 = cross ]];then
   rc=0
   for mode in docs memory index; do
     mkdir -p "$out/excerpt/$mode/work"
     cd "$out/excerpt/$mode/work"
     mkdir home tmp
     export HOME=$PWD/home TMPDIR=$PWD/tmp CFFIXED_USER_HOME=$PWD/home XDG_CONFIG_HOME=$PWD/home XDG_CACHE_HOME=$PWD/home XDG_DATA_HOME=$PWD/home XDG_STATE_HOME=$PWD/home
     python3.12 -IBu "$test/cross.py" "$cli" "$lib" "$out/probe" "$mode" || rc=1
   done
   exit "$rc"
 fi;;
*) exit 2;;
esac
