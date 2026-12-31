source tests/q23-live/env.sh
ulimit -c 0
identity_hash
"$swiftc" -D "$prefs_flag" -sdk "$SDKROOT" -target arm64-apple-macosx26.0 -swift-version 5 -module-cache-path "$d/cache" -parse-as-library -I "${app%/*}" -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$s/Identity.swift" "$lib" -Xlinker -rpath -Xlinker "$bin" -o "$d/identity"
"$py" -Bu "$s/identity.py" "$cli" "$sdk" "$d/identity"
identity_hash
