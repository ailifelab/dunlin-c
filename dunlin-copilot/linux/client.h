#ifndef DUNLIN_COPILOT_LINUX_CLIENT_H
#define DUNLIN_COPILOT_LINUX_CLIENT_H

#include <gtk/gtk.h>
#include <json-c/json.h>
#include "dunlin/desktop.h"
#include "dunlin/identity.h"
#include "dunlin/native_task_service.h"

typedef struct {
    dc_store *store;
    dc_identity_catalog *identities;
    GtkApplication *application;
    gchar *root_dir;
    gchar *pending_identity;
    GtkWidget *approval;
    gboolean closing;
    guint transition;
    guint index_timer;
    gint indexing;
    GCancellable *index_cancel;
    GCancellable *query_cancel;
    guint query_workers;
    gint local_index_wake;
    gint local_index_error;
    gint64 local_index_retry_at;
    gint service_cancel;
    dc_native_service *native_service;
    guint native_timer;
    gboolean native_dispatching, enable_mcp;
    GtkWindow *window;
    GtkStack *pages;
    GtkWindow *settings_window;
    GtkStack *settings_pages;
    GtkWidget *status;
    GtkWidget *permissions;
    GtkWidget *tools;
    GtkWidget *extensions;
    gchar *data_dir;
    gchar *identity_id;
    gchar *chat_id;
    gchar *project_id;
    gchar *model_id;
    gboolean busy;
    /* 工作线程已结束模型和工具调用，主线程仍需等归档、刷新及句柄释放。 */
    gint native_finishing;
    GMutex lock;
} LinuxClient;

void copilot_status(LinuxClient *client, const gchar *message);
void copilot_show(LinuxClient *client, const gchar *page);
int copilot_chat_approval(LinuxClient *client, const char *tool, const char *arguments);
GtkWidget *copilot_chat_new(LinuxClient *client);
GtkWidget *copilot_projects_new(LinuxClient *client);
void copilot_chat_refresh(LinuxClient *client);
void copilot_chat_stop(LinuxClient *client);
GtkWidget *copilot_settings_new(LinuxClient *client);
void copilot_settings_refresh(LinuxClient *client);
gchar *copilot_model_config(LinuxClient *client, gchar **credential);

#endif
