#!/bin/bash
set -euo pipefail
umask 077
ulimit -c 0
cd "$(dirname "$0")/../.."
test=$PWD/tests/q23-composer
report=$PWD/reports/q23/composer
out=$(mktemp -d "$report/run.XXXXXX")
echo "$out"
products="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug"
bin="$products/Dunlin Copilot.app/Contents/MacOS"
lib="$bin/Dunlin Copilot.debug.dylib"
src=$PWD/dunlin-copilot/macos/Sources/DunlinApp
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export SDKROOT=$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
export CLANG_MODULE_CACHE_PATH=$report/.modules SWIFT_MODULECACHE_PATH=$report/.modules
isolate(){
  mkdir -p "$1"/{home,tmp}
  export HOME=$1/home CFFIXED_USER_HOME=$1/home TMPDIR=$1/tmp/ XDG_CONFIG_HOME=$1/home XDG_DATA_HOME=$1/home XDG_STATE_HOME=$1/home XDG_CACHE_HOME=$1/home
}
isolate "$out"
exec >"$out/run.log" 2>&1
set -x
date -u
sw_vers
mkdir "$out/inputs"
cp "$test"/* "$out/inputs/"
inputs=("$lib" "$products/Dunlin_Copilot.swiftmodule/arm64-apple-macos.swiftmodule" "$test"/* "$src"/Chat/{Composer/ComposerTextView,Composer/ComposerInputPolicy,ChatHTMLView,ChatHTMLDocument,AttachmentStore,MarkdownBlocks}.swift "$src"/{Settings/GeneralPreferences,Workspace/WorkspaceView,Workspace/WorkspaceStore,Workspace/ProjectStore}.swift "$src"/../CDesktop/module.modulemap "$src/Chat/FileDropReader.swift")
shasum -a 256 "${inputs[@]}" >"$out/start.sha"
trap 'rc=$?; shasum -a 256 "${inputs[@]}" >"$out/end.sha"; diff "$out"/{start,end}.sha; echo exit=$rc' EXIT
if [[ ${1:-} == --source ]];then
  shift
  # 只把生产视图编入独立宿主，其他类型仍来自原包。
  { echo '@testable import Dunlin_Copilot'; cat "$src/Chat/ChatHTMLView.swift"; } > "$out/inputs/ChatHTMLView.swift"
  shasum -a 256 "$out/inputs/ChatHTMLView.swift"
fi
compiler=$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc
"$compiler" --version
"$compiler" -parse-as-library -swift-version 5 -target arm64-apple-macosx26.0 -module-cache-path "$CLANG_MODULE_CACHE_PATH" -I "$products" -I "$src/../CDesktop" -Xcc -Iinclude "$out"/inputs/*.swift "$lib" -Xlinker -rpath -Xlinker "$bin" -o "$out/host"
otool -L "$out/host"
shasum -a 256 "$out/host"
result=0
if [[ $# = 0 ]]; then set -- editor drop rich; fi
for mode in "$@"; do
  case "$mode" in editor|drop|rich|stress) ;; *) exit 2;; esac
  isolate "$out/$mode"
  cd "$out/$mode"
  "$out/host" --data-dir "$HOME/profiles" "$mode" >"$out/$mode.log" 2>&1 || result=1
done
exit "$result"
