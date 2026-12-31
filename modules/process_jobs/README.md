# Background process jobs

The POSIX registry takes a dedicated SQLite connection, host-authenticated
scope and job IDs, an authorized worker entry, and explicit capacity limits.
The host owns cross-process exclusion and SQLite durability settings. The
registry commits admission before launching a worker, supervises output
retention and publishes completion without requiring a status poll. A
rejected result transaction can be retried without calling the worker again.
When exclusive ownership is regained after process loss, unresolved IDs are
marked unknown. The same scope and ID cannot submit another worker.

The per-job ring has a monotonic byte cursor and a fixed byte capacity. Reads
are non-consuming and report when older bytes were overwritten. Terminal
output and offsets are persisted together. A lost owner can lose uncommitted
live bytes. The registry keeps terminal identity records until the caller's
storage lifecycle handles them and refuses additional admissions at its
configured record limit.

The desktop host reclaims the oldest completed, failed, or cancelled
records down to half the limit before a new host_exec/SSH/Docker submission
when the configured record limit is reached, while keeping running,
cancelling, and unknown records; the registry itself still refuses admission
at the hard limit.

The companion Compact adapter verifies the captured workspace identity, copies
the exact previously authorized arguments, and uses the existing POSIX process
supervisor and workspace confinement. It exposes combined stdout/stderr.
Cancelling an actually started process may leave its external effect unknown.
The worker does not receive desktop credentials or UI callbacks.

The current component uses pthreads, SQLite and, for the optional workspace
adapter, Compact and json-c. The independent CMake target builds the registry
alone. The integration fixture links both components with a real Compact
workspace supervisor on supported hosts. Desktop tool registration, explicit
foreground handoff, and interactive persistent shell have separate acceptance.
