#ifndef DUNLIN_AGENT_GOAL_H
#define DUNLIN_AGENT_GOAL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Keep counters exactly representable by JSON clients. */
#define DL_GOAL_MAX_COUNT INT64_C(9007199254740991)
#define DL_GOAL_DEFAULT_ROUNDS 256

typedef enum {
    DL_GOAL_NONE, DL_GOAL_ACTIVE, DL_GOAL_PAUSED, DL_GOAL_BLOCKED, DL_GOAL_COMPLETE
} dl_goal_phase;

typedef enum {
    DL_GOAL_CREATE, DL_GOAL_EDIT, DL_GOAL_PAUSE, DL_GOAL_RESUME,
    DL_GOAL_BLOCK, DL_GOAL_FINISH, DL_GOAL_CLEAR
} dl_goal_action;

typedef struct {
    dl_goal_phase phase;
    int64_t revision;
    int64_t max_rounds;
    int64_t started;
    int armed;
} dl_goal_state;

typedef enum {
    DL_GOAL_OK, DL_GOAL_INVALID, DL_GOAL_EXISTS, DL_GOAL_MISSING,
    DL_GOAL_TRANSITION, DL_GOAL_BUDGET, DL_GOAL_LIMIT
} dl_goal_status;

/* Pure lifecycle transition. The host authenticates the caller, checks the ID
 * and revision, validates text, and commits the output to its owning session.
 * max_rounds == 0 selects the default for create or leaves the value on edit.
 * The output is written only on success and may alias current. No allocations,
 * shared state or I/O. Concurrent calls with distinct output storage are safe. */
dl_goal_status dl_goal_change(const dl_goal_state *current, dl_goal_action action,
    int64_t max_rounds, dl_goal_state *next);

#ifdef __cplusplus
}
#endif

#endif
