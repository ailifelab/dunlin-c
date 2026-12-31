#ifndef DUNLIN_DESKTOP_GOAL_H
#define DUNLIN_DESKTOP_GOAL_H

#include "dunlin/desktop.h"
#include "dunlin/compact/agent.h"
#include <stddef.h>
#include <stdint.h>

struct json_object;
int dc_goal_schema(dc_store *store);
int dc_goal_activation_schema(dc_store *store);
/* Copy only an armed revision that is still current on both serial handles. */
int dc_goal_copy_activation(dc_store *destination,dc_store *source,const char *chat);
struct json_object *dc_goal_request(dc_store *store,struct json_object *request,int snapshot);
struct json_object *dc_goal_model_request(dc_store *store,struct json_object *request,
    const char *run,int autonomous,int snapshot,size_t limit);
/* Called inside the fork's owning write transaction. */
int dc_goal_fork(dc_store *store,const char *parent,const char *child,size_t source_count);

typedef struct {
    const char *id;
    int64_t revision,number;
#ifdef __APPLE__
    int after_context_boundary,context_boundary;
#endif
} dc_goal_round;
#ifdef __APPLE__
/* 当前写队列内核对仍属本目标、已经结算的批次。只建议结束当前轮，不授予续跑。 */
int dc_goal_can_yield_context(dc_store *,const char *chat,const char *run,const dc_goal_round *);
#endif

const char *dc_goal_offer(dc_store *,const char *chat,dc_goal_round *,char **prompt);
int dc_goal_admit(dc_store *,const char *chat,const char *run,const dc_goal_round *,int64_t source_count);
int dc_goal_settle(dc_store *,const char *chat,const char *run,const dc_goal_round *,ah_status);

typedef struct {
    dc_store *store;
    const char *chat,*run;
    const ah_tool_service *base;
    const int *input_committed;
    int human_candidate;
    int autonomous;
#ifdef __APPLE__
    const dc_goal_round *round;
#endif
} dc_goal_tools;

/* The caller supplies host-attested provenance and the live commit flag.
 * The adapter borrows all fields for one serialized model turn. */
ah_tool_service dc_goal_tool_adapter(dc_goal_tools *);

#endif
