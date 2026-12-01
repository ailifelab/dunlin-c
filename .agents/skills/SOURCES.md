# DUNLIN project skill provenance

Configured 2026-11-04. These are reviewed project adaptations, not automatic upstream
mirrors. No upstream installer or downloaded executable was run. Only the local
development gate uses executable code, authored for this project with Python stdlib.

## old-coder

- User-identified upstream: https://github.com/AmazingAng/old-coder
- Public text reviewed read-only: https://raw.githubusercontent.com/AmazingAng/old-coder/main/skills/old-coder/SKILL.md
- License reviewed: https://raw.githubusercontent.com/AmazingAng/old-coder/main/LICENSE
- MIT, Copyright (c) 2026 amazingang; retained in `old-coder/LICENSE`.
- No verified old-coder installation found in the inspected local skill locations.
  The reviewed source was the public main-branch text; a commit could not be resolved
  through the read-only browser. Do not describe this adaptation as commit-pinned.
- Retained specification, regression, evidence and checker-negative-control principles.
  Project adaptation omits blanket approval loops, Git/commit/worktree requirements,
  arbitrary coverage/mutation targets, new tooling and full-suite runs for prose edits.
  It does not claim upstream's optional independent-verification protocol was executed.

## general-code-review

- Fixed local upstream copy: `/Users/sherard/workspace/ailifelab/FrameDir/.agents/skills/general-code-review/SKILL.md`
- Source record: `/Users/sherard/workspace/ailifelab/FrameDir/.agents/SOURCES.md`
- Upstream: https://github.com/lucasfcosta/backpressured/tree/1487004ae744199761c0562a4c695d6a1872d3a9/skills/general-code-review
- Local upstream SKILL SHA-256: `a0ab8abfd69d7f5ab4d69c2a3b9a19cf90e4814e0f2548de9e04fefce0fb8975`.
- Local LICENSE SHA-256: `754bfd0e988bf423baf23b2dcc6c15cf24d3e9b658b5be5fc4d5de8097267be9`.
- MIT, Copyright (c) 2026 Lucas Fernandes da Costa; exact local license retained.
- RidgeCall's standalone adaptation was also reviewed (SHA-256
  `dfab9ed1ee72866e4b7fc962562f1c63a838c1e2f68672db99dbd8c07f3d1691`).
  Its source record has a download date, not a commit; do not attribute its edits to
  the fixed upstream commit above.
- DUNLIN adaptation retains correctness/simplicity/behavioral coverage review, uses C11
  examples, removes external skill dependencies and avoids mechanical test/refactor rules.

## dunlin-validation

Project-authored instructions and references. Grounded in the existing Makefile,
test scripts, baseline and acceptance reports. No runtime dependencies or lifecycle
hooks added. Skill structure checks do not verify the runtime or guarantee fewer bugs.

Updates require reviewing the changed text, keeping license/provenance intact and
verifying instructions against current commands. Do not fetch floating updates or
execute installation scripts automatically.
