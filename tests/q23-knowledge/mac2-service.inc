python3.12 -IB "$test/extract.py" "$src" "$out"
common=(-swift-version 5 -I "$src/../CDesktop" -Xcc "-I$repo/include" "$out/Base.swift" "$src/Knowledge/LocalIndexWorker.swift" "$lib")
"$compiler" "${common[@]}" "$src/Knowledge/KnowledgeSource.swift" "$out/Probe.swift" -o "$out/probe"
"$compiler" "${common[@]}" "$repo/tests/macos_local_index_host.swift" -o "$out/worker"
shasum -a 256 "$out"/*.swift "$out/probe" "$out/worker"
python3.12 -Bu "$repo/tests/macos_local_index_host.py" "$lib" "$out/worker"
for item in docs memory index;do
 isolate "$item"
 python3.12 -IBu "$test/cross.py" "$cli" "$lib" "$out/probe" "$item"
done
isolate auth
python3.12 -IBu "$test/auth.py" "$cli" "$lib" "$out/probe"
isolate graph
python3.12 -IBu "$test/graph.py" "$cli" "$lib" "$out/probe" "$cli"
