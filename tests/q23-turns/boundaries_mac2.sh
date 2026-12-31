#!/bin/bash
# 启动前后核对同一批输入，所有测试实例各自创建身份目录。
set -eu
umask 077
d=${TMPDIR:?}
test "$d" = "$HOME" && test "$d" = "$CFFIXED_USER_HOME"
t=tests/q23-turns
r=reports/q23/turns/mac2
out=$r/$1
mkdir "$out"
exec >"$out/driver.log" 2>&1
set -x
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents"
lib="$PWD/build/q23-c/libdunlin-test.dylib"
(cd "$app" && shasum -c -) <"$r/build/ready.sha256"
shasum -c reports/q23/lead/sdk3.ready "$r/build/app.sha256" "$r/build/hosts.sha256"
shasum -a 256 "$t/extra_mac2.py" "$t/pair.py" "$t/boundaries_mac2.sh" >"$out/tests.sha256"
rc=0
/opt/homebrew/bin/python3.12 -uB "$t/extra_mac2.py" "$app/MacOS/dunlin" "$lib" "$d/NewHost" "${@:2}" >"$out/run.log" 2>&1 || rc=$?
echo "$rc" >"$out/status"
shasum -c "$r/build/app.sha256" "$r/build/hosts.sha256" "$out/tests.sha256" >"$out/check.log"
exit "$rc"
