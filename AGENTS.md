# Dunlin C development and validation

## Confirmed product decisions (do not reverse without an explicit user change)

| ID | Decision | Consequence |
| --- | --- | --- |
| D1 | The macOS command child keeps its App Sandbox. The main app is not sandboxed. | This is deliberate, not a gap. Never propose removing the sandbox to make a command run; check helper signing and bundling first. |
| D2 | ROS2 and Bluetooth reach hardware through a broker plugin, never directly. | Bridge processes run outside the agent sandbox; the agent sees only a narrow tool interface. Do not put ROS2 inside the sandbox and do not let tool code touch device IO. |
| D3 | Family routing is a reserved shell only. `modules/identity.members` stays and is marked reserved. | No routing implementation on any platform except the future robot platform. This stage covers multi-user identity switching only. |

Scope for the current stage: macOS only. Linux, Windows and ESP32 are frozen —
no code changes and no new validation for them.

Do not research dedicated UID/GID pools, `SMAppService` daemons, root brokers,
sandbox extensions, kernel reclamation or `kill(-1)` semantics. That line of
work produced a report with no deliverable and stalled the goal once already.
When something cannot be verified, mark it unverified and state the missing
condition instead.

Never restore files with `git checkout`/`revert`/`reset`, never rewrite existing
guards wholesale, and never loosen assertions to make a test pass. Frozen
symbols are listed in `.agents/AI-MEMORY.md`; a necessary change there requires
a written exception and a stop for confirmation.

See `docs/architecture-vision.md` for the current layer boundaries and
`.agents/AI-MEMORY.md` for open items.

Dunlin C contains the C11 Dunlin Compact runtime, Dunlin Command shell and
platform-specific Dunlin Copilot clients. Public compact interfaces live in
`include/dunlin/compact`. The user explicitly removed previous-name compatibility:
use the current names throughout source, configuration and build artifacts.
This directory is not the 爱物工造 website. The approved native macOS client lives
only in `dunlin-copilot/macos/Sources/`; shared C desktop services live in `desktop/` and independent
modules in `modules/`. Preserve the kernel / plugin / platform / CLI separation and
the shared C API described in `docs/runtime.md`. SwiftUI must not enter C kernel or
plugin implementation. See `docs/desktop.md` for the current desktop scope.

## Source layout

| Location | Responsibility |
| --- | --- |
| `include/dunlin/` | Public C and C++ consumer headers. Compact APIs are under `compact/`; C declarations use C++ linkage guards. |
| `dunlin-compact/kernel/` | C11 microkernel, services, scopes and events. |
| `dunlin-compact/runtime/` | Runtime composition, profiles, configuration and session lifecycle. |
| `dunlin-compact/plugins/agent/`, `plugins/model/` | Agent Loop and provider protocol adapters. |
| `dunlin-compact/platform/` | OS adapters, process/network/storage services and platform integrations. |
| `modules/<component>/`, `desktop/` | Reusable C components and shared desktop orchestration. |
| `dunlin-command/src/`, `dunlin-copilot/<platform>/` | Command entry point and separate native clients. |
| `tests/`, `scripts/`, `docs/`, `vendor/` | Validation, build automation, specifications and pinned third-party source. |

Keep private headers beside their implementations and import public headers
through `dunlin/…`. Update Make, CMake and platform build manifests together for
source moves. The macOS project owns its configuration and resources, and its
synchronized `Sources/DunlinApp` groups follow feature ownership.
`Sources/CDesktop` imports the canonical public C headers. See the [macOS
layout](dunlin-copilot/macos/README.md). Shared-core tests alone do not establish
native client coverage.

## Reusable components and Wangzai integration

- Put shared behavior in independent C components under `modules/`, with public
  contracts under `include/dunlin/`. Keep the Agent loop and provider/model
  configuration authoritative across GUI, Command and future hosts. Do not create
  a second implementation or export configuration/secrets to bridge frontends.
- Generic components must not import SwiftUI, AppKit, Qt, native vault APIs or
  product-specific paths. Inject data roots, namespaces, credentials, transport,
  clock, approvals and other required host capabilities through explicit interfaces.
  Avoid hidden singletons and reads of product environment/default directories.
- Keep provider-specific authentication/protocol behavior in optional plugins;
  native vaults, windows, IPC endpoints and event rendering belong in host/platform
  adapters. State the component's actual dependencies and supported environments;
  a POSIX adapter is not an embedded/Windows implementation.
- Public interfaces must document ownership, borrowed lifetimes, errors and
  threading. C APIs consumed by C++ hosts need `extern "C"` guards. Preserve
  single-writer leases, cancellation, no-replay recovery and per-effect approval
  across adapters; never treat UI/progress messages as authorization.
