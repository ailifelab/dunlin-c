#!/bin/bash
# 每次使用新证据目录；构建与运行只写本轮私有状态。
set -eu
umask 077
stage=$1
dest=reports/q23/turns/$2
mkdir "$dest"
d=${TMPDIR:?}
test "$HOME" = "$d" && test "$CFFIXED_USER_HOME" = "$d" && test "$d" != /tmp || exit 3
test -f reports/q23/lead/mac2.ready && test -f reports/q23/lead/sdk3.ready || exit 4
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
cli="$app/dunlin"
lib="$PWD/build/q23-c/libdunlin-test.dylib"
grep -E '^[0-9a-f]{64}  ' reports/q23/lead/mac2.ready >"$dest/ready.sha256"
test "$(wc -l < "$dest/ready.sha256")" -eq 4
(cd "$app/.." && shasum -c -) <"$dest/ready.sha256" >"$dest/pinned.log"
shasum -c reports/q23/lead/sdk3.ready >>"$dest/pinned.log"
py=/opt/homebrew/bin/python3.12
t=tests/q23-turns
s=dunlin-copilot/macos/Sources
shasum -a 256 "$cli" "$app/Dunlin Copilot" "$app/Dunlin Copilot.debug.dylib" "$lib" reports/q23/lead/{mac2,sdk3}.ready >"$dest/app.sha256"
if [[ $stage == build ]];then find "$s/DunlinApp" -name '*.swift' ! -path '*/App/App.swift' | sort > "$d/sources";fi
shasum -a 256 $(cat "$d/sources") "$t"/*.swift "$t"/*.py "$t"/*.sh tests/cli_desktop_{turn_inputs,unbound_owner,catalog,dialog,controls,saved_permissions,workspace_plus}.py tests/desktop_fixture_sqlite.py modules/native_task_service/{turn.h,service.c} desktop/desktop.c modules/context/compaction.c dunlin-command/src/{main.c,desktop_turn.inc,desktop_providers.c} >"$dest/sources.sha256"
exec > "$dest/driver.log" 2>&1
set -x
export NO_PROXY=127.0.0.1 no_proxy=127.0.0.1
check(){
  local name=$1
  shift
  local rc=0
  "$@" >"$dest/$name.log" 2>&1 || rc=$?
  printf '%s %s\n' "$name" "$rc" >>"$dest/status"
}
if [[ $stage == build ]]; then
  args=(-parse-as-library -swift-version 5 -target arm64-apple-macos26.0 -module-cache-path "$d/cache" -I "$s/CDesktop" -Xcc -I"$PWD/include" -Xcc -I"$PWD/build/native-deps/macos26/include")
  check foreign xcrun swiftc "${args[@]}" "$s/DunlinApp/Settings/CommandRequestRead.swift" "$t/Foreign.swift" "$lib" -o "$d/ForeignNew"
  check host xcrun swiftc "${args[@]}" -j 3 -Onone -whole-module-optimization -num-threads 3 @"$d/sources" "$t/Turns.swift" "$lib" -o "$d/NewHost"
  shasum -a 256 "$d/ForeignNew" "$d/NewHost" > "$dest/hosts.sha256"
elif [[ $stage == cli ]];then
  check help "$cli" --help
  for name in turn_inputs dialog catalog;do
    check "$name" "$py" -uB "tests/cli_desktop_$name.py" "$cli" "$lib"
  done
  check resume "$py" -uB tests/cli_desktop_unbound_owner.py "$lib" "$cli"
elif [[ $stage == pair ]];then
  export FOREIGN_HOST="$d/ForeignNew"
  shasum -a 256 "$d/ForeignNew" "$d/NewHost" > "$dest/hosts.sha256"
  for mode in cli gui;do
    check "$mode" env SKIP_B04=1 "$py" -uB "$t/pair.py" "$cli" "$lib" "$d/NewHost" "$mode"
    check "$mode-b04" env ONLY_B04=1 "$py" -uB "$t/pair.py" "$cli" "$lib" "$d/NewHost" "$mode"
  done
  check legacy "$py" -uB "$t/legacy.py" "$cli" "$lib" "$d/NewHost"
  check delivery "$py" -uB "$t/delivery.py" "$cli" "$lib" "$d/NewHost" cli gui
  check compatibility "$py" -uB "$t/compat.py" "$cli" "$lib" "$d/NewHost" cli gui
else exit 5;fi
shasum -c "$dest/app.sha256" "$dest/sources.sha256" >"$dest/verify.log"
