set -eu
d=${TMPDIR:?}
s=dunlin-copilot/macos/Sources
find "$s/DunlinApp" -name '*.swift' ! -path '*/App/App.swift' | sort > "$d/sources"
xcrun swiftc -parse-as-library -swift-version 5 -target arm64-apple-macos26.0 -module-cache-path "$d/cache" -j 3 -Onone -whole-module-optimization -num-threads 3 -I "$s/CDesktop" -Xcc -I"$PWD/include" -Xcc -I"$PWD/build/native-deps/macos26/include" @"$d/sources" tests/q23-turns/Turns.swift "$PWD/build/q22-h/libdunlin-test.dylib" -o "$d/Turns2"
