source tests/q23-live/env.sh
sed -n '/^typedef struct temporary_path_run temporary_path_run;/,/^\/\* 每个执行根/{ /^\/\* 每个执行根/!p; }' desktop/permissions.c > "$d/path_types.h"
"${swiftc%/*}/clang" -isysroot "$SDKROOT" -mmacosx-version-min=26.0 -std=c11 -D_DARWIN_C_SOURCE -Iinclude -Idesktop -Ibuild/native-deps/macos26/include -I"$d" -c "$s/Paths.c" -o "$d/paths.o"
"$swiftc" -sdk "$SDKROOT" -target arm64-apple-macosx26.0 -swift-version 5 -module-cache-path "$d/cache" -parse-as-library -I "${app%/*}" -I dunlin-copilot/macos/Sources/CDesktop -Xcc -Iinclude "$s/Paths.swift" "$d/paths.o" "$lib" -Xlinker -rpath -Xlinker "$bin" -o "$d/paths"
