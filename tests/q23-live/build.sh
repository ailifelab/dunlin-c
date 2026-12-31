source tests/q23-live/env.sh
"$swiftc" -sdk "$SDKROOT" -target arm64-apple-macosx26.0 -swift-version 5 -module-cache-path "$d/cache" -parse-as-library -I "${app%/*}" -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$s/Window.swift" "$lib" -Xlinker -rpath -Xlinker "$bin" -o "$d/window"
otool -L "$d/window" | head -4
