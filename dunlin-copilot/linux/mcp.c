#include "mcp.h"
#include "ui.h"
#include "dunlin/native_vault_linux.h"
#include <string.h>
typedef struct {LinuxClient *client;GtkWidget *dialog,*editor,*status,*save,*probe;char *directory;gint64 revision;int refs,closed,working,syncing;} MCPUI;
typedef struct {MCPUI *ui;dc_store *worker;char *reply;} Probe;
static int load_bearer(void *user,const char *directory,const char *binding,char **secret){
 (void)user;dc_linux_vault vault={"org.dunlin.desktop.mcp",directory,0};
 return dc_linux_vault_load_unlocked(&vault,binding,secret);
}
static int save_bearer(void *user,const char *directory,const char *binding,const char *secret){
 (void)user;dc_linux_vault vault={"org.dunlin.desktop.mcp",directory,0};
 return dc_linux_vault_save(&vault,binding,secret);
}
void copilot_mcp_configure_vault(dc_store *store){
 const dc_mcp_vault vault={NULL,load_bearer,save_bearer};dc_mcp_set_vault(store,&vault);
}
static void release(MCPUI *u){if(--u->refs)return;g_free(u->directory);g_free(u);}
static void destroyed(GtkWidget *w,MCPUI *u){(void)w;u->closed=1;release(u);}
static void responded(GtkDialog *d,gint response,gpointer unused){(void)response;(void)unused;gtk_widget_destroy(GTK_WIDGET(d));}
static void edited(GtkTextBuffer *buffer,MCPUI *u){(void)buffer;if(!u->syncing)gtk_label_set_text(GTK_LABEL(u->status),"有未保存的更改，检查连接使用当前已保存的配置。");}
static void save(GtkButton *button,MCPUI *u){
 (void)button;if(u->working||u->client->busy||g_strcmp0(u->directory,u->client->data_dir)){gtk_label_set_text(GTK_LABEL(u->status),"任务正在运行或身份已变化，请稍后重试。");return;}
 GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(u->editor));GtkTextIter begin,end;gtk_text_buffer_get_bounds(buffer,&begin,&end);gchar *raw=gtk_text_buffer_get_text(buffer,&begin,&end,FALSE);
 if(strlen(raw)>65536){g_free(raw);gtk_label_set_text(GTK_LABEL(u->status),"服务器配置超过大小限制。");return;}
 UiJson *rows=json_tokener_parse(raw);g_free(raw);if(!json_object_is_type(rows,json_type_array)){json_object_put(rows);gtk_label_set_text(GTK_LABEL(u->status),"请填写服务器配置 JSON 数组。");return;}
 json_object_get(rows);UiJson *request=ui_op("mcp.save");json_object_object_add(request,"revision",json_object_new_int64(u->revision));json_object_object_add(request,"servers",rows);UiJson *result=ui_call(u->client,UI_WORKSPACE,request);
 if(result&&json_object_equal(rows,ui_get(result,"servers"))){u->revision=json_object_get_int64(ui_get(result,"revision"));u->syncing=1;gtk_text_buffer_set_text(buffer,json_object_to_json_string_ext(ui_get(result,"servers"),JSON_C_TO_STRING_PRETTY),-1);u->syncing=0;gtk_label_set_text(GTK_LABEL(u->status),"已保存，回读配置已显示在上方，下次工具聊天生效。");}
 else gtk_label_set_text(GTK_LABEL(u->status),"未保存或回执不一致。请核对配置；未完成回合需先核对并结束，记录会保留。");
 json_object_put(rows);
 json_object_put(result);
}
static gboolean probe_done(gpointer raw){Probe *job=raw;MCPUI *u=job->ui;if(!u->closed){
 u->working=0;gtk_widget_set_sensitive(u->save,TRUE);gtk_widget_set_sensitive(u->probe,TRUE);UiJson *result=job->reply?json_tokener_parse(job->reply):NULL;
 if(json_object_get_boolean(ui_get(result,"ok"))){UiJson *rows=ui_get(result,"data");GString *message=g_string_new("已连接；尚未执行工具。");for(gsize i=0;i<(gsize)json_object_array_length(rows);i++){UiJson *row=json_object_array_get_idx(rows,i);g_string_append_printf(message,"\n%s",ui_text(row,"alias"));}gtk_label_set_text(GTK_LABEL(u->status),message->str);g_string_free(message,TRUE);}
 else {
 const char *error=ui_text(result,"error");
 GString *message=g_string_new(!strcmp(error,"mcp_catalog_limit")?"目录超过读取额度。可配置 messageBytes（最多 4194304）和 catalogBytes（最多 8388608）。":
    !strcmp(error,"mcp_tool_selection_required")?"请在 allowedTools 中选择需要的工具原名：":
    !strcmp(error,"mcp_selected_tool_missing")?"允许列表包含缺失工具，请核对工具原名。":
    !strcmp(error,"mcp_credential_unavailable")?"无法读取 MCP 凭据，请检查凭据库。":
    !strcmp(error,"mcp_auth_required")?"MCP 服务器拒绝了当前认证，请核对凭据。":
    !strcmp(error,"mcp_tls_verification_failed")?"MCP 服务器证书验证失败，请检查服务器地址、证书和系统信任设置。":
    "连接失败，请核对路径、运行依赖和网络。");
 UiJson *rows=ui_get(result,"data");if(json_object_is_type(rows,json_type_array))for(gsize i=0;i<(gsize)json_object_array_length(rows);i++)g_string_append_printf(message,"\n%s",ui_text(json_object_array_get_idx(rows,i),"alias"));
 gtk_label_set_text(GTK_LABEL(u->status),message->str);g_string_free(message,TRUE);}
 json_object_put(result);
 }dc_free(job->reply);release(u);g_free(job);return G_SOURCE_REMOVE;}
