/* 复用现有桌面设置的身份快照、读视图和写租约。禁止将命令直接转发为任意工作区请求。 */
static inline char *desktop_input(size_t limit){return cli_desktop_input(limit);}
#include "desktop_identities.inc"
#include "desktop_attachments.inc"
#include "desktop_delivery.inc"
#include "desktop_inbox.inc"
#include "desktop_collab.inc"
#include "desktop_workspace.inc"
#include "desktop_models.inc"
#include "desktop_plans.inc"
#include "desktop_schedules.inc"
#include "desktop_plugins.inc"
#include "desktop_credentials.inc"
#include "desktop_search.inc"
#include "desktop_prefs.inc"
#include "desktop_tools.inc"
#include "desktop_history.inc"
#include "desktop_accounts.inc"
#include "desktop_knowledge.inc"
#include "desktop_transcript.inc"
#include "desktop_grants.inc"
#if defined(__APPLE__) || defined(__linux__)
#include "desktop_helpers.inc"
#endif
#ifdef __APPLE__
#include "desktop_quota_wait.inc"
#include "desktop_remote_settings.inc"
#endif

const cli_desktop_group *cli_desktop_groups(void){
    static const cli_desktop_group groups[]={
        {{"identity-"},cli_identities_help,cli_identities_update},
        {{"queue-live","queue-post","queue-insert","queue-revise","queue-withdraw"},cli_inbox_help,cli_inbox_update},
        {{"attachment-","queue-"},cli_attachments_help,cli_attachments_update},
        {{"knowledge-"},cli_knowledge_help,cli_knowledge_update},
        {{"provider-connect","provider-key","model-key","provider-key-delete","model-key-delete",
          "provider-key-migrate","model-key-migrate","provider-import-ofm","provider-test","provider-check",
          "provider-usage"},cli_credentials_help,cli_credentials_update},
        {{"plugin-"},cli_plugins_help,cli_plugins_update},
        {{"schedule-"},cli_schedules_help,cli_schedules_update},
        {{"plan-","goal-history","goal-clear","goal-run","goal-block","goal-complete"},cli_plans_help,cli_plans_update},
        {{"profile-","model-update","model-remove","provider-update","provider-remove"},cli_models_help,cli_models_update},
        {{"project-show","project-search","project-set","project-expanded","project-rebind","project-remove","project-delete","project-references","project-preview","session-search","session-project","session-workspace","session-migration","session-bind","session-clear","session-edit","session-delete","session-delete-batch",
#ifdef __APPLE__
          "session-delete-stopped",
#endif
        },cli_workspace_help,cli_workspace_update},
        {{"agent-","team-"},cli_collab_help,cli_collab_update},
        {{"account-"},cli_accounts_help,cli_accounts_update},
        {{"history-","recovery-","receipt-","trace-"},cli_history_help,cli_history_update},
        {{"skill-","mcp-"},cli_tools_help,cli_tools_update},
        {{"settings-","preferences-"},cli_prefs_help,cli_prefs_update},
        {{"web-search-"},cli_search_help,cli_search_update},
        {{"transcript-"},cli_transcript_help,cli_transcript_update},
        {{"grant-","permission-","shell-"},cli_grants_help,cli_grants_update},
#if defined(__APPLE__) || defined(__linux__)
        {{"helper-"},cli_helpers_help,cli_helpers_update},
#endif
#ifdef __APPLE__
        {{"quota-wait","quota-wait-pause"},cli_quota_wait_help,cli_quota_wait_update},
        {{"remote-host-","command-environment-status"},cli_remote_settings_help,cli_remote_settings_update},
#endif
        {{NULL},NULL,NULL}
    };
    return groups;
}
