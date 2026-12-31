set -eu
source tests/q23-live/env.sh
out="$r/mac$version/${1:?}"
mkdir "$out"
exec > "$out/run.log" 2>&1
identity_hash > "$out/input.sha256"
shasum -a 256 "$s"/* tests/{desktop_live_permissions,desktop_live_collaboration_permissions,desktop_skill_draft_management,desktop_plan_review,desktop_live_goal_permissions}.py >> "$out/input.sha256"
bash "$s/build.sh" >"$out/build.log" 2>&1
shasum -a 256 "$d/window" > "$out/host.sha256"
failed=0
for scenario in presented late; do
  echo "BEGIN $scenario"
  if bash "$s/test.sh" "$scenario" > "$out/$scenario.log" 2>&1; then
    echo "PASS $scenario"
  else
    echo "FAIL $scenario $?"
    failed=1
  fi
done
shasum -a 256 -c "$out/input.sha256" >"$out/end.log"
exit "$failed"
