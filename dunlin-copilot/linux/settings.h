#ifndef DUNLIN_LINUX_SETTINGS_H
#define DUNLIN_LINUX_SETTINGS_H
#include "client.h"

GtkWidget *copilot_settings_new(LinuxClient *client);
void copilot_settings_section(LinuxClient *,const char *);
void copilot_settings_refresh(LinuxClient *client);
/* GTK 主线程通知运行状态或身份默认权限变化。只更新受影响控件，不重建模型列表。 */
void copilot_settings_chat_state(LinuxClient *client,gboolean permission_changed);
/* Take no client lock before calling. Both results belong to the caller. */
gchar *copilot_model_config(LinuxClient *client, gchar **credential);
gchar *copilot_settings_default_model(LinuxClient *client);
gchar *copilot_read_local_utf8(const gchar *path,gsize limit);
gchar *copilot_pref_read(LinuxClient *client,const gchar *name);
/* Host UI preference, false for an unset/unknown value; no credential access. */
gboolean copilot_pref_enabled(LinuxClient *client,const gchar *name);
gboolean copilot_pref_save(LinuxClient *client,const gchar *name,const gchar *value);
gchar *copilot_model_config_for_id(LinuxClient *client,const gchar *model_id,gchar **credential);
char *copilot_execute_agent(LinuxClient *,dc_store *,const char *job,const char *config,
    const char *secret,const dc_hooks *);
char *copilot_run_message(LinuxClient *,const char *chat,const char *config,const char *input,
    const dc_hooks *,const char *secret,const char *draft,int *committed,const char *knowledge);
void copilot_settings_set_sources(LinuxClient *client,const gchar *chat_id,struct json_object *selection);
void copilot_settings_consume_sources(LinuxClient *client,const gchar *chat_id);
gboolean copilot_settings_apply_theme(LinuxClient *client,const gchar *preference);
void copilot_settings_refresh_themes(LinuxClient *client);
/* Native UI only: caller wipes returned secret; no IPC/tool exposure. */
gchar *copilot_provider_credential(LinuxClient *,struct json_object *provider);
/* 借用选择器中的模型和强度，同步在 GTK 主线程核对显示时的配置版本。 */
void copilot_settings_choose_model(LinuxClient *,const char *model,const char *effort,gint64 revision);
#endif
