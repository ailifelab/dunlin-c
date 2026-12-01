#include "web_search_settings.h"
#include "dunlin/native_vault_linux.h"

static int load_key(void *user,const char *identity,const char *reference,char **secret)
{
    (void)user;
    dc_linux_vault vault={"org.dunlin.desktop.web-search",identity,0};
    return dc_linux_vault_load_unlocked(&vault,reference,secret);
}

static int save_key(void *user,const char *identity,const char *reference,const char *secret)
{
    (void)user;
    dc_linux_vault vault={"org.dunlin.desktop.web-search",identity,0};
    return dc_linux_vault_save(&vault,reference,secret);
}

void copilot_web_search_configure_vault(dc_store *store)
{
    const dc_web_search_vault vault={NULL,load_key,save_key};
    dc_web_search_set_vault(store,&vault);
}

void copilot_web_search_open(GtkButton *button,LinuxClient *client)
{
    dc_web_search_settings settings;
    if (client->busy || !dc_web_search_get_settings(client->store,&settings)) {
        copilot_status(client,"无法打开网页搜索设置，请在当前任务结束后重试。");
        return;
    }
    char *identity=g_strdup(client->data_dir);
    GtkWidget *dialog=gtk_dialog_new_with_buttons("网页搜索 · Exa",
        ui_window_owner(GTK_WIDGET(button),client->window),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
        "取消",GTK_RESPONSE_CANCEL,"保存并启用",GTK_RESPONSE_ACCEPT,NULL);
    g_object_ref_sink(dialog);
    if (settings.enabled || settings.pending_cleanup)
        gtk_dialog_add_button(GTK_DIALOG(dialog),"停用并移除凭据",GTK_RESPONSE_REJECT);
    GtkWidget *content=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *key=gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(key),FALSE);
    gtk_entry_set_input_purpose(GTK_ENTRY(key),GTK_INPUT_PURPOSE_PASSWORD);
    gtk_entry_set_placeholder_text(GTK_ENTRY(key),"Exa API 密钥");
    atk_object_set_name(gtk_widget_get_accessible(key),"Exa API 密钥");
    gtk_box_pack_start(GTK_BOX(content),ui_label(settings.enabled?"网页搜索已启用":"网页搜索未启用"),FALSE,FALSE,8);
    if (settings.pending_cleanup)
        gtk_box_pack_start(GTK_BOX(content),ui_label("有已停用的凭据待从密钥环清理。"),FALSE,FALSE,8);
    gtk_box_pack_start(GTK_BOX(content),key,FALSE,FALSE,8);
    g_object_ref(key);
    gtk_widget_show_all(dialog);
    gint response=gtk_dialog_run(GTK_DIALOG(dialog));
    if ((response==GTK_RESPONSE_ACCEPT || response==GTK_RESPONSE_REJECT) && !client->busy &&
        g_strcmp0(identity,client->data_dir)==0) {
        dc_web_search_save_status status=dc_web_search_save_settings(client->store,settings.revision,
            response==GTK_RESPONSE_ACCEPT?gtk_entry_get_text(GTK_ENTRY(key)):NULL);
        const char *message="无法更新网页搜索设置，请检查密钥和密钥环。";
        if (status==DC_WEB_SEARCH_SAVED) {
            dc_web_search_settings latest;
            if (dc_web_search_get_settings(client->store,&latest) && latest.pending_cleanup)
                message="设置已保存。有已停用的凭据待清理。";
            else
                message=response==GTK_RESPONSE_ACCEPT?"Exa 密钥已保存。":"网页搜索已停用。";
        } else if (status==DC_WEB_SEARCH_STALE)
            message="网页搜索设置已变更，请重新打开。";
        copilot_status(client,message);
    }
    gtk_entry_set_text(GTK_ENTRY(key),"");
    gtk_widget_destroy(dialog);
    g_object_unref(key);
    g_object_unref(dialog);
    g_free(identity);
}
