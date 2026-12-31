#!/bin/sh
# 指定本轮独立 Debug 包和测试库，所有写入限定在新建的夹具目录。
set -eu
test "$#" -eq 2
case "$1" in /*.app) APP=$1 ;; *) exit 2;; esac
case "$2" in /*.dylib) L=$2 ;; *) exit 2;; esac
mkdir -p build/desktop
T=$(mktemp -d "$PWD/build/desktop/local-mac-only.XXXXXX")
echo "$T"
mkdir -m700 "$T/home" "$T/tmp"
export HOME="$T/home" TMPDIR="$T/tmp/" PYTHONDONTWRITEBYTECODE=1
P="$APP/Contents/Helpers/Dunlin Project Command.app"
codesign --verify --deep --strict "$APP"
codesign -d --entitlements - --xml "$P" 2>/dev/null | python3 -c 'import sys,plistlib;assert plistlib.loads(sys.stdin.buffer.read())["com.apple.security.app-sandbox"] is True;print("PASS signed sandbox")'
test -z "$(find "$APP" -name 'dunlin-workspace-*')"
nm "$APP/Contents/MacOS/Dunlin Copilot.debug.dylib" > "$T/symbols"
if grep -E 'dc_configure_workspace_guest|workspace_guest_host_|workspace_runner_stage' "$T/symbols";then exit 1;fi
echo 'PASS retired helpers, seals and dispatch absent'
echo 'Owner Codex DEV-03 project command C transport' > "$T/OWNER"
mkdir -p "$T/xcode/Build/Products/Debug"
ln -s "$APP" "$T/xcode/Build/Products/Debug/Dunlin Copilot.app"
ln -s "$L" "$T/worktree-transport.dylib"
python3 -B tests/macos_local_command_transport.py "$T"
D=$(mktemp -d "$T/host.XXXXXX")
B="$D/Probe.app/Contents"
J="$PWD/build/native-deps/macos26"
mkdir -p "$B/MacOS" "$B/Helpers"
mkdir -m700 "$D/data" "$D/project"
cp -R "$APP/Contents/Helpers/Dunlin Project Command.app" "$B/Helpers/"
printf 'const x = 1;\n' > "$D/project/x.js"
printf '%s' "$D/unused" > "$D/data/command-environment-path"
python3 -c 'import plistlib,sys;plistlib.dump(dict(CFBundleIdentifier="org.dunlin.desktop.acceptance",CFBundleExecutable="Probe",CFBundleName="Probe",CFBundlePackageType="APPL"),open(sys.argv[1],"wb"))' "$B/Info.plist"
for name in macos_local_command_route macos_executor_probes_native; do
  cc -Iinclude -Idesktop -I"$J/include" -Wall -Wextra -Werror "tests/$name.c" "$L" "$J/lib/libjson-c.a" -o "$B/MacOS/Probe"
  codesign --force --sign - "$D/Probe.app"
  codesign --verify --strict --deep "$D/Probe.app"
  if [ "$name" = macos_local_command_route ]; then
    "$B/MacOS/Probe" "$D/data" "$D/project"
    test "$(cat "$D/project/proof")" = once
  else
    "$B/MacOS/Probe" local "$D/data" "$D/project"
  fi
done
cc -Iinclude -Idesktop -I"$J/include" tests/approved_workspace_process.c "$L" "$J/lib/libjson-c.a" -o "$D/approved"
"$D/approved" "$D/root" "$D/moved"
