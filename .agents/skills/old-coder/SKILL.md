---
name: old-coder
description: Apply an evidence-first workflow to substantial or risky DUNLIN changes by connecting acceptance criteria, regression tests and observed results.
---

# Old Coder — DUNLIN adaptation

This is a scoped adaptation, not an unmodified upstream installation. See
`../SOURCES.md` and the retained MIT license.

- Specify observable behavior, negative constraints and applicable checks before
  implementation. Record changes to acceptance instead of silently moving the goal.
- For bugs, observe a reproducing test fail, make the appropriate fix and verify it.
  Disclose when a reproducing run was unavailable.
- Preserve behavioral assertions during refactoring. Explain contract corrections;
  never weaken a test to hide a failure.
- Scale validation to actual risk. Regression, integration, memory safety, fault
  injection and realistic execution address different failure modes. Do not impose
  blanket coverage percentages, mutation quotas or new dependencies.
- Exercise new checkers with known-bad inputs. A green checker cannot authenticate
  its own completeness or prove that the specification captures every requirement.
- Report reproducible commands, tested input identity, observed results and omissions.
  Failures and unverified conditions remain visible.

`dunlin-validation` owns project commands and evidence format. Respect existing
authorization; this adaptation adds no approval loop, Git initialization, commit
cadence, mandatory isolation clone or automatic installation.