- For substantial shared changes, run an independent host against unchanged
  component sources, with injected host settings and without linking the Dunlin
  app. Wangzai reuse should require host/plugin adapters, not edits inside copied
  components. Record any remaining coupling and actual integration gaps. See
  `docs/reusable-components.md` for the current component map and scoped check.

## Current release scope

- The current release target is usable macOS and Ubuntu 18.04 / 24.04 desktop
  clients, excluding AI voice and video calls. See `docs/release-scope.md` for
  supported architectures, acceptance flows and remaining release gates.
- Keep other product requirements in the ledger, but do not make Windows, ESP32,
  full upstream DSH parity or experimental calls implicit blockers for this release.
  Non-call features exposed by the shipped desktop client still need acceptance.

## Build, test and cache retention

- The current working tree on `main` is the development source. Open
  `dunlin-copilot/macos/DunlinCopilot.xcodeproj` and Run the shared
  `DunlinCopilot` scheme on My Mac. `scripts/build-macos.sh` builds the same
  Debug target in the same DerivedData. Run keeps the existing app identity and
  data root. Release only selects compiler settings for the same target.
- Keep source history and rollback in Git. Keep one current normal Xcode product.
  Create isolated verification outputs only for a concrete check and remove them
  when the evidence is preserved. `CURRENT-VERSION.json` documents the source
  entry and externally published component SDKs.
- Treat storage cleanup as part of every build/test task, including failed or
  interrupted runs. Use one task-owned temporary output/data directory, record its
  owner and purpose, and clean it at completion or the next resumption. Do not keep
  a new full source/build/app copy for every attempt.
- Keep reproducible evidence and independently used SDKs. Prefer source hashes,
  logs and compact observations over duplicate apps and build trees. Superseded
  artifacts may be removed after verifying the evidence that still refers to them.
- Before deletion, inventory sizes and resolve evidence references recursively:
  ledger -> reports/manifests -> screenshots, logs, input files and artifacts.
  Preserve referenced attachments at their original paths or in a documented,
  hash-verified archive. Verify the archive and every reference before removing
  originals. Direct ledger hashes alone do not establish evidence closure.
- Keep prior failures and their relevant diagnostics; compress/deduplicate them
  rather than keeping entire failed build/install/dependency trees. Never recreate
  a screenshot, trace or expected output and label it as the old evidence. Missing
  evidence must be restored by exact hash or marked unverified until revalidated.
- Remove task-owned object files, repeated app copies, staging/install roots,
  disposable test HOME/config/session data, downloaded temporary packages and
  dependency caches once the retained deliverable/evidence no longer needs them.
  Report disk space before/after and any deliberately retained temporary outputs
  with their owner, reason and cleanup condition; avoid indefinite cache retention.
- Never sweep another task's outputs, live containers/models, user credentials,
  application data, chat history or installed user software. Inspect shared caches
  and active writers before scoped removal; do not run global Docker/cache prune as
  routine cleanup. Preserve user authorization and coordinate shared ownership.
- Verify retained artifacts, evidence references and rollback identity after
  cleanup, then report cleanup results with the task's validation results. If an
  evidence attachment is lost or unverifiable, stop claiming its acceptance as pass.

## Start and scope

- In the maintainer checkout, read `.agents/AI-MEMORY.md` when starting or resuming work. Update it at each
  verified milestone and before pausing, with exact candidate identities,
  evidence paths, pending checks and the next file or command.
- Record verified milestones as Git commits on `dev`. `dev` is the always-current
  working line and keeps its full history. Use Git refs for explicitly requested
  milestones. Build and run new changes directly from the current working tree.
  Historical verification records remain dated evidence.
- `main` is the release line, not a working branch. It advances only after `dev`
  is confirmed good, and only by squashing the diff since the previous release
  point: `git checkout main && git merge --squash dev && git commit`, recording
  the squashed range (`dev: <first>..<last>`) in the commit message so the
  release stays traceable even though `main` keeps no intermediate history.
  Never resolve a release by merging `dev` in a way that carries its intermediate
  commits into `main`, and never merge `main` back into `dev` — a hotfix made on
  the release line is cherry-picked or rebased back into `dev`.
- Read the affected source, existing tests, `docs/baseline.md`, and relevant reports.
  Check for another writer before editing. Own a distinct file set; do not overwrite
  another task's changes or interrupt its processes, containers, networks, or models.
- Read only the relevant requirement entries and linked evidence. Keep the AI
  memory concise, with the current entry, open issues and the next action.
