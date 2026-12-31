 obj=$repo/build/desktop/xcode-Debug
 owner=$repo/dunlin-command/src/desktop_owner_macos.m
 fixture=$repo/tests/cli_desktop_knowledge_bearer
 objects=("$obj"/dunlin-command/src/{desktop_owner,desktop_providers,input,main,policy,view}.o "$obj"/libdunlin{,-kernel,-desktop}.a)
 shasum -a 256 "$owner" "$fixture".{c,py} "${objects[@]}" >"$out/link.sha"
 cc -fobjc-arc -I"$repo/include" -Dcli_desktop_owner_macos_embedding_load=unused_embedding_load -c "$owner" -o "$out/owner.o"
 cc -c "$fixture.c" -o "$out/stub.o"
 cc "$out/owner.o" "$out/stub.o" "${objects[@]}" "$lib" -ledit -lsqlite3 -lxml2 -liconv -lcurl -lz -framework LocalAuthentication -framework Foundation -framework CoreServices -framework Security -framework SystemConfiguration -framework ImageIO -framework CoreGraphics -o "$out/fixture-cli"
 sed -e '/^def link(base):/,/^def exercise(base, server):/{ /^def exercise(base, server):/!d; }' -e '/^    link(base)$/d' "$fixture.py" >"$out/bearer.py"
 shasum -a 256 "$out/fixture-cli" "$out/bearer.py"
 PYTHONPATH="$repo/tests" python3.12 -Bu "$out/bearer.py" "$out/fixture-cli" "$lib"
 shasum -a 256 -c "$out/link.sha"
