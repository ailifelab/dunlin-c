# DUNLIN test matrix

Select by affected behavior and claimed environment, not every row for every edit.
Commands are existing entry points, not permission to launch containers or models.
Record compiler, OS/ABI, architecture, dependencies and owned build/output directory.

| Change or claim | Existing check | Evidence limit |
| --- | --- | --- |
| Agent acceptance bundle | `python3 -B scripts/test-agent.py --build <new-owned-build> --report <new-owned-report>`; repeat with `--sanitize` in different new directories; `make check` is the aggregate target | Fresh directories and source fingerprints; errors and source changes fail. Loopback fixtures, not real-model/hardware acceptance. `make test` remains the original regression subset. |
| Default Loop assembly / fault contracts | `make BUILD=<owned-build> test-agent-contracts`; `tests/agent_contracts.c` | Real kernel/Loop/disk with scripted model, memory tools and deterministic clock; check actual effects, fault boundaries and non-replay. |
| Native model protocols | `make BUILD=<owned-build> test-protocol` | Chat/Responses/Messages/Ollama fixtures test framing and tool round trips; provider/model capabilities remain distinct. |
| Model profiles / shell workflows | `make BUILD=<owned-build> test-runtime-profiles test-shell-profiles` | Idle switching, history namespaces, natural language and structured output, public reasoning; no guarantee a real model exposes reasoning. |
| Test harness fail-closed checks | `make test-fixture` | Delayed mock errors, failed commands, input drift, interruption and no evidence overwrite. Tooling evidence only. |
| Kernel, lifecycle, dependencies, events | `make BUILD=<owned-build> test-kernel`; `tests/kernel.c`; Cordis trace diff | Compare locked official behavior; do not adjust the oracle to fit a bug. |
| Tools, approvals, storage, cancellation | `make BUILD=<owned-build> test-agent`; `tests/agent_unit.c`; recovery/PTY cases in `tests/model_e2e.py` | Check affected denial, timeout, concurrency, cleanup and unknown-effect non-replay. Linux subreaper tests do not prove Mac behavior. |
| Model protocol, JSON, SSE, repair | `make BUILD=<owned-build> test`; `tests/model_unit.c`, `tests/model_e2e.py`, `tests/mock_model.py` | Mocks prove the specified protocol paths, not model competence or task completion. |
| CLI/config/chat | `tests/cli.py`, `tests/model_e2e.py` via `make test` | Check applicable exit status/events, UTF-8, PTY restoration, budget continuation and isolated sessions. |
| Embedding / C ABI | `make BUILD=<owned-build> test-embed`; `tests/embed.c` | Execute a real C host; compiling headers alone is insufficient. |
| Linux release / memory safety | `scripts/test-arm64.sh bionic` and `noble` | Creates its own container, installs packages, disconnects that container's network and writes fixed paths. Coordinate first. Runs tests, ASan/UBSan, closure and artifact checks. |
| Production dependency closure | `tests/runtime_closure.py` in its intended owned Linux container; binary/library/image inspection | Requires Linux/chroot. Do not run on Mac or infer no Node/Python runtime from source inspection. |
| Native Mac | Procedures in `reports/local-exec-20261104/README.md`; `make BUILD=<owned-build> all`, applicable native executables/scripts | Name actual native checks. Do not assume Linux-only agent tests are portable. |
| Real model / agent task completion | `docs/model-protocol.md`; real request/event records | Authorized existing service, isolated session, exact model/config and safe approved tool arguments. Verify IDs, effects and final answer; retain failed/incomplete tasks. |
| Resource/performance | `tests/measure.c`, `tests/benchmark.py`, workload-specific measurement | Existing CLI wait4 samples are not whole-system/model/GPU memory. |
| Jetson / ESP32 / HomeView integration | Target-specific runtime/product acceptance when authorized and available | Docker is not hardware evidence; embedding samples are not product integration. |
| Skills/docs/gate only | `python3 -B tests/test_validation_gate.py`; ledger checker; skill structure/link/rule review | Development-tool validation only. No model/container launch needed. |

## Fixed reference

Read `docs/baseline.md`, `docs/kernel.md`, `tests/cordis/source.sha256` and
`tests/cordis/run-reference.sh`. Current documented DSH baseline:
`dsh-v0.2.1-rc.3`, commit `1f81c047fc48fa190a683e469daa699857e9afe8`.
Confirm before baseline-sensitive changes. Oracle regeneration may need an external
source tree and Node: inspect inputs and provenance first. Never silently regenerate
expected traces to accept changed behavior. Keep C semantic differences and deferred
DSH capabilities in the existing inventory; a verified subset is not full parity.

## Resource scope

State workload, input/model size, concurrency, warm/cold state, sampling method,
units and included processes. For an end-to-end claim account for CLI, descendants,
model service, container/VM, GPU and host; label missing components unmeasured.
Distinguish current/peak and private/shared memory. Summing independent peaks or
shared RSS can double-count. Binary size, VSZ and CLI-only RSS cannot stand in for
whole-system memory. Include TLS, storage, subprocess and model costs when claiming
end-to-end latency. Only enforce budgets established by the user or a measured contract.