- Use `.agents/skills/dunlin-validation/SKILL.md` for behavior changes, bug fixes,
  validation, and completion claims. Use the local `old-coder` adaptation for evidence
  planning on substantial/risky changes and `general-code-review` for focused review.
  These are project-local skills; provenance and adaptation limits are in
  `.agents/skills/SOURCES.md`.
- Follow the user's existing authorization. Ask only for missing decisions or actions
  outside that scope. Skills do not require repeated approval for authorized work.

## Acceptance and evidence

The maintainer checkout keeps reports, the acceptance ledger and AI memory locally.
Public clones include build instructions and test sources. Ledger checks require the
maintainer's local evidence set.

- Before implementation, record the affected requirements, observable acceptance
  conditions, unchanged contracts, failure cases and applicable environments in
  `validation/requirements.json`. Scope can be a single fix; do not turn a typo into
  a full product verification effort. Explain deliberate acceptance changes.
- For behavior bugs, reproduce the original failure and keep a regression that
  would catch it. If reproduction needs unavailable hardware or a live service,
  preserve that gap and continue independent work. Never invent a prior failing run.
- Use `pass`, `fail`, `unverified`, `not_applicable` consistently. Missing tools,
  hardware, permission or evidence are `unverified`, not `pass` or `not_applicable`.
  A justified exclusion from this change does not erase a product requirement.
- Do not delete failing assertions, widen tolerances, skip failing tests, or alter
  expectations solely to obtain green. A corrected contract needs an explicit reason.
  Keep earlier failed evidence; add the corrected run instead of rewriting history.
  The ledger stores each acceptance check's current status, not a list of past runs.
  After a fix, update that check to reference the new result and retain prior runs in
  the evidence report with their original logs. Do not add a historical failure as a
  separate still-required check, or remove a distinct unresolved acceptance condition.
- Record commands, exit results, environment, exact inputs/artifacts, evidence files
  and limits. Reverify affected checks after relevant changes; reuse unaffected evidence
  with its original context. Historical reports are not automatically current passes.
- Distinguish mock protocol correctness, real-model compatibility, actual tool effects,
  task completion, and deployment. `completed`, one tool call, a correct guessed answer,
  or passing compilation alone does not establish the user's requested outcome.
- Do not invent coverage percentages, mutation quotas, performance budgets, or platform
  equivalence. Tests should check behavior, real integration seams and relevant negatives.

## Safe validation and completion

- Choose commands and environments using the skill's test matrix. Keep test HOME,
  config, sessions and outputs separate from `dunlin-trial` and the user's model state.
  Do not read or copy credentials into evidence. Do not auto-approve model commands.
- Inspect a runner before executing it. `scripts/test-arm64.sh` creates a container,
  installs packages, changes that container's networking and writes fixed report/dist
  paths. It is not a read-only check. Coordinate ownership and preserve prior artifacts
  before running it; do not execute it merely to validate documentation or skills.
- Keep fixed DSH/Cordis provenance and semantic gaps explicit. Do not regenerate
  expected traces just to match a changed implementation.
- Performance claims must state whether they cover the CLI, child processes, model
  service, container/VM, GPU and host. Missing components remain unmeasured; child peak
  RSS or binary size is not whole-system memory. See the skill's resource guidance.
- `python3 -B scripts/check_validation.py` checks ledger structure and evidence hashes.
- 旧 `pass` 条目的 `inputs[]`/`evidence[]` 会因后续源码改动而失配。这不是历史错误，也不该改写记录：用 `python3 -B scripts/snapshot-ledger-inputs.py --apply` 把被引用的字节从 git 原样还原到 `reports/ledger-inputs/` 并改指向，**记录的 SHA-256 保持不变**。字节已不在 git 历史里的条目按历史分卷规则处理（见 `reports/ledger-split-20261207/`），不要为了变绿改哈希、改状态或删检查。

  This development tool requires Python 3.7+; it is not a production runtime dependency
  and is not intended for the stock Python 3.6 inside the Bionic test image.
  Before claiming selected requirements verified, use `--ready --only REQUIREMENT-ID`
  (repeat `--only` as needed). For the recorded whole scope, use `--ready` without filters.
  An unresolved required check blocks that completion claim, not independent development.
  With --only, structure is checked globally but current file/hash verification is
  limited to the selected requirements. Unselected results are not refreshed or endorsed.
  The checker cannot prove behavioral truth or that the requirement list is exhaustive.
- Final reports state what changed, the exact tested scope, failures/blocked checks,
  untested platforms and artifact identity. Do not present skill validation or the
  checker's self-tests as DUNLIN runtime tests, or a subset as full DSH/product delivery.
