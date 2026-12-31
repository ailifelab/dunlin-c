#ifndef DUNLIN_DESKTOP_SCHEDULES_H
#define DUNLIN_DESKTOP_SCHEDULES_H

#include "dunlin/desktop_schedule.h"
#include "dunlin/compact/agent.h"
#include "dunlin/schedule_store.h"

struct json_object;
typedef struct {
    int64_t decision_ms;
    char profile[65],basis[65];
    char ids[DL_SCHEDULE_SCAN_MAX][DL_SCHEDULE_ID_MAX+1];
    dl_schedule_delivery deliveries[DL_SCHEDULE_SCAN_MAX];
    size_t count;
    char *prompt;
} dc_schedule_batch;

int dc_schedules_initialize(dc_store *);
/* Shared root-chat idle gate for automatic inputs. Recheck at message commit. */
int dc_chat_autonomous_ready(dc_store *,const char *chat);
struct json_object *dc_schedule_request(dc_store *,struct json_object *);
const char *dc_schedule_offer(dc_store *,const char *chat,const char *profile,int64_t,
    dc_schedule_batch *);
void dc_schedule_batch_clear(dc_schedule_batch *);
struct json_object *dc_schedule_source(const dc_schedule_batch *);
int dc_schedule_check_admission(dc_store *,const char *chat,const dc_schedule_batch *);
int dc_schedule_admit(dc_store *,const char *chat,const dc_schedule_batch *,const char *run,int64_t);
int dc_schedule_settle(dc_store *,const char *chat,const char *run,ah_status);
typedef enum { DC_SCHEDULE_CREATE, DC_SCHEDULE_LIST, DC_SCHEDULE_UPDATE, DC_SCHEDULE_DELETE } dc_schedule_tool;
int dc_schedule_tool_index(const char *name);
int dc_schedule_tool_schemas(struct json_object *array);
ah_status dc_schedule_tool_call(dc_store *,const char *chat,const char *run,dc_schedule_tool,
    struct json_object *arguments,const ah_hooks *,size_t limit,char **out);
/* Normalized tool admission. The exact current root run is checked in the
 * transaction. Outputs that cannot fit the tool result budget roll back. */
ah_status dc_schedule_model_request(dc_store *,const char *chat,const char *run,dc_schedule_tool,
    struct json_object *request,const ah_hooks *,size_t limit,char **out);

#endif
