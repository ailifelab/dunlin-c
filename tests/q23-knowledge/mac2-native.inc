"$compiler" -parse-as-library -swift-version 5 -target arm64-apple-macosx26.0 -I "$products" -I "$src/../CDesktop" -Xcc "-I$repo/include" "$out/inputs/Mac2.swift" "$debug" -Xlinker -rpath -Xlinker "$bin" -o "$out/host"
otool -L "$out/host"
shasum -a 256 "$out/host"
isolate native
python3.12 -IBu "$test/mac2_native.py" "$cli" "$lib" "$out/host"
