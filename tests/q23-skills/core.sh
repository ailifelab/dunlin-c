source tests/q23-skills/env.sh
failed=0
for f in desktop_skill_draft_proposal desktop_skill_draft_suggestion desktop_mcp_budget; do
  echo "RUN $f"
  python3 -Bu "tests/$f.py" "$lib" core || { echo "FAIL $f"; failed=1; }
done
exit "$failed"
