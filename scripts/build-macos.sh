#!/bin/sh
# CLI entry to the same project and Debug product used by Xcode Run.
set -eu
cd "$(dirname "$0")/.."
exec xcodebuild -project dunlin-copilot/macos/DunlinCopilot.xcodeproj \
  -scheme DunlinCopilot -configuration Debug -destination 'platform=macOS,arch=arm64' build
