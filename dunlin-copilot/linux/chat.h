#ifndef DUNLIN_COPILOT_LINUX_CHAT_H
#define DUNLIN_COPILOT_LINUX_CHAT_H

#include "client.h"

GtkWidget *copilot_chat_new(LinuxClient *client);
GtkWidget *copilot_projects_new(LinuxClient *client);
void copilot_chat_refresh(LinuxClient *client);
/* GTK 主线程借用已提交的注册表，仅更新目标提示，不能因此刷新消息或重写草稿。 */
void copilot_chat_sync_model_caption(LinuxClient *client,struct json_object *registry);
/* 仅使用本身份刚刷新过的聊天列表。未保存输入或目标未成功展示时返回假。 */
gboolean copilot_chat_open(LinuxClient *client,const char *id);
void copilot_chat_stop(LinuxClient *client);
/* 主线程在销毁窗口或切换身份前调用。返回假时原窗口仍持有未提交输入，必须保留。 */
gboolean copilot_chat_try_flush(LinuxClient *client);
void copilot_chat_flush(LinuxClient *client);
GtkWidget *copilot_skill_draft_edit(LinuxClient *,GtkWindow *,struct json_object *draft);
void copilot_native_start(LinuxClient *client);
void copilot_native_stop(LinuxClient *client);

#endif
