#ifndef DUNLIN_SESSION_H
#define DUNLIN_SESSION_H
#include "agent.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Opens or creates a private directory. Parent must exist. On success returns
 * zero and initializes the caller-owned service. Returns -1 on POSIX failure.
 * Keep the service alive until all leases close, then use the matching close
 * function. Open acquires a per-session writer lease; read_snapshot is separate. */
int ah_linux_sessions(ah_session_service *, const char *directory);
void ah_linux_sessions_close(ah_session_service *);
int ah_windows_sessions(ah_session_service *, const char *directory);
void ah_windows_sessions_close(ah_session_service *);
struct json_object *ah_session_list(const ah_session_service *); /* owned array of IDs */
/* Builtin store only: read the last committed atomic snapshot without acquiring
 * a per-session writer lease or creating a lock file. POSIX returns AH_BUSY
 * during an exclusive store operation or pending purge recovery.
 * On AH_DONE caller owns *state; NULL
 * means no committed snapshot. Same private-file/size checks as open(). */
ah_status ah_session_read_snapshot(const ah_session_service *,const char *id,struct json_object **state);
#if defined(__APPLE__) || defined(__linux__)
/* Trusted host only, after draining workers and revoking old snapshots.
 * On a private ah_linux_sessions store, check committed Compact envelopes
 * one at a time and invoke publish(user) once under the exclusive store lock.
 * AH_DONE means the callback ran; the host records its own publication result.
 * AH_UNKNOWN indicates a pending marker, AH_BUSY a lease, purge or active turn,
 * AH_FAILED invalid input, unreadable or unsupported envelope. Any non-DONE
 * result means no callback. Never settles an effect or validates external logs.
 * Borrow service and user until return. Serialize close. The synchronous
 * callback must be short, must not fork or reenter this store, and must
 * invalidate the old selection before allowing new work. */
ah_status ah_session_publish_if_idle_v1(const ah_session_service *,
    void (*publish)(void *user),void *user);
#endif
uint64_t ah_linux_now_ms(void *);
#ifdef __cplusplus
}
#endif
#endif
