# Requirement ledger and evidence

The project ledger is `validation/requirements.json`. Initial product rows remain
`unverified`: historical reports were not rerun during skill configuration.

Top-level fields: `schema_version: 1`, nonempty `scope` and `requirements`.
Each requirement has unique `id`, `source`, observable `acceptance`, nonempty
`implementation` paths, and nonempty `checks`. Split environments/evidence kinds
when results cannot honestly be combined.

Each check describes the CURRENT state of one required acceptance check, not one
historical execution. Keep earlier runs in an evidence report with their original logs.
After a fix, update the same check's status and evidence to the new run; retain the
failed run in that report. Do not create a separate historical `fail` check, or delete
a different unresolved requirement to obtain readiness.

Each check has `id`, `kind`, `environment`, `command`, `status`:
- `pass`: observed evidence meets this check for the recorded inputs/environment.
- `fail`: the current result failed; retain its evidence and explain `reason`.
- `unverified`: absent, blocked, stale or insufficient evidence; explain `reason`.
- `not_applicable`: a justified exclusion, not unavailable verification.

Passes require `observed_at` (ISO timestamp with timezone), integer `exit_code: 0`,
and nonempty `inputs` and `evidence` arrays. Each entry has `path` (project-relative
ordinary file) and `sha256` (64 hex characters). Evidence files must be nonempty.
Record source/build/test inputs and actual binaries for runtime claims. Use actual
timestamps/results. A stale passing hash requires review/reverification, not simply
replacing the digest. Mark stale checks `unverified` and preserve the reason. For
nonpassing records, input hashes may identify the prior source state and are not
compared to current files; attached evidence files are still checked for integrity.
For manual review, describe it in `command`; zero records a completed review,
not an inferred process exit. Keep automated and review checks distinct.

Paths stay within the project; never add secrets or private session content.
For external artifacts preserve a non-secret manifest with identity and limits:
the checker cannot verify an external target from a manifest alone.
Unknown fields are rejected; put explanatory context in acceptance, reason or
the evidence report. Check IDs are unique within each requirement.

```sh
python3 -B scripts/check_validation.py
python3 -B scripts/check_validation.py --ready --only QA-SETUP
python3 -B scripts/check_validation.py --ready
python3 -B tests/test_validation_gate.py
```

Default mode checks record integrity and displays unfinished work. `--ready` requires
at least one pass per selected requirement and no fail/unverified checks. Repeat
`--only` for multiple IDs. Structure is checked for the entire ledger; actual file/hash
verification is scoped to selected requirements, or all requirements when unfiltered.
Unselected records are not revalidated or endorsed. Missing/bad data, selected paths,
hashes or selections return nonzero. The checker never executes command strings,
builds, changes records, launches services or creates evidence. Exit 0 in default mode
is metadata success only.

No checker proves semantic coverage, truthful evidence authorship, or an exhaustive
requirement list. Inspect evidence. Keep unfinished product rows when delivering a
subset, and name the subset explicitly in the final report.
