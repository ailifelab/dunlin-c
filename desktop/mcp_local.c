/* Existing MCP host API adapter. Queue, persistence and Unix transport are
 * reusable components in modules/native_task_service; no Agent loop here. */
#include "dunlin/mcp_local.h"
#include "dunlin/native_task_service.h"
dc_mcp_local *dc_mcp_local_open(const char *p){return (dc_mcp_local*)dc_native_service_open_modes(p,1,0);}
void dc_mcp_local_close(dc_mcp_local *s){dc_native_service_close((dc_native_service*)s);}
const char *dc_mcp_local_descriptor(dc_mcp_local *s){return dc_native_service_descriptor((dc_native_service*)s);}
char *dc_mcp_local_take(dc_mcp_local *s){return dc_native_service_take((dc_native_service*)s);}
int dc_mcp_local_catalog(dc_mcp_local *s,const char *j,int r){return dc_native_service_catalog((dc_native_service*)s,j,r);}
int dc_mcp_local_bind(dc_mcp_local *s,const char *t,const char *c,const char *m,const char *p){return dc_native_service_bind((dc_native_service*)s,t,c,m,p);}
int dc_mcp_local_progress(dc_mcp_local *s,const char *t,const char *p){return dc_native_service_progress((dc_native_service*)s,t,p);}
int dc_mcp_local_cancelled(dc_mcp_local *s,const char *t){return dc_native_service_cancelled((dc_native_service*)s,t);}
int dc_mcp_local_finish(dc_mcp_local *s,const char *t,const char *st,const char *v,size_t n,int r){return dc_native_service_finish((dc_native_service*)s,t,st,v,n,r);}
