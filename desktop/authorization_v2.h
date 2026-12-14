#ifndef DUNLIN_AUTHORIZATION_V2_H
#define DUNLIN_AUTHORIZATION_V2_H
#ifdef __APPLE__
#include "internal.h"
/* All JSON results are owned. Inputs are borrowed for the synchronous call.
 * normalized contains ONLY tool/argv/path/workspace/target metadata. Never
 * pass a tool argument object, file body, webpage or tool result here. */
struct json_object *dc_authorization_risk(struct json_object *normalized,int workspace_checked,int remote_configured,int blocked,int readonly);
struct json_object *dc_authorization_scoped(struct json_object *normalized,const char *risk,const char *rule);
int dc_authorization_host_rule(dc_store *,long long grant,const char *rule);
/* Fail closed parser/envelope, including a fresh host envelope recheck. */
struct json_object *dc_authorization_verdict(const char *answer,const char *risk);
int dc_authorization_audit(dc_store *,long long grant,struct json_object *risk,struct json_object *review,const char *model,int host_allowed);
void dc_authorization_audit_read(dc_store *,long long grant,struct json_object *row);
#endif
#endif
