source tests/q23-skills/env.sh
src=dunlin-copilot/macos/Sources
f="$src/DunlinApp/Extensions/MCPSettingsView.swift"
shasum -a 256 "$f"
dev=/Applications/Xcode.app/Contents/Developer
"$dev/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc" -frontend -typecheck -external-plugin-path "$dev/Platforms/MacOSX.platform/Developer/usr/lib/swift/host/plugins#$dev/Platforms/MacOSX.platform/Developer/usr/bin/swift-plugin-server" -plugin-path "$dev/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/host/plugins" -sdk "$dev/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk" -swift-version 5 -target arm64-apple-macosx26.0 -D DEBUG -I "$src/CDesktop" -Xcc -Iinclude -module-cache-path "$t/cache" -primary-file "$f" $(find "$src/DunlinApp" -name '*.swift' ! -path "$f")
echo PASS
