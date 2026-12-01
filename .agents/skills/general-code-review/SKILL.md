---
name: general-code-review
description: Review affected DUNLIN C11 code and tests for concrete correctness defects, needless complexity and missing behavioral regression coverage.
---

# General Code Review — DUNLIN adaptation

Review the requested change and its callers. Base findings on a concrete behavior or
coverage gap. Review requests alone are read-only; implement fixes when already
authorized. See `../SOURCES.md` and the retained MIT license.

## Correctness

- Inspect NULL/length contracts, overflow, buffer limits, tagged values, ownership
  and lifetime. Trace allocation failure and partial initialization through cleanup.
- Check error propagation, descriptors, locks, cancellation and child cleanup.
  Distinguish rejection, failure, cancellation, budget exhaustion and unknown effects.
- For concurrent/persistent paths, inspect races, lease ownership, atomicity, crash
  boundaries and whether recovery might repeat an external side effect.
- Compare C API/ABI, callers, config and docs. Use the fixed DSH/Cordis baseline;
  similar function names do not establish semantic compatibility.

## Simplicity

Reuse helpers where semantics agree. Suggest abstraction only for a concrete benefit,
not because a repetition count was reached. Preserve kernel/platform boundaries.
Avoid unrelated refactors, speculative findings and unnecessary tool installation.

## Tests

- Changed behavior needs appropriate regression evidence, including relevant limits
  and negative outcomes. Check observable results and actual effects.
- Do not mock the tested logic. Deterministic boundary fixtures are useful; real-model,
  OS, timing and concurrency integration retain distinct evidence value.
- Exercise integrated paths where relevant without replacing memory-safety, ownership
  or low-level boundary tests with a successful demo. Avoid implementation-mirroring
  tests when existing behavioral coverage is adequate.
- Missing evidence stays explicit. Prose-only and low-impact reversible edits do not
  require invented runtime tests. Use `dunlin-validation` for applicable checks.

Report severity, location, trigger, expected/observed behavior and a concrete fix.
A real defect or consequential verification gap blocks its associated completion
claim; stylistic preferences must not become blockers.
