#!/bin/sh
# CLI entry to the same project and Debug product used by Xcode Run.
set -eu
cd "$(dirname "$0")/.."
# 运行中的应用会在每次命令前校验整个签名包。重建期间隔离产物，避免原包短暂失效。
set --
running=0
/usr/bin/pgrep -f '^.*/Dunlin Copilot[.]app/Contents/MacOS/Dunlin Copilot( |$)' >/dev/null || running=$?
if [ "$running" != 1 ]; then
  mkdir -p build
  isolated=$(mktemp -d "$PWD/build/running-debug.XXXXXXXX")
  printf '未能确认 Dunlin 已退出，本次构建使用 %s\n' "$isolated" >&2
  set -- -derivedDataPath "$isolated"
fi
exec xcodebuild "$@" -project dunlin-copilot/macos/DunlinCopilot.xcodeproj \
  -scheme DunlinCopilot -configuration Debug -destination 'platform=macOS,arch=arm64' build
