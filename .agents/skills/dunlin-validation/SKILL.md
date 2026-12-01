---
name: dunlin-validation
description: Plan and verify DUNLIN C11 runtime changes, regressions, platform coverage and evidence-backed completion using existing tests and the requirement ledger.
---

# DUNLIN validation

Read project `AGENTS.md`. This skill targets the C runtime; it does not impose
Swift, browser, screenshot or device-rotation tests on runtime changes.

1. Read the affected implementation and tests. Record observable acceptance and
   relevant negative conditions in `validation/requirements.json`. Keep the larger
   requirement open when only a subset is being fixed.
2. Select applicable checks from [the test matrix](references/test-matrix.md).
   Separate mocks, real models, OS/ABI and device evidence. Use local `old-coder`
   for substantial or risky changes; describe actual failure modes.
3. Reproduce behavior defects, then fix and verify them. Tests should observe
   contracts and effects, including errors and cleanup. Do not mock the tested logic.
   Broaden regressions when shared behavior changes. Prose-only edits need
   structure/link/rule checks, not runtime launches.
4. Coordinate environment ownership and output paths before testing. Keep test HOME,
   config, sessions and evidence isolated. Never reset user sessions, start another
   model to evade ownership, change live networking or auto-approve tool commands.
5. Record actual results using [the evidence format](references/evidence-format.md).
   Include inputs/artifacts, environment, command, evidence hashes and limits.
   Preserve failures. An older report is not a current pass without reviewing its
   tested inputs and applicability. Use `general-code-review` for focused review of
   substantive changes; avoid unnecessary repeated reviews.
6. Run the metadata checker for the claimed scope and inspect its underlying
   evidence. Report the verified subset and remaining gaps. Passing metadata cannot
   establish behavioral truth or completeness of the requirement inventory.

These project adaptations preserve existing user authorization. They do not add
blanket approval loops, installations, thresholds or production access.