static gpointer probe_work(gpointer raw){Probe *job=raw;job->reply=dc_workspace_request(job->worker,"{\"op\":\"mcp.probe\"}");dc_close(job->worker);g_idle_add(probe_done,job);return NULL;}
static void probe(GtkButton *button,MCPUI *u){
 (void)button;if(u->working||u->client->busy||g_strcmp0(u->directory,u->client->data_dir))return;
 g_mutex_lock(&u->client->lock);dc_store *worker=dc_open_agent_worker(u->client->store);g_mutex_unlock(&u->client->lock);if(!worker){gtk_label_set_text(GTK_LABEL(u->status),"无法打开独立的连接检查。");return;}
 u->working=1;u->refs++;gtk_widget_set_sensitive(u->save,FALSE);gtk_widget_set_sensitive(u->probe,FALSE);gtk_label_set_text(GTK_LABEL(u->status),"正在检查启用的服务器与工具列表…");Probe *job=g_new0(Probe,1);job->ui=u;job->worker=worker;g_thread_unref(g_thread_new("native-mcp-probe",probe_work,job));
}
static void edit_credential(GtkButton *button,MCPUI *u){
 (void)button;
 if(u->working||u->client->busy||g_strcmp0(u->directory,u->client->data_dir))return;
 UiJson *settings=ui_call(u->client,UI_WORKSPACE,ui_op("mcp.list"));
 UiJson *rows=ui_get(settings,"servers");
 if(!json_object_is_type(rows,json_type_array)){json_object_put(settings);return;}
 GtkWidget *choices=gtk_combo_box_text_new();g_object_ref_sink(choices);
 for(size_t i=0;i<json_object_array_length(rows);i++){
  UiJson *row=json_object_array_get_idx(rows,i);
  if(strcmp(ui_text(row,"authentication"),"bearer"))continue;
  const char *name=ui_text(row,"serverName");gchar *label=g_strdup_printf("%s · %s",name,ui_text(row,"url"));
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(choices),name,label);g_free(label);
 }
 gtk_combo_box_set_active(GTK_COMBO_BOX(choices),0);
 if(!gtk_combo_box_get_active_id(GTK_COMBO_BOX(choices))){
  gtk_label_set_text(GTK_LABEL(u->status),"请先保存使用 Bearer 凭据的 HTTPS 服务器。");
  g_object_unref(choices);json_object_put(settings);return;
 }
 u->refs++;
 GtkWidget *dialog=gtk_dialog_new_with_buttons("MCP 凭据",GTK_WINDOW(u->dialog),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
   "取消",GTK_RESPONSE_CANCEL,"移除凭据",GTK_RESPONSE_REJECT,"保存凭据",GTK_RESPONSE_ACCEPT,NULL);
 GtkWidget *body=gtk_dialog_get_content_area(GTK_DIALOG(dialog));gtk_container_set_border_width(GTK_CONTAINER(body),16);
 gtk_box_pack_start(GTK_BOX(body),choices,FALSE,FALSE,6);
 GtkWidget *entry=gtk_entry_new();gtk_entry_set_visibility(GTK_ENTRY(entry),FALSE);
 gtk_entry_set_input_purpose(GTK_ENTRY(entry),GTK_INPUT_PURPOSE_PASSWORD);gtk_entry_set_placeholder_text(GTK_ENTRY(entry),"Bearer 令牌");
 gtk_box_pack_start(GTK_BOX(body),entry,FALSE,FALSE,6);gtk_widget_show_all(dialog);
 gint result=gtk_dialog_run(GTK_DIALOG(dialog));
 if((result==GTK_RESPONSE_ACCEPT||result==GTK_RESPONSE_REJECT)&&!u->closed&&!u->client->busy&&!g_strcmp0(u->directory,u->client->data_dir)){
  const char *name=gtk_combo_box_get_active_id(GTK_COMBO_BOX(choices)),*url=NULL;
  for(size_t i=0;name&&i<json_object_array_length(rows);i++){
   UiJson *row=json_object_array_get_idx(rows,i);
   if(!strcmp(name,ui_text(row,"serverName"))){url=ui_text(row,"url");break;}
  }
  const char *secret=result==GTK_RESPONSE_REJECT?NULL:gtk_entry_get_text(GTK_ENTRY(entry));
  g_mutex_lock(&u->client->lock);
  int saved=dc_mcp_save_bearer(u->client->store,name,url,secret);
  g_mutex_unlock(&u->client->lock);
  gtk_label_set_text(GTK_LABEL(u->status),saved?"凭据已更新。":"无法更新凭据，请核对服务器、凭据库和未完成的回合。");
 }
 if(!u->closed){gtk_entry_set_text(GTK_ENTRY(entry),"");gtk_widget_destroy(dialog);}
 g_object_unref(choices);json_object_put(settings);release(u);
}
void copilot_mcp_open(GtkButton *button,LinuxClient *client){
 if(client->busy){copilot_status(client,"请先停止当前任务，再配置 MCP。");return;}
 UiJson *settings=ui_call(client,UI_WORKSPACE,ui_op("mcp.list"));if(!settings)return;
 MCPUI *u=g_new0(MCPUI,1);u->client=client;u->refs=1;u->directory=g_strdup(client->data_dir);u->revision=json_object_get_int64(ui_get(settings,"revision"));
 u->dialog=gtk_dialog_new_with_buttons("MCP 工具",ui_window_owner(button?GTK_WIDGET(button):NULL,client->window),GTK_DIALOG_DESTROY_WITH_PARENT,"关闭",GTK_RESPONSE_CLOSE,NULL);gtk_window_set_default_size(GTK_WINDOW(u->dialog),760,640);
 GtkWidget *body=gtk_dialog_get_content_area(GTK_DIALOG(u->dialog));gtk_container_set_border_width(GTK_CONTAINER(body),18);gtk_box_set_spacing(GTK_BOX(body),12);
 gtk_box_pack_start(GTK_BOX(body),ui_label("启用的服务器会在工具聊天开始时启动。每次工具调用仍需审批；客户端由原生 C 实现。"),FALSE,FALSE,0);
 gtk_box_pack_start(GTK_BOX(body),ui_label("服务器配置 JSON 数组；stdio 使用 serverName、enabled、command、args、env、cwd。HTTP 使用 transport: streamable-http 与 url。HTTPS 可用 authentication: bearer，令牌通过“管理凭据…”存入凭据库。allowedTools 选择工具，messageBytes、catalogBytes、toolResultBytes 调整额度。"),FALSE,FALSE,0);
 GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);gtk_widget_set_vexpand(scroll,TRUE);u->editor=gtk_text_view_new();gtk_text_view_set_monospace(GTK_TEXT_VIEW(u->editor),TRUE);gtk_container_add(GTK_CONTAINER(scroll),u->editor);gtk_box_pack_start(GTK_BOX(body),scroll,TRUE,TRUE,0);
 const char *config=json_object_to_json_string_ext(ui_get(settings,"servers"),JSON_C_TO_STRING_PRETTY);gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(u->editor)),config,-1);json_object_put(settings);
 GtkWidget *actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);gtk_box_pack_start(GTK_BOX(body),actions,FALSE,FALSE,0);u->save=ui_button(actions,"保存服务器",G_CALLBACK(save),u);u->probe=ui_button(actions,"检查已保存的连接与工具列表",G_CALLBACK(probe),u);ui_button(actions,"管理凭据…",G_CALLBACK(edit_credential),u);u->status=ui_label("");gtk_label_set_selectable(GTK_LABEL(u->status),TRUE);gtk_box_pack_start(GTK_BOX(body),u->status,FALSE,FALSE,0);
 g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(u->editor)),"changed",G_CALLBACK(edited),u);
 g_signal_connect(u->dialog,"response",G_CALLBACK(responded),NULL);g_signal_connect(u->dialog,"destroy",G_CALLBACK(destroyed),u);gtk_widget_show_all(u->dialog);
}
