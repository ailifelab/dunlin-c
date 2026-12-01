# Native inbound MCP (candidate)

This optional C server lets an external MCP client request a native Dunlin
Copilot model turn. It does not contain REA. The existing C MCP client still
connects to separately installed external servers.

Historical macOS candidate entry point (0.3.1 build 6; sole signed executable).
Restore the archived preview bundle（本地记录）
into an independent directory and use the restored executable path:

```sh
'<restore-directory>/dist/approval-render-final-20261115/Dunlin Copilot.app/Contents/MacOS/DunlinApp' --data-dir /absolute/native-root --mcp-server
```

Only one native GUI may own a data root. Quit the previous GUI normally before
using the same root. Do not copy its database or start a second store owner.
`--data-dir` is the existing root used by the GUI, not necessarily the selected
identity directory. The selected identity contains `mcp-server.json`; switching
identities removes the old endpoint. Without `--mcp-server` no listener starts.

Configure a standard stdio MCP client with command
`/Users/sherard/workspace/ailifelab/dunlin-c/dist/mcp-server-20261115/dunlin-mcp`
and arguments `--descriptor`, `/absolute/selected-identity/mcp-server.json`.
The bridge accepts no key, model configuration or approval option. It prints only
newline-delimited MCP JSON-RPC to stdout. Build separately with
`make mcp-server BUILD=build/mcp-server JSON_C_PREFIX=build/native-deps/macos26`.

After MCP initialize and notifications/initialized, tools/list is the exact
input schema. The six tools are:

| Tool | Required fields | Optional fields |
| --- | --- | --- |
| dunlin_status | none (`{}`) | none |
| dunlin_catalog | none (`{}`) | none |
| dunlin_start_task | request_id, prompt | model_id, project_id, tools |
| dunlin_task_status | task_id | offset, limit |
| dunlin_continue_task | task_id, request_id | none |
| dunlin_cancel_task | task_id | none |

Start selects existing registered IDs from the public catalog. `tools` defaults
to `none`. `ask` requires an available registered project with tools enabled;
every tool call uses native approval even if the project's ordinary policy is
more permissive. There is no external approval tool. For example:

```json
{"request_id":"readonly-20261115-1","prompt":"Check external REA status only; do not change device configuration.","model_id":"REGISTERED_MODEL_ID","project_id":"REGISTERED_PROJECT_ID","tools":"ask"}
```

The caller must reuse the same request_id and identical parameters after a
transport retry. A changed request under that ID is rejected. Start returns a
durable task ID, not an inference result. Poll task_status; the public phases
include queued, running, waiting_credential, waiting_approval, waiting_budget,
completed, failed, cancelled, unknown and interrupted. A completed model turn
does not prove tool effects, successful login or the user's goal. Consult native
chat and tool audit for those claims. External REA schema/runtime errors remain
visible in native records and must be corrected against its actual contract.

Only an explicit waiting_budget can be continued, using a new continuation
request_id and the same bound native chat/model/project. Unknown or interrupted
outcomes require native review and never replay automatically. Disconnect does
not cancel an admitted task. Cancel requests native stop and denies an open
Dunlin approval; OS credential prompts may still require native user action.
Cancellation is not rollback; effects may already have occurred.

Only same-uid Unix peers are accepted. Identity/journal directories are private
0700, descriptor/socket/job files 0600. The local process is not a security
boundary against another malicious process under the same OS account. There is
no TCP listener, second SQLite owner, key export or model URL override. Catalog
contains only public IDs/names/availability. Public successful text redacts the
borrowed credential literal; raw provider failure diagnostics stay native.

Limits: 4 concurrent peers; 1 MiB protocol frames; 128 retained task records;
16,384 codepoint prompt; 256 KiB public result; result pages at most 64 KiB;
64 explicit budget continuations. Private journals retain request prompts for
idempotency/native recovery. These are user records, not disposable build cache.
No automatic retention deletion is implemented; full retention refuses new tasks.

Portability tests cover the C protocol, local transport and bridge on macOS and
Ubuntu 18.04/24.04 arm64/amd64. GTK exposes the optional inbound endpoint when
launched with `dunlin-copilot --data-dir /absolute/root --mcp-server`. Its default
launch enables the dedicated Command endpoint and keeps inbound MCP disabled.
Linux packages include `dunlin-mcp` as the stdio bridge.

Build 71 GTK packages passed the identity and task workflow on both Ubuntu
releases and architectures in isolated X11 sessions. Coverage includes project
reads, native denial of writes, cancellation, cold restart and revocation of the
previous identity's sockets. External accounts and physical desktop deployment
have separate acceptance checks.
Build 71 evidence（本地记录）
