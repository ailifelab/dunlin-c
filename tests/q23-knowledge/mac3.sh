#!/bin/bash
set -euo pipefail
umask 077
ulimit -c 0
cd "$(dirname "$0")/../.."
repo=$PWD
case "${1:-}" in cli|service|native|composer|bearer) mode=$1;; *) exit 2;; esac
group=knowledge
if [[ $mode == composer ]]; then group=composer; fi
test=$repo/tests/q23-$group
prefix=mac3-$mode
if [[ $group == composer ]];then prefix=run.mac3-composer;fi
out=$(mktemp -d "$repo/reports/q23/$group/$prefix.XXXXXX")
echo "$out"
products="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug"
bundle="$products/Dunlin Copilot.app/Contents"
bin="$bundle/MacOS"
cli=$bin/dunlin
debug="$bin/Dunlin Copilot.debug.dylib"
lib=$repo/build/q23-e/libdunlin-test.dylib
src=$repo/dunlin-copilot/macos/Sources/DunlinApp
lead=$repo/reports/q23/lead
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export SDKROOT=$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
export MACOSX_DEPLOYMENT_TARGET=26.0
compiler=$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc
export CLANG_MODULE_CACHE_PATH=$out/cache SWIFT_MODULECACHE_PATH=$out/cache
isolate(){
  local wd=$out/excerpt/$1/work
  mkdir -p "$wd"/{tmp,home}
  cd "$wd"
  export HOME=$PWD/home CFFIXED_USER_HOME=$PWD/home TMPDIR=$PWD/tmp/ XDG_CONFIG_HOME=$PWD/home XDG_CACHE_HOME=$PWD/home XDG_DATA_HOME=$PWD/home XDG_STATE_HOME=$PWD/home
}
pin(){
  (cd "$bundle"; grep -E '^[0-9a-f]{64}  ' "$lead/mac3.ready" | shasum -a 256 -c -)
  (cd "$repo"; shasum -a 256 -c "$lead/sdk5.ready")
}
isolate setup
exec >"$out/run.log" 2>&1
set -x
date -u
sw_vers
pin
mkdir "$out/inputs"
cp "$test"/* "$out/inputs/"
if [[ $group == composer ]];then cp "$repo/tests/q23-knowledge/mac3.sh" "$out/inputs/";fi
inputs=("$lead"/{mac3.ready,sdk5.ready,mac3-before.json,mac3-after.json} "$cli" "$debug" "$lib" "$products/Dunlin_Copilot.swiftmodule/arm64-apple-macos.swiftmodule" "$src/../CDesktop/module.modulemap" "$src/Workspace/WorkspaceStore.swift" "$repo/tests/q23-knowledge/mac3.sh")
if [[ $group == knowledge ]];then
  inputs+=("$src"/Knowledge/*.swift "$repo"/{desktop/desktop.c,modules/knowledge/knowledge.c,modules/knowledge/local_index_host.c,modules/knowledge/vector_store.c,dunlin-command/src/desktop_knowledge.inc,reports/q22/4/next/test.py} "$repo"/tests/{cli_desktop_knowledge.py,cli_desktop_graph.py,desktop_fixture_sqlite.py,q22-excerpt/excerpt.py,macos_local_index_host.*,desktop_local_embedding.py,cli_desktop_knowledge_bearer.*})
else
  inputs+=("$src"/Chat/{Composer/ComposerTextView,Composer/ComposerInputPolicy,ChatHTMLView,ChatHTMLDocument,AttachmentStore,MarkdownBlocks,FileDropReader}.swift "$src"/Workspace/{WorkspaceView,ProjectStore}.swift "$src"/Settings/GeneralPreferences.swift)
fi
for f in "$out"/inputs/*;do if [[ -f $test/${f##*/} ]];then inputs+=("$test/${f##*/}");fi;done
shasum -a 256 "${inputs[@]}" >"$out/start.sha"
trap 'r=$?; pin; shasum -a 256 "${inputs[@]}" >"$out/end.sha"; diff "$out"/{start,end}.sha; echo exit=$r' EXIT
python3.12 -IBu - "$repo" "$out/start.sha" <<'PY'
from pathlib import Path
import sys,json
root=Path(sys.argv[1]);lead=root/'reports/q23/lead'
a,b=[json.loads((lead/('mac3-'+s+'.json')).read_text()) for s in ('before','after')]
diff=[k for k in sorted(set(a)|set(b)) if a.get(k)!=b.get(k)]
print('SNAPSHOTS',len(a),len(b),'changes',diff)
assert all(k.startswith('tests/') for k in diff)
n=0
for line in Path(sys.argv[2]).read_text().splitlines():
    h,p=line.split('  ',1)
    p=Path(p).resolve()
    if not p.is_relative_to(root): continue
    k=str(p.relative_to(root))
    if k in a:
        assert a[k]==b[k]==h,k
        n+=1
    elif k.startswith(('modules/','desktop/','dunlin-')): raise AssertionError(k)
print('PASS matched tracked inputs',n)
PY
if [[ $mode == native ]]; then
  # 仅适配本轮隔离目录校验，原宿主与断言保留在输入目录。
  sed "s/mac2-native/mac3-native/g" "$out/inputs/Mac2.swift" > "$out/Mac3.swift"
  shasum -a 256 "$out/Mac3.swift"
  source "$out/inputs/mac3-native.inc"
  exit 0
fi
case "$mode" in
cli)
 for f in cli_desktop_knowledge cli_desktop_graph q22-excerpt/excerpt;do
   isolate "${f##*/}"
   python3.12 -IBu "$repo/tests/$f.py" "$cli" "$lib"
 done
 isolate edit
 sed "s@str(r/'sdkbuild/dunlin')@sys.argv[1]@" "$repo/reports/q22/4/next/test.py" >"$out/edit.py"
 shasum -a 256 "$out/edit.py"
 python3.12 -IBu "$out/edit.py" "$cli";;
*) source "$out/inputs/mac2-$mode.inc";;
esac
