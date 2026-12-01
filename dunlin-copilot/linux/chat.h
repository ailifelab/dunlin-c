#ifndef DUNLIN_COPILOT_LINUX_CHAT_H
#define DUNLIN_COPILOT_LINUX_CHAT_H

#include "client.h"

GtkWidget *copilot_chat_new(LinuxClient *client);
GtkWidget *copilot_projects_new(LinuxClient *client);
void copilot_chat_refresh(LinuxClient *client);
void copilot_chat_stop(LinuxClient *client);
void copilot_chat_flush(LinuxClient *client);
GtkWidget *copilot_skill_draft_edit(LinuxClient *,GtkWindow *,struct json_object *draft);
void copilot_native_start(LinuxClient *client);
void copilot_native_stop(LinuxClient *client);

#endif
