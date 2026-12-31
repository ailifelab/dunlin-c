"$compiler" --version
"$compiler" -parse-as-library -swift-version 5 -target arm64-apple-macosx26.0 -module-cache-path "$CLANG_MODULE_CACHE_PATH" -I "$products" -I "$src/../CDesktop" -Xcc "-I$repo/include" "$out"/inputs/*.swift "$debug" -Xlinker -rpath -Xlinker "$bin" -o "$out/host"
otool -L "$out/host"
shasum -a 256 "$out/host"
result=0
for sub in editor drop rich stress;do
  isolate "$sub"
  "$out/host" --data-dir "$HOME/profiles" "$sub" >"$out/$sub.log" 2>&1 || result=1
done
exit "$result"
