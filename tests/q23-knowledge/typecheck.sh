#!/bin/bash
set -eu
umask 077
cd "$(dirname "$0")/../.."
dir=$(mktemp -d "$PWD/reports/q23/knowledge/check.XXXXXX")
echo "$dir"
mkdir "$dir"/{home,tmp}
export HOME="$dir/home" CFFIXED_USER_HOME="$dir/home" TMPDIR="$dir/tmp/" CLANG_MODULE_CACHE_PATH="$dir/cache" SWIFT_MODULECACHE_PATH="$dir/cache"
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export SDKROOT=$DEVELOPER_DIR/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
products="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug"
src=$PWD/dunlin-copilot/macos/Sources/DunlinApp/Knowledge
exec >"$dir/log" 2>&1
set -x
date -u
items=("$products/Dunlin_Copilot.swiftmodule/arm64-apple-macos.swiftmodule" "$src"/{KnowledgeView,LocalIndexControls}.swift "$0")
shasum -a 256 "${items[@]}" >"$dir/before.sha"
trap 'rc=$?; shasum -a 256 "${items[@]}" >"$dir/after.sha"; diff "$dir"/{before,after}.sha; echo exit=$rc' EXIT
for file in KnowledgeView LocalIndexControls; do
  # 既有 WorkspaceStore 属性的类型来自原模块，避免在不同模块中重复定义同名值类型。
  { echo '@testable import Dunlin_Copilot'; sed '/^struct MemorySelection:Identifiable {/,/^}/d' "$src/$file.swift"; } >"$dir/$file.swift"
done
"$DEVELOPER_DIR/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc" -swift-version 5 -target arm64-apple-macosx26.0 -typecheck -I "$products" -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$dir"/*.swift
