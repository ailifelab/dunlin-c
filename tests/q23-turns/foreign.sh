set -eu
s=dunlin-copilot/macos/Sources
xcrun swiftc -parse-as-library -swift-version 5 -target arm64-apple-macos26.0 -module-cache-path "$TMPDIR/cache" -I "$s/CDesktop" -Xcc -I"$PWD/include" -Xcc -I"$PWD/build/native-deps/macos26/include" "$s/DunlinApp/Settings/CommandRequestRead.swift" tests/q23-turns/Foreign.swift "$PWD/build/q22-h/libdunlin-test.dylib" -o "$TMPDIR/Foreign"
