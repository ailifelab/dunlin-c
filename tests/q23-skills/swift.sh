source tests/q23-skills/env.sh
dev=/Applications/Xcode.app/Contents/Developer
python3 -IB "$d/extract.py" > "$t/main.swift"
cat "$d/actions.swift" >>"$t/main.swift"
shasum -a 256 "$t/main.swift"
export SDKROOT="$dev/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"
"$dev/Toolchains/XcodeDefault.xctoolchain/usr/bin/swiftc" -swift-version 5 -module-cache-path "$t/cache" -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$t/main.swift" "$lib" -o "$t/host"
shasum -a 256 "$t/host"
python3 -IBu "$d/cross.py" "$cli" "$lib" "$t/host" "$@"
