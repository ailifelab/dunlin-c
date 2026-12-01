# Tool batch coordinator

`dl_tool_batch_run` schedules a contiguous range of tool proposals on one
coordinator thread. The host supplies live classification, dispatch tickets,
readiness, waiting, joining and result settlement. The component requires C11
and the C standard library. It owns no workers, filesystem, model or OS state.

A parallel call consumes one active worker slot. A worker that finishes early
frees that slot, even when an earlier call still blocks ordered settlement.
The host reclassifies the next candidate before admitting it. Exclusive work
waits for every preceding result to commit, then owns the lane through its own
commit. A host with serial-only capabilities reports exclusive or sets a
capacity of one.

The host owns ticket results and must enforce per-call admission and write any
effect guard before allowing dispatch. Every successful start is joined
before return. A failed start must leave no outstanding worker or dispatched
effect. A failed commit prevents later commits. The coordinator returns how
many calls actually started and committed. The host uses its own durable
state to reconcile uncertain outcomes and close any skipped proposals.

The independent POSIX fixture compiles the unchanged coordinator with actual
threads and injected failure points. Other host implementations provide their
own worker and synchronization adapters. Compact execution and desktop tool
audit still require integration before production tools can opt in.
