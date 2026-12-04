# Exact active-grant cancellation

`cancellation.c` and `dunlin/grant_cancellation.h` form an independent C11
component. They need only the C standard library and atomics: no kernel, model,
SQLite, OS authorization, UI, credentials or application directories. `broker.c`
is separate Desktop/SQLite integration and is **not** part of this library.

Each execution root gets a fresh control. A trusted host registers immutable,
positive admission IDs before publishing approval or executing their effects.
The IDs must not be recycled during that control's lifetime. Registration does
not authorize execution. Each registration retains its control until the host
ends it, exactly once, before the next tool/model operation. Root and delegated
stores may retain the same control; unrelated roots use different controls.

An exact active-ID request atomically marks that root cancelled. The host also
wakes its existing approval/transport wait. Retired/foreign IDs do not match;
the cancellation flag stays set, so a cancelled root refuses new registrations.
Request and end may race. End must not race another end of the same registration;
every operation requires its documented live reference. See the public header
for ownership, NULL behavior and errors. Allocation/reference failure must
prevent the affected admission's effects.

Build independently with `make BUILD=<owned-output> grant-cancellation`, or
CMake option `DUNLIN_BUILD_GRANT_CANCELLATION=ON` and target
`dunlin_grant_cancellation`. `make BUILD=<owned-output> test-grant-cancellation`
runs an actual independent C consumer, fault injection and concurrent request/end
checks. The CMake test additionally requires Threads. C++ consumers use the same
public header and C object. macOS ARM64 execution, ASan/UBSan, C++ and CMake were
verified for the 2026-12-04 change; other-platform validation is not claimed.
