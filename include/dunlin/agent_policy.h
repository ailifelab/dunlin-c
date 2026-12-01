#ifndef DUNLIN_AGENT_POLICY_H
#define DUNLIN_AGENT_POLICY_H
#ifdef __cplusplus
extern "C" {
#endif
/* Pure host-policy intersection. NULL input means no additional constraint;
 * NULL result means an invalid policy, never permission. No environment/global
 * state, UI or tool execution. Returned strings are immutable/static. */
const char *dc_agent_tool_policy(const char *workspace_policy,const char *requested_policy);
#ifdef __cplusplus
}
#endif
#endif
