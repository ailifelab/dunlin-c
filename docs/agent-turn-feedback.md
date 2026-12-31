# Agent turn feedback and environment inventory

The shared Compact Loop remains authoritative. Desktop hosts add a communication
contract only to newly admitted turns; pending turns retain frozen configuration.
The contract is guidance to models, not evidence of model compliance or authority.

`chat.outcomes` is a read-only desktop projection of persisted non-success turn
metadata and actual tool receipts. The GTK and native macOS clients display these as labelled system
records beside the original messages. They are never inserted as assistant text.
The view survives restart, respects committed-prefix cursors, rejects corrupt state,
and does not offer continuation while an effect is unknown or a checkpoint active.
The continuation control fills a draft; the user still sends it and existing tool
policies apply. It never replays actions or overwrites an existing draft.

Tool list previews remain bounded. Their additive `actionSummary` is derived from
full stored parameters/results before truncation, so long JSON previews cannot
become the default card body. Full parameters/results remain in technical details.
Presentation heuristics cannot classify permission or prove whole-task completion.

`modules/environment_inventory` is an optional POSIX C11/json-c adapter. Its public
contract is `include/dunlin/environment_inventory.h`. Hosts inject a borrowed
working-directory descriptor, actual command search PATH and optional trusted OS
metadata file. It checks executable availability without running programs, reading
credentials, installing software or depending on desktop product paths. A missing
name in PATH is not proof that a package is uninstalled. Versions are not queried.
Dunlin supplies it through the existing desktop project tool service, including
readOnly policy, and omits it in noTools policy. Generic hosts use unchanged module
sources with their own injected settings. Windows/embedded implementations and
external application lifecycle integration have not been established by the POSIX test.

Native curl observations are caller-owned, numeric and contain no request data.
Connection recovery permits at most one fresh connection within the original
request timeout, only for specific connection errors with known zero request,
upload and response bytes and zero certificate verification result. Some TLS
backends return verify=1 before receiving any certificate: this remains an
unverified handshake and is deliberately not retried. Certificate/HTTP failures,
post-upload disconnects and unknown metrics do not trigger request replay.
This mechanism does not establish that the original intermittent service/network
TLS problem has been resolved. Real-provider stability needs separate acceptance.

Built-in command sandboxing and administrator authorization are distinct. These
changes do not supply a privileged system installer or bypass NoNewPrivs. The
original pinyin installation remains incomplete until a controlled authorized host
adapter actually installs and verifies it. The macOS outcome cards use the same C
projection, anchor outcomes across hidden tool-call rows, and expose a draft-only
continuation control. Actual terminal-mac guest checks include interrupted-turn
recovery, real DeepSeek read tools, durable model selection, screenshot cancellation
and cross-window multiple-file drops; see the 2026-11-18 follow-up report for exact
artifacts and limits. Full DSH equivalence is still unverified.

Exact Python version probes also recognize numeric system interpreter names such
as python3.12, including the existing bounded env form. Normalization pins trusted
root-owned system directories/files; dangling symlinks, writable/foreign parents,
custom paths, interpreter scripts, modules and extra arguments remain gated.

Pending-turn recovery restores the originally admitted effective system prompt
after Skill expansion. Fresh host defaults and display preferences cannot replace
it. An empty admitted attachment queue still establishes the frozen media
projection identity. Both safeguards retain existing model, credential, permission
and workspace checks. On admitting a valid new turn, the Loop clears only the
preceding terminal status/detail; rejected input leaves the prior state intact.

Both desktop hosts request DeepSeek local browser completion. PKCE, callback state,
official endpoint validation and vault storage finish before the success page. The
local page avoids opening the official DSH custom scheme, which may be unavailable
even after a successful account authorization.
