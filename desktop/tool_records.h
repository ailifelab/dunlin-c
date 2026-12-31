#ifndef DUNLIN_TOOL_RECORDS_H
#define DUNLIN_TOOL_RECORDS_H
#include "internal.h"
#include "dunlin/compact/agent.h"
typedef struct dc_tool_record_call dc_tool_record_call;
typedef struct {
 dc_store *store;
 const char *chat,*run;
 size_t execution_limit;
 const ah_tool_pipeline_v1 *inner;
 const ah_tool_service *tools;
 /* Borrowed frozen catalogs, valid through the last admission callback. They
  * describe the actually composed service; finish never dereferences them. */
 struct json_object *extension_catalog,*mcp_catalog;
 int origin_catalogs_known; /* NULL catalogs mean none only with a valid snapshot. */
 dc_tool_record_call *calls,*serial;
} dc_tool_record_run;
int dc_tool_records_schema(dc_store *);
/* Called inside the source checkpoint transaction, with newly appended range. */
int dc_tool_records_append(dc_store *,const char *,const char *,struct json_object *,size_t,dc_tool_record_run *);
int dc_tool_records_import(dc_store *);
ah_tool_pipeline_v1 dc_tool_records_pipeline(dc_tool_record_run *);
ah_parallel_tool_audit_v1 dc_tool_records_parallel_audit(dc_tool_record_run *);
void dc_tool_records_event(dc_tool_record_run *,const char *,const char *,size_t);
/* Owned JSON projection of the current call's running summary. */
char *dc_tool_records_running_summary(dc_tool_record_run *, const char *id, size_t length);
#if defined(__APPLE__) || defined(__linux__)
/* A missing serial admission provides no proof of a fresh proposal. */
int dc_tool_records_serial_before(const dc_tool_record_run *,size_t message_count);
#endif
const char *dc_tool_records_serial_id(const dc_tool_record_run *,const char *name);
typedef enum {
 DC_TOOL_APPROVAL_PENDING, DC_TOOL_APPROVAL_REFUSED,
 DC_TOOL_APPROVAL_GRANTED, DC_TOOL_APPROVAL_INTERRUPTED
} dc_tool_approval;
int dc_tool_records_approval(dc_tool_record_run *,long long,dc_tool_approval,unsigned long long);
void dc_tool_records_finish(dc_tool_record_run *,ah_status,int persist);
struct json_object *dc_tool_records_request(dc_store *,struct json_object *);
#endif
