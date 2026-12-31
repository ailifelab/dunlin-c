set -eu
source tests/q23-live/env.sh
# 每批只使用未占用的目录，避免覆盖失败证据。所有进程串行打开各自的身份根。
out="$r/mac$version/${1:?}"
mkdir -p "$r/mac$version"
mkdir "$out"
exec >"$out/batch.log" 2>&1
echo "Xcode Debug + isolated Swift AppKit"
sw_vers
uname -m
git rev-parse HEAD
identity_hash >"$out/input.sha256"
shasum -a 256 "$s"/* tests/{desktop_live_permissions,desktop_live_collaboration_permissions,desktop_skill_draft_management,desktop_plan_review,desktop_live_goal_permissions,cli_desktop_grants,desktop_fixture_sqlite}.py desktop/{permissions.c,internal.h,temporary_paths.inc} include/dunlin/desktop.h dunlin-copilot/macos/Sources/CDesktop/module.modulemap >>"$out/input.sha256"
nm -gU "$lib" | grep ' _dc_read_macos_preferences$'
nm -gU "$sdk" | grep ' _dc_read_macos_preferences$'
bash "$s/build.sh" >"$out/build.log" 2>&1
bash "$s/pathbuild.sh" >"$out/pathbuild.log" 2>&1
failed=0
run(){
  label=$1
  shift
  echo "BEGIN $label bash $*"
  if bash "$@" >"$out/$label.log" 2>&1; then
    echo "PASS $label"
  else
    echo "FAIL $label $?"
    failed=1
  fi
}
run legacy "$s/test.sh" partial
run switching "$s/identity.sh"
run ordinary "$s/test.sh" chat
run collaboration "$s/test.sh" manual
run retired "$s/test.sh" retired
run paths "$s/pathrun.sh"
run expiry "$s/test.sh" expiry
shasum -a 256 "$d/window" "$d/paths" "$d/identity" "$d/paths.o" "$d/path_types.h" > "$out/hosts.sha256"
shasum -a 256 -c "$out/input.sha256" > "$out/end.log"
exit "$failed"
