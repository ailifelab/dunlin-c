#ifndef DUNLIN_AUTHORIZATION_V2_H
#define DUNLIN_AUTHORIZATION_V2_H
#if defined(__APPLE__) || defined(__linux__)
#include "internal.h"
/* All JSON results are owned. Inputs are borrowed for the synchronous call.
 * normalized contains ONLY tool/argv/path/workspace/target metadata. Never
 * pass a tool argument object, file body, webpage or tool result here. */
struct json_object *dc_authorization_risk(struct json_object *normalized,int workspace_checked,int remote_configured,int blocked,int readonly);
#define DC_ORDINARY_RULE "ordinary-action"
/* 仅接受本次工具准入后由宿主生成的风险对象。 */
int dc_authorization_assisted(struct json_object *risk);
/* 只有宿主核验了当前效果才能使用 scoped。专属人工审批使用 manual。 */
struct json_object *dc_authorization_manual(struct json_object *normalized,const char *risk,const char *rule);
struct json_object *dc_authorization_scoped(struct json_object *normalized,const char *risk,const char *rule);
int dc_authorization_host_rule(dc_store *,long long grant,const char *rule);
/* Fail closed parser/envelope, including a fresh host envelope recheck. */
struct json_object *dc_authorization_verdict(const char *answer,const char *risk);
#ifdef __APPLE__
/* 仅用于宿主筛选后的单次评审，借用请求，返回自有结论；派发前须再次核验动作。 */
struct json_object *dc_authorization_action_verdict(const char *answer,struct json_object *source);
#endif
int dc_authorization_audit(dc_store *,long long grant,struct json_object *risk,struct json_object *review,const char *model,int host_allowed);
void dc_authorization_audit_read(dc_store *,long long grant,struct json_object *row);
#endif
#endif
