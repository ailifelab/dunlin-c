#include "dunlin/native_vault_linux.h"
#include "dunlin/account_credentials.h"
#include "native_vault_optional.h"
#include "settings.h"
#include "dunlin/our_free_model.h"
#include "chat.h"
#include "provider_models.h"
#include "deepseek.h"
#include "mcp.h"
#include "web_search_settings.h"
#include "local_index.h"
#include "ui.h"
#include "dunlin/context_budget.h"
#include <libsecret/secret.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct json_object Json;
/* 服务商 ID 允许字母、数字、横线和下划线。独立连接使用不会冲突的界面标识。 */
static const char standalone_group[]="@standalone";
typedef struct {
    LinuxClient *client;
    GtkWidget *page, *providers, *models, *selected, *theme, *text_size, *notice;
    GtkWidget *switch_button,*default_button;
    GtkWidget *permission_value,*permission_reset;
    GtkWidget *model_group,*model_inventory,*send_key,*completion_notice,*public_reasoning,*ptc_only;
    GtkWidget *inbox_auto_turn;
    GtkWidget *suggest_skill_drafts;
    GHashTable *batch_ids;
    CopilotSettingsPager provider_pager,legacy_pager;
    const char *focus_provider,*focus_model;
    GtkWidget *retry_read,*inventory_view;
    gchar *saved_provider,*saved_model;
    gint64 saved_revision,loaded_revision;
    gboolean saved_discover,saved_cleanup;
    gchar *displayed_group,*displayed_theme;
    gboolean syncing,had_providers,discover,busy;
    Json *theme_rows;
    GtkCssProvider *palette;
} Settings;

static Json *field(Json *obj, const char *key)
{
    Json *result = NULL;
    if (obj) json_object_object_get_ex(obj, key, &result);
    return result;
}
static const char *strfield(Json *obj, const char *key)
{
    Json *value = field(obj,key);
    return value && json_object_is_type(value,json_type_string) ? json_object_get_string(value) : "";
}
static gint64 number(Json *obj, const char *key) { return json_object_get_int64(field(obj,key)); }
static void putstr(Json *obj,const char *key,const char *s) { json_object_object_add(obj,key,json_object_new_string(s?s:"")); }
static void putint(Json *obj,const char *key,gint64 n) { json_object_object_add(obj,key,json_object_new_int64(n)); }
static gboolean set_thinking_control(Json *m,const char *effort){
 gboolean toggle=json_object_get_boolean(field(m,"thinkingToggleSupported"))&&!strcmp(strfield(m,"protocolName"),"chat");
 if(!strcmp(effort,"thinking-on")||!strcmp(effort,"thinking-off")){
  if(!toggle)return FALSE;
  json_object_object_del(m,"reasoningEffort");json_object_object_add(m,"enableThinking",json_object_new_boolean(!strcmp(effort,"thinking-on")));return TRUE;
 }
 if(!strcmp(effort,"default")){json_object_object_del(m,"reasoningEffort");if(toggle)json_object_object_del(m,"enableThinking");}
 else {putstr(m,"reasoningEffort",effort);if(toggle)json_object_object_add(m,"enableThinking",json_object_new_boolean(1));}
 return TRUE;
}
static const char *thinking_control(Json *m){
 const char *effort=strfield(m,"reasoningEffort");if(*effort&&strcmp(effort,"default"))return effort;
 if(json_object_get_boolean(field(m,"thinkingToggleSupported"))&&!strcmp(strfield(m,"protocolName"),"chat")&&field(m,"enableThinking"))return json_object_get_boolean(field(m,"enableThinking"))?"thinking-on":"thinking-off";
 return "default";
}
static Json *operation(const char *op) { Json *r=json_object_new_object();putstr(r,"op",op);return r; }
static Json *lookup(Json *rows,const char *id)
{
    if (!id || !json_object_is_type(rows,json_type_array)) return NULL;
    for (gsize i=0;i<(gsize)json_object_array_length(rows);i++) {
        Json *row=json_object_array_get_idx(rows,i);
        if (g_strcmp0(id,strfield(row,"id"))==0) return row;
    }
    return NULL;
}
static void copy_field(Json *to,const char *k,Json *from,const char *source)
{
    Json *v=field(from,source);
    if (v) json_object_object_add(to,k,json_object_get(v));
    else json_object_object_del(to,k);
}
/* All incoming requests are owned; only data is returned from the envelope. */
static Json *request(LinuxClient *client, Json *req, gchar **error)
{
    Json *value=NULL;
    g_mutex_lock(&client->lock);
    char *raw=dc_workspace_request(client->store,json_object_to_json_string_ext(req,JSON_C_TO_STRING_PLAIN));
    g_mutex_unlock(&client->lock);
    Json *reply=raw?json_tokener_parse(raw):NULL;
    if (reply && json_object_get_boolean(field(reply,"ok"))) value=json_object_get(field(reply,"data"));
    else if (error) *error=g_strdup(reply?strfield(reply,"error"):"configuration_storage_error");
    json_object_put(reply);
    dc_free(raw);
    json_object_put(req);
    return value;
}
static void notify(Settings *s,const gchar *message)
{
    if(s->notice){gtk_label_set_text(GTK_LABEL(s->notice),message?message:"");gtk_widget_set_tooltip_text(s->notice,message&&*message?message:NULL);gtk_widget_set_visible(s->notice,message&&*message);}
    copilot_status(s->client,message?message:"");
}
static void failed(Settings *s,const gchar *title,gchar *error)
{
    gchar *message=g_strdup_printf("%s · %s",title,error?error:"本地服务不可用");
    notify(s,message);g_free(error);g_free(message);
}
static const char busy_notice[]="当前任务仍在运行，请在回合结束后修改配置。";
static gboolean editable(Settings *s)
{
    if (s->client->closing || s->client->pending_identity || s->client->transition) return FALSE;
    if (!s->client->busy) return TRUE;
    notify(s,busy_notice);return FALSE;
}
static void reveal_models(Settings *s,const char *provider,const char *model,gboolean discover)
{
    /* 导航同步刷新一次。借用目标只在这次保存生效，普通浏览不会重连。 */
    s->focus_provider=provider;
    s->focus_model=model;
    s->discover=discover;
    if(s->client->settings_window)copilot_show(s->client,"model-settings");
    else copilot_settings_section(s->client,"模型");
    s->focus_provider=NULL;
    s->focus_model=NULL;
    s->discover=FALSE;
}
/* 提交与读回是两个结果。重试仅重读配置，且只允许检查本次提交的那一版连接。 */
static void reload_saved(GtkButton *button,Settings *s)
{
    if(button&&!editable(s))return;
    s->loaded_revision=-1;
    if(s->saved_provider)reveal_models(s,s->saved_provider,s->saved_model,s->saved_discover);
    else copilot_settings_refresh(s->client);
    if(s->loaded_revision<0){
        gtk_widget_show(s->retry_read);
        gtk_widget_set_sensitive(s->model_group,FALSE);
        gtk_widget_set_sensitive(s->model_inventory,FALSE);
        notify(s,s->saved_cleanup?"已保存，旧凭据未能删除。请重新读取配置后检查连接。":
                 s->saved_discover?"已保存，但未能读取新配置，尚未检查连接。请重新读取配置。":
                 "已保存，但未能更新列表。请重新读取配置。");
    }else if(s->loaded_revision!=s->saved_revision){
        notify(s,s->saved_cleanup?"旧凭据未能删除，配置又有变化。请核对当前连接。":
                 "配置又有变化，请核对最新列表。未自动检查连接。");
    }else notify(s,s->saved_cleanup?"配置已保存，旧凭据未能从系统钥匙串删除。":
                   s->saved_model?"模型已保存。":"服务商已保存。");
}
static void show_saved(Settings *s,const char *provider,const char *model,gint64 revision,
                       gboolean discover,gboolean cleanup)
{
    g_free(s->saved_provider);g_free(s->saved_model);
    s->saved_provider=g_strdup(provider);
    s->saved_model=g_strdup(model);
    s->saved_revision=revision;
    s->saved_discover=discover;
    s->saved_cleanup=cleanup;
    reload_saved(NULL,s);
}
static dc_linux_vault native_vault(LinuxClient *c){dc_linux_vault value={"org.dunlin.Copilot.Provider",c->data_dir,0};return value;}
static gboolean secret_write(LinuxClient *c,const gchar *id,const gchar *key,GError **err){
 dc_linux_vault vault=native_vault(c);if(dc_linux_vault_save(&vault,id,key))return TRUE;g_set_error_literal(err,g_quark_from_static_string("dunlin-vault"),(int)vault.status,"Native credential store unavailable");return FALSE;
}
static gboolean secret_remove(LinuxClient *c,const gchar *id){if(!id||!*id)return TRUE;dc_linux_vault vault=native_vault(c);return dc_linux_vault_save(&vault,id,NULL);}
static char *model_credential(LinuxClient *c,const char *auth,const char *id,int *error){dc_linux_vault native=native_vault(c);dc_model_vault vault={&native,dc_linux_vault_load,dc_linux_vault_save};return dc_account_model_credential(c->data_dir,auth&&*auth?auth:"auto",id,&vault,error);}
char *copilot_execute_agent(LinuxClient *c,dc_store *store,const char *job,const char *config,
    const char *secret,const dc_hooks *hooks)
{
    dc_linux_vault native=native_vault(c);
    dc_model_vault vault={&native,dc_linux_vault_load,dc_linux_vault_save};
    return copilot_local_execute_agent(c,store,job,config,secret,hooks,&vault);
}
char *copilot_run_message(LinuxClient *c,const char *chat,const char *config,const char *input,
    const dc_hooks *hooks,const char *secret,const char *draft,int *committed,const char *knowledge)
{
    dc_linux_vault native=native_vault(c);
    dc_model_vault vault={&native,dc_linux_vault_load,dc_linux_vault_save};
    return copilot_local_run_message(c,chat,config,input,hooks,secret,draft,committed,&vault,knowledge);
}
static gchar *pref_path(LinuxClient *c) {return g_build_filename(c->data_dir,"linux-settings.ini",NULL);}
gchar *copilot_pref_read(LinuxClient *c,const gchar *kind)
{
    GKeyFile *kf=g_key_file_new();gchar *p=pref_path(c);
    g_key_file_load_from_file(kf,p,G_KEY_FILE_NONE,NULL);
    gchar *v=g_key_file_get_string(kf,"interface",kind,NULL);
    g_key_file_unref(kf);g_free(p);return v;
}
gboolean copilot_pref_enabled(LinuxClient *c,const gchar *kind){gchar *v=copilot_pref_read(c,kind);gboolean enabled=!g_strcmp0(v,"true");g_free(v);return enabled;}
gboolean copilot_pref_save(LinuxClient *c,const gchar *kind,const gchar *val)
{
    gchar *p=pref_path(c);GKeyFile *kf=g_key_file_new();
    g_key_file_load_from_file(kf,p,G_KEY_FILE_NONE,NULL);
    g_key_file_set_string(kf,"interface",kind,val);
    gsize n=0;gchar *data=g_key_file_to_data(kf,&n,NULL);
    gboolean ok=g_file_set_contents(p,data,(gssize)n,NULL);
    g_free(data);g_key_file_unref(kf);g_free(p);return ok;
}
static gchar *source_key(LinuxClient *c,const gchar *chat)
{
    return g_strdup_printf("%s\n%s",c->data_dir,chat?chat:"");
}
void copilot_settings_set_sources(LinuxClient *c,const gchar *chat,Json *selection)
{
    if(!chat||!*chat||!c->window)return;
    GHashTable *choices=g_object_get_data(G_OBJECT(c->window),"dunlin-source-selections");
    if(!choices){
        choices=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
        g_object_set_data_full(G_OBJECT(c->window),"dunlin-source-selections",choices,(GDestroyNotify)g_hash_table_unref);
    }
    gchar *key=source_key(c,chat);
    if(selection)g_hash_table_replace(choices,key,g_strdup(json_object_to_json_string_ext(selection,JSON_C_TO_STRING_PLAIN)));
    else {g_hash_table_remove(choices,key);g_free(key);}
}
void copilot_settings_consume_sources(LinuxClient *c,const gchar *chat) {copilot_settings_set_sources(c,chat,NULL);}
static Json *source_selection(LinuxClient *c,const gchar *chat)
{
    if(!c->window || !chat)return NULL;
    GHashTable *choices=g_object_get_data(G_OBJECT(c->window),"dunlin-source-selections");
    if(!choices)return NULL;
    gchar *key=source_key(c,chat);const char *raw=g_hash_table_lookup(choices,key);
    Json *value=raw?json_tokener_parse(raw):NULL;g_free(key);return value;
}
static gboolean uses_secret(Json *cfg)
{
    return g_strcmp0(strfield(cfg,"desktop_auth"),"none")!=0
        && (g_strcmp0(strfield(cfg,"desktop_auth"),"bearer")==0 || number(cfg,"desktop_credential_revision")>0);
}
static void runtime_budget(LinuxClient *client,Json *cfg,Json *model)
{
    guint64 output=(guint64)number(model,"maxOutput");
    dc_context_capabilities caps={.model_limit=(guint64)number(model,"contextLimit"),.deployment_limit=(guint64)number(model,"deploymentLimit"),
        .selected_limit=(guint64)number(model,"contextBudget"),.client_limit=4194304,.output_limit=(guint64)number(model,"outputLimit"),.requested_output=output,
        .overhead_reserve=field(model,"contextReserve")?(guint64)number(model,"contextReserve"):512};
    guint64 advertised=(guint64)number(model,"advertisedOutputLimit");
    if (advertised && (!caps.output_limit || caps.output_limit>advertised)) caps.output_limit=advertised;
    if (!caps.output_limit) caps.output_limit=65536;
    dc_context_range range;
    guint64 input=(guint64)number(model,"inputLimit");
    if (dc_context_budget_with_input_limit(&caps,input,&range)!=DC_CONTEXT_VALID) return;
    Json *policy=json_object_new_object();
    if(input)putint(policy,"inputLimit",input);
    putint(policy,"modelLimit",caps.model_limit);putint(policy,"deploymentLimit",caps.deployment_limit);
    putint(policy,"selectedLimit",range.selected);putint(policy,"outputLimit",caps.output_limit);
    putint(policy,"requestedOutput",output);putint(policy,"reserve",caps.overhead_reserve);
    gchar *preference=copilot_pref_read(client,"compression"),*automatic=copilot_pref_read(client,"automatic-compression");
    const char *strategy=strfield(model,"compactionStrategy");
    if (!*strategy && preference)strategy=preference;
    if (!g_strcmp0(strategy,"external")){
        gchar *ref=copilot_pref_read(client,"compression-extension");Json *external=ref?json_tokener_parse(ref):NULL;
        if (external)json_object_object_add(policy,"external",external);
        g_free(ref);
    }
    putstr(policy,"strategy",*strategy?strategy:"semantic");json_object_object_add(policy,"automatic",json_object_new_boolean(g_strcmp0(automatic,"false")!=0));g_free(preference);g_free(automatic);
    json_object_object_add(policy,"threshold",json_object_new_double(0.8));putint(policy,"retainTurns",2);putint(policy,"summaryOutput",MIN(range.output,1024));
    putint(cfg,"max_tokens",range.output);json_object_object_add(cfg,"desktop_context",policy);
}

static gchar *resolve_model(LinuxClient *c,const gchar *explicit_model,gchar **credential)
{
    if (!credential) return NULL;
    *credential=NULL;
    Json *registry=request(c,operation("config.list"),NULL);
    if (!registry){if(!explicit_model)copilot_status(c,"模型设置暂时不可用，请重试。");return NULL;}
    gchar *id=g_strdup(explicit_model?explicit_model:c->model_id);
    if (!explicit_model && c->chat_id && *c->chat_id) {
        Json *q=operation("chats.metadata");putstr(q,"id",c->chat_id);
        Json *meta=request(c,q,NULL);
        if (!meta) {copilot_status(c,"无法读取当前聊天的模型设置，请重试。");g_free(id);json_object_put(registry);return NULL;}
        const gchar *bound=strfield(meta,"model");
        g_free(id);id=*bound?g_strdup(bound):NULL;
        json_object_put(meta);
    }
    if (!explicit_model && (!c->chat_id || !*c->chat_id) && (!id || !*id)) {g_free(id);id=copilot_pref_read(c,"default-model");}
    Json *models=field(registry,"models");
    Json *model=lookup(models,id);
    if (!model) {if(!explicit_model)copilot_status(c,"原模型配置已移除，请通过输入区的模型按钮重新选择。");g_free(id);json_object_put(registry);return NULL;}
    Json *q=operation("config.model");putstr(q,"id",id);putint(q,"revision",number(registry,"revision"));
    Json *cfg=request(c,q,NULL);g_free(id);
    if (!cfg) {if(!explicit_model)copilot_status(c,"无法加载当前模型，请检查模型参数或重试。");json_object_put(registry);return NULL;}
    gboolean needs=uses_secret(cfg);const char *credential_id=strfield(cfg,"desktop_credential_id");
    if (!*credential_id) credential_id=strfield(model,"id");
    char *key=NULL;int credential_error=0;
    if(needs)key=model_credential(c,strfield(cfg,"desktop_auth"),credential_id,&credential_error);
    if(needs&&(!key||!*key)){
        if(!explicit_model){
            const char *message=credential_error==DC_CREDENTIAL_SIGN_IN?
                "当前账号凭据不可用，请在服务商设置中检查登录状态。":
                credential_error==DC_CREDENTIAL_VAULT?"无法读取系统钥匙串，请解锁后重试。":
                "当前服务商没有可用密钥，请在服务商设置中检查认证方式。";
            copilot_status(c,message);
        }
        dc_free(key);json_object_put(cfg);json_object_put(registry);return NULL;
    }
    runtime_budget(c,cfg,model);
    Json *selection=explicit_model?NULL:source_selection(c,c->chat_id);
    if(selection&&!field(cfg,"desktop_context")){
        copilot_status(c,"请先确认当前模型的上下文上限，再重新包含已选择的来源。");
        if(key){for(volatile char *p=key;*p;p++)*p=0;dc_free(key);}
        json_object_put(selection);json_object_put(cfg);json_object_put(registry);return NULL;
    }
    if(selection)json_object_object_add(field(cfg,"desktop_context"),"reinclude",selection);
    *credential=g_strdup(key?key:"");
    if(key){for(volatile char *p=key;*p;p++)*p=0;dc_free(key);}
    gchar *mem=copilot_pref_read(c,"memory"),*rag=copilot_pref_read(c,"rag");
    if (!g_strcmp0(mem,"true") || !g_strcmp0(rag,"true")) {
        Json *knowledge=json_object_new_object();json_object_object_add(knowledge,"memory",json_object_new_boolean(!g_strcmp0(mem,"true")));
        json_object_object_add(knowledge,"rag",json_object_new_boolean(!g_strcmp0(rag,"true")));json_object_object_add(cfg,"desktop_knowledge",knowledge);
    }
    g_free(mem);g_free(rag);
    char *result=g_strdup(json_object_to_json_string_ext(cfg,JSON_C_TO_STRING_PLAIN));
    json_object_put(cfg);json_object_put(registry);return result;
}

static GtkWidget *label(const gchar *text)
{
    GtkWidget *w=gtk_label_new(text);gtk_label_set_xalign(GTK_LABEL(w),0);
    gtk_label_set_line_wrap(GTK_LABEL(w),TRUE);return w;
}
static GtkWidget *form_grid(void)
{
    GtkWidget *grid=gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid),10);gtk_grid_set_column_spacing(GTK_GRID(grid),12);
    gtk_container_set_border_width(GTK_CONTAINER(grid),16);
    return grid;
}
static GtkWidget *form(GtkWidget *dialog)
{
    GtkWidget *grid=form_grid();
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),grid,TRUE,TRUE,0);
    return grid;
}
static void show_editor(GtkWidget *dialog,GtkWidget *grid,GtkWidget *feedback,GtkWidget *first)
{
    /* 只让字段滚动。即使窗口很矮，校验提示和对话框原有的操作按钮也留在底部。 */
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_overlay_scrolling(GTK_SCROLLED_WINDOW(scroll),FALSE);
    gtk_widget_set_valign(grid,GTK_ALIGN_START);
    gtk_container_add(GTK_CONTAINER(scroll),grid);
    gtk_box_pack_start(GTK_BOX(area),scroll,TRUE,TRUE,0);
    gtk_label_set_line_wrap_mode(GTK_LABEL(feedback),PANGO_WRAP_WORD_CHAR);
    gtk_widget_set_margin_start(feedback,16);
    gtk_widget_set_margin_end(feedback,16);
    gtk_widget_set_margin_bottom(feedback,8);
    gtk_box_pack_start(GTK_BOX(area),feedback,FALSE,FALSE,0);
    gtk_widget_show_all(area);

    /* 按实际表单宽度测量换行后的高度，避免按最小列宽估高留下大片空白。 */
    gint height=0,limit=480;
    gtk_widget_get_preferred_height_for_width(grid,492,NULL,&height);
    GtkWindow *owner=gtk_window_get_transient_for(GTK_WINDOW(dialog));
    GdkWindow *window=owner?gtk_widget_get_window(GTK_WIDGET(owner)):NULL;
    if(window){
        GdkMonitor *monitor=gdk_display_get_monitor_at_window(gtk_widget_get_display(dialog),window);
        if(monitor){
            GdkRectangle work;
            gdk_monitor_get_workarea(monitor,&work);
            limit=MAX(120,work.height-150);
        }
    }
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll),CLAMP(height,120,limit));
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll),TRUE);
    /* 先映射滚动区和表单，再由 GTK 一次建立从窗口到首字段的焦点链。 */
    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(first);
}
static void form_row(GtkWidget *grid,int row,const char *title,GtkWidget *control)
{
    GtkWidget *l=label(title);gtk_widget_set_halign(l,GTK_ALIGN_START);gtk_grid_attach(GTK_GRID(grid),l,0,row,1,1);
    if(*title)gtk_label_set_mnemonic_widget(GTK_LABEL(l),control);
    gtk_widget_set_hexpand(control,TRUE);gtk_grid_attach(GTK_GRID(grid),control,1,row,1,1);
}
static void explain(GtkWidget *control,const char *name,const char *tip)
{
    atk_object_set_name(gtk_widget_get_accessible(control),name);
    atk_object_set_description(gtk_widget_get_accessible(control),tip);
    gtk_widget_set_tooltip_text(control,tip);
}
static void fit_combo(GtkWidget *combo)
{
    /* 长模型名和服务商名不能撑宽整个编辑窗口。保留原始值和选项 ID。 */
    GList *cells=gtk_cell_layout_get_cells(GTK_CELL_LAYOUT(combo));
    for(GList *cell=cells;cell;cell=cell->next){
        if(GTK_IS_CELL_RENDERER_TEXT(cell->data))
            g_object_set(cell->data,"ellipsize",PANGO_ELLIPSIZE_END,"max-width-chars",30,NULL);
    }
    g_list_free(cells);
}
static GtkWidget *editor(Settings *s,const char *title)
{
    GtkWidget *d=gtk_dialog_new_with_buttons(title,ui_window_owner(s->page,s->client->window),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
                                              "取消",GTK_RESPONSE_CANCEL,"保存",GTK_RESPONSE_ACCEPT,NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d),GTK_RESPONSE_ACCEPT);
    GtkWidget *save=gtk_dialog_get_widget_for_response(GTK_DIALOG(d),GTK_RESPONSE_ACCEPT);
    gtk_style_context_add_class(gtk_widget_get_style_context(save),"suggested-action");
    gtk_window_set_default_size(GTK_WINDOW(d),520,-1);
    return d;
}
static GtkWidget *entry(const char *text) {GtkWidget *e=gtk_entry_new();gtk_entry_set_text(GTK_ENTRY(e),text?text:"");return e;}
static const char *typed(GtkWidget *e) {return gtk_entry_get_text(GTK_ENTRY(e));}
static void clear_missing(GtkWidget *field,GtkLabel *feedback)
{
    /* 只撤销本字段的必填提示，保留其他字段、认证或存储错误。 */
    const char *hint=g_object_get_data(G_OBJECT(field),"missing-hint");
    if(*typed(field)&&!g_strcmp0(gtk_label_get_text(feedback),hint))gtk_label_set_text(feedback,"");
}
static gboolean required_entry(GtkWidget *field,GtkWidget *feedback,const char *hint)
{
    if(*typed(field))return TRUE;
    if(!g_object_get_data(G_OBJECT(field),"missing-hint")){
        g_object_set_data_full(G_OBJECT(field),"missing-hint",g_strdup(hint),g_free);
        g_signal_connect_object(field,"changed",G_CALLBACK(clear_missing),feedback,0);
    }
    gtk_label_set_text(GTK_LABEL(feedback),hint);
    gtk_widget_grab_focus(field);
    return FALSE;
}
static gint editor_response(Settings *s,GtkWidget *dialog,GtkWidget *feedback)
{
    /* 模态循环内仍会收到定时任务。保存暂不可用时保留同一份表单，等用户再次明确保存。 */
    for(;;){
        gint response=gtk_dialog_run(GTK_DIALOG(dialog));
        if(response!=GTK_RESPONSE_ACCEPT||!s->client->busy)return response;
        gtk_label_set_text(GTK_LABEL(feedback),"本次未保存，输入已保留。请在回合结束后再次点击保存。");
    }
}
static void item(GtkWidget *combo,const char *id,const char *title) {gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo),id,title);}
static const char *chosen(GtkWidget *combo) {const char *v=gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));return v?v:"";}
static Json *save_registry(Settings *s,Json *r,gchar **err)
{
    Json *q=operation("config.save");
    copy_field(q,"revision",r,"revision");copy_field(q,"providers",r,"providers");copy_field(q,"models",r,"models");
    Json *saved=request(s->client,q,err);
    /* 本地模型 ID 不变时也可能更换服务商。使用写入回执，后续读回失败也不能继续显示旧目标。 */
    if(saved)copilot_chat_sync_model_caption(s->client,saved);
    return saved;
}
static const char *save_error(const char *error,const char *invalid)
{
    if(!g_strcmp0(error,"configuration_invalid"))return invalid;
    if(!g_strcmp0(error,"configuration_revision_conflict"))
        return "配置已在其他窗口更新。请取消后重新打开，核对最新内容。";
    if(!g_strcmp0(error,"configuration_active_route"))
        return "正在运行或等待恢复的任务仍使用此连接，请在回合结束后重试。";
    return "未能保存配置，请检查本地存储并重试。";
}

static gboolean credential_referenced(Json *registry,const char *id)
{
    /* 部分既有配置按服务商或独立模型 ID 查找钥匙串，没有显式 credentialID。 */
    const char *groups[]={"models","providers"};
    for(size_t k=0;k<G_N_ELEMENTS(groups);k++){
        Json *rows=field(registry,groups[k]);
        if(!json_object_is_type(rows,json_type_array))return TRUE;
        for(size_t i=0;i<json_object_array_length(rows);i++){
            Json *row=json_object_array_get_idx(rows,i);
            const char *key=strfield(row,"credentialID");
            if(!*key&&(number(row,"credentialRevision")>0||!strcmp(strfield(row,"authentication"),"bearer"))){
                key=strfield(row,"providerID");
                if(!*key)key=strfield(row,"id");
            }
            if(!g_strcmp0(key,id))return TRUE;
        }
    }
    return FALSE;
}
static void clear_route_options(Json *m)
{
    /* 服务端能力、模板与预算均只属于原模型路线。 */
    const char *limits[]={"contextLimit","inputLimit","contextPlanningInputLimit","contextSource",
        "advertisedOutputLimit","contextBudget","deploymentLimit","outputLimit","reasoningSupported",
        "thinkingToggleSupported","reasoningCapabilities","reasoningEffort","inputModalities",
        "temperature","enableThinking","chatTemplate",NULL};
    for(size_t i=0;limits[i];i++)json_object_object_del(m,limits[i]);
}
static void link_provider(Json *m,Json *p)
{
    gboolean route=g_strcmp0(strfield(m,"endpoint"),strfield(p,"endpoint")) ||
                   g_strcmp0(strfield(m,"protocolName"),strfield(p,"protocolName")) ||
                   g_strcmp0(strfield(m,"providerID"),strfield(p,"id"));
    if(route)clear_route_options(m);
    const char *fields[]={"endpoint","protocolName","authentication","credentialID","credentialRevision",NULL};
    for (size_t i=0;fields[i];i++) copy_field(m,fields[i],p,fields[i]);
    if(route||*strfield(p,"credentialID")||!strcmp(strfield(p,"authentication"),"none"))json_object_object_del(m,"keyEnvironment");
    putstr(m,"providerID",strfield(p,"id"));
}
static Json *clone_row(Json *row)
{
    return row?json_tokener_parse(json_object_to_json_string_ext(row,JSON_C_TO_STRING_PLAIN)):json_object_new_object();
}
static void upsert(Json *rows,Json *row)
{
    for (gsize i=0;i<(gsize)json_object_array_length(rows);i++) {
        if (g_strcmp0(strfield(json_object_array_get_idx(rows,i),"id"),strfield(row,"id"))==0) {
            json_object_array_put_idx(rows,i,row);return;
        }
    }
    json_object_array_add(rows,row);
}
typedef struct {
    Settings *settings;
    GtkWidget *dialog,*name,*url,*protocol,*auth,*key,*key_row,*feedback,*retry;
    char *file,*endpoint;
    gboolean existing,suggested_retry,has_credential,dormant;
} OfmEditor;

static void connection_changed(GtkWidget *field,OfmEditor *editor)
{
    if(gtk_widget_in_destruction(editor->dialog))return;
    const char *auth=chosen(editor->auth);
    gboolean accepts=!strcmp(auth,"bearer")||!strcmp(auth,"auto");
    /* 草稿只属于输入时的连接，不能随地址、协议或认证方式一起迁移。这里不读写钥匙串。 */
    if(*typed(editor->key)){
        gtk_entry_set_text(GTK_ENTRY(editor->key),"");
        gtk_label_set_text(GTK_LABEL(editor->feedback),accepts?
            "连接设置已改变，已清空未保存的密钥。请核对后重新输入。":
            "已清空未保存的密钥。此连接不会发送密钥。");
    }else if(field==editor->auth){
        gtk_label_set_text(GTK_LABEL(editor->feedback),editor->has_credential&&accepts?
            "只改名称或重试方式时，无需再输入已有密钥。":
            "保存新连接后自动读取模型目录，不发送聊天内容。");
    }
    if(field!=editor->auth)return;
    gtk_editable_set_editable(GTK_EDITABLE(editor->key),accepts);
    gtk_widget_set_sensitive(editor->key,accepts);
    gtk_stack_set_visible_child_name(GTK_STACK(editor->key_row),accepts?"input":"none");
    gtk_entry_set_placeholder_text(GTK_ENTRY(editor->key),editor->has_credential?
        "地址和协议不变时，留空保留原密钥":
        !editor->dormant&&!strcmp(auth,"auto")?"可选，留空不使用密钥":"请输入服务商 API 密钥");
}

static void ofm_apply(OfmEditor *editor,const char *address){
    char *endpoint=NULL,*bearer=NULL;
    dc_ofm_result result=dc_ofm_read_settings(editor->file,address,&endpoint,&bearer);
    const char *message=NULL;
    switch(result){
    case DC_OFM_OK:
        if(!editor->existing&&!editor->endpoint&&!strcmp(chosen(editor->retry),"off")){
            gtk_combo_box_set_active_id(GTK_COMBO_BOX(editor->retry),"normal");
            editor->suggested_retry=TRUE;
        }
        if(!editor->existing)gtk_entry_set_text(GTK_ENTRY(editor->name),"Our Free Model");
        gtk_entry_set_text(GTK_ENTRY(editor->url),endpoint);
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(editor->protocol),"chat");
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(editor->auth),"bearer");
        gtk_entry_set_text(GTK_ENTRY(editor->key),bearer);
        g_free(editor->endpoint);
        editor->endpoint=g_strdup(endpoint);
        message="已填入本地转发设置。保存后可获取模型清单。";
        break;
    case DC_OFM_ADDRESS_NEEDED:message="请填写插件转发页显示的实际回环 Base URL。";break;
    case DC_OFM_ADDRESS_INVALID:message="仅支持显式回环地址，例如 http://127.0.0.1:18900/v1。";break;
    case DC_OFM_NO_KEY:message="未找到有效的本地转发令牌。";break;
    case DC_OFM_DISABLED:message="请先开启 Our Free Model 的本地转发。";break;
    case DC_OFM_FILE:message="无法读取 settings.json。请选择属于当前用户的私有普通文件。";break;
    default:message="这个文件不是受支持的 Our Free Model 转发设置。";break;
    }
    gtk_label_set_text(GTK_LABEL(editor->feedback),message);
    dc_free(endpoint);
    dc_ofm_free_key(bearer);
}

static void ofm_address(GtkButton *button,OfmEditor *editor){
    (void)button;
    if(!editor->file||!editable(editor->settings))return;
    char *url=ui_prompt_on(GTK_WINDOW(editor->dialog),"Our Free Model 的实际监听地址",
                           editor->endpoint?editor->endpoint:"http://127.0.0.1:",FALSE);
    if(url&&*url&&editable(editor->settings))ofm_apply(editor,url);
    g_free(url);
}

static void ofm_choose(GtkButton *button,OfmEditor *editor){
    (void)button;
    GtkWidget *dialog=gtk_file_chooser_dialog_new("选择 Our Free Model 的 settings.json",GTK_WINDOW(editor->dialog),
        GTK_FILE_CHOOSER_ACTION_OPEN,"取消",GTK_RESPONSE_CANCEL,"读取设置",GTK_RESPONSE_ACCEPT,NULL);
    GtkFileFilter *filter=gtk_file_filter_new();
    gtk_file_filter_set_name(filter,"JSON");
    gtk_file_filter_add_pattern(filter,"*.json");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog),filter);
    gchar *folder=g_build_filename(g_get_home_dir(),".our-free-model",NULL);
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog),folder);
    g_free(folder);
    if(gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_ACCEPT&&editable(editor->settings)){
        g_free(editor->file);
        editor->file=gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        ofm_apply(editor,NULL);
    }
    gtk_widget_destroy(dialog);
}

static void provider_editor(Settings *s,GtkButton *source,const char *id)
{
    if (!editable(s)) return;
    g_autofree gchar *target=g_strdup(id),*discover=NULL;
    id=target;
    gboolean changed=FALSE,cleanup_pending=FALSE;
    gint64 saved_revision=0;
    gchar *err=NULL;Json *base=request(s->client,operation("config.list"),&err);
    if (!base) {failed(s,"无法读取服务商",err);return;}
    Json *old=id?lookup(field(base,"providers"),id):NULL;
    if (id&&!old) {json_object_put(base);notify(s,"服务商已发生变化，请刷新。");return;}
    /* 先拒绝忙时编辑，再用同一次读取决定账号入口和普通编辑器的版本。 */
    const char *authentication=strfield(old,"authentication");
    if(old&&(dc_plan_account_mode(authentication)||!strcmp(authentication,"deepseek-account"))){
        if(!strcmp(authentication,"deepseek-account"))copilot_deepseek_open(source,s->client);
        else if(!strcmp(authentication,"kimi-account"))copilot_kimi_open(source,s->client);
        else copilot_chatgpt_open(source,s->client);
        json_object_put(base);
        return;
    }
    const char *prior=strfield(old,"credentialID");
    if(!*prior&&(number(old,"credentialRevision")>0||!strcmp(strfield(old,"authentication"),"bearer")))prior=strfield(old,"id");
    gboolean dormant=*prior&&!strcmp(strfield(old,"authentication"),"none");
    GtkWidget *d=editor(s,old?"编辑服务商":"添加服务商"),*grid=form_grid();
    GtkWidget *name=entry(strfield(old,"name")),*url=entry(old?strfield(old,"endpoint"):"http://127.0.0.1:8080/v1");
    GtkWidget *proto=gtk_combo_box_text_new(),*auth=gtk_combo_box_text_new(),*key=entry("");
    const char *pr[][2]={{"chat","Chat Completions"},{"responses","OpenAI Responses"},{"anthropic","Anthropic Messages"},{"gemini","Gemini"},{"ollama","Ollama"}};
    for (size_t i=0;i<G_N_ELEMENTS(pr);i++) item(proto,pr[i][0],pr[i][1]);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(proto),old?strfield(old,"protocolName"):"chat");
    item(auth,"none","无凭据");item(auth,"bearer","系统钥匙串中的 API 密钥");item(auth,"auto","按协议自动认证");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(auth),old&&*strfield(old,"authentication")?strfield(old,"authentication"):old?"auto":"none");
    gtk_entry_set_visibility(GTK_ENTRY(key),FALSE);gtk_entry_set_input_purpose(GTK_ENTRY(key),GTK_INPUT_PURPOSE_PASSWORD);
    gtk_entry_set_placeholder_text(GTK_ENTRY(name),"本地名称，如“我的模型服务”");
    gtk_entry_set_activates_default(GTK_ENTRY(name),TRUE);
    gtk_entry_set_activates_default(GTK_ENTRY(url),TRUE);
    gtk_entry_set_activates_default(GTK_ENTRY(key),TRUE);
    explain(name,"名称","显示在模型设置和聊天选择器中，改名会保留连接和密钥。");
    explain(url,"连接地址","填写服务商提供的 API 地址，例如 http://127.0.0.1:8080/v1。更换地址需重新确认密钥。");
    explain(proto,"协议","按服务商文档选择接口格式。更换协议会重置相关模型的能力设置。");
    explain(auth,"认证方式","本地免密选无凭据。API 密钥通常用 Bearer，按协议自动认证会采用对应的认证头。");
    explain(key,"API 密钥","密钥保存在系统钥匙串。保持原地址和协议时，留空保留已保存的密钥。");
    form_row(grid,0,"名称",name);form_row(grid,1,"连接地址",url);form_row(grid,2,"协议",proto);
    GtkWidget *key_row=gtk_stack_new();
    GtkWidget *unused=ui_label(*prior&&!dormant?"保存后解除密钥关联。无其他配置引用时，将从钥匙串删除。":
        "此连接不发送密钥。需要密钥时请更改认证方式。");
    gtk_style_context_add_class(gtk_widget_get_style_context(unused),"dim-label");
    gtk_stack_add_named(GTK_STACK(key_row),unused,"none");
    gtk_stack_add_named(GTK_STACK(key_row),key,"input");
    gtk_widget_show_all(key_row);
    form_row(grid,3,"认证方式",auth);form_row(grid,4,"API 密钥",key_row);
    GtkWidget *retry=gtk_combo_box_text_new();
    explain(retry,"模型请求重试","为暂时失败的请求设置重试方式。重试至回合期限仍会响应停止。");
    item(retry,"off","关闭");
    item(retry,"normal","有限重试");
    item(retry,"always","重试至回合期限");
    Json *saved_retry=field(old,"retryPolicy");
    gboolean configured_retry=json_object_is_type(saved_retry,json_type_object);
    const char *saved_retry_mode=configured_retry?strfield(saved_retry,"mode"):strfield(old,"retryPolicy");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(retry),*saved_retry_mode?saved_retry_mode:"off");
    form_row(grid,5,"模型重试",retry);
    GtkWidget *feedback=label("");
    OfmEditor ofm={.settings=s,.dialog=d,.name=name,.url=url,.protocol=proto,.auth=auth,.key=key,
                   .key_row=key_row,.feedback=feedback,.retry=retry,.existing=old!=NULL,
                   .has_credential=*prior&&!dormant,.dormant=dormant};
    connection_changed(auth,&ofm);
    g_signal_connect(auth,"changed",G_CALLBACK(connection_changed),&ofm);
    g_signal_connect(url,"changed",G_CALLBACK(connection_changed),&ofm);
    g_signal_connect(proto,"changed",G_CALLBACK(connection_changed),&ofm);
    GtkWidget *import=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    ui_button(import,"从 Our Free Model 导入…",G_CALLBACK(ofm_choose),&ofm);
    ui_button(import,"使用实际监听地址…",G_CALLBACK(ofm_address),&ofm);
    form_row(grid,6,"本地转发",import);
    show_editor(d,grid,feedback,name);
    gint response;
    while ((response=editor_response(s,d,feedback))==GTK_RESPONSE_ACCEPT && editable(s)) {
        const char *token=typed(key),*mode=chosen(auth);
        if(!required_entry(name,feedback,"请填写服务商名称。")||
           !required_entry(url,feedback,"请填写服务商提供的 API 地址。"))continue;
        if(dc_ofm_is_forward_key(token)&&
           (strcmp(mode,"bearer")||!dc_ofm_is_loopback_url(typed(url))||
            (ofm.endpoint&&strcmp(ofm.endpoint,typed(url))))){
            gtk_label_set_text(GTK_LABEL(feedback),"转发令牌只用于所导入的回环地址。请按实际监听地址重新导入。");
            continue;
        }
        if (!*mode||!*chosen(proto)||(!strcmp(mode,"none")&&*token)) {
            gtk_label_set_text(GTK_LABEL(feedback),"请选择协议和认证方式。无凭据连接不能使用密钥。");continue;
        }
        /* 旧配置可能同时保留密钥引用和免密标记，不能仅切换下拉选项就恢复发送。 */
        if(dormant&&strcmp(mode,"none")&&!*token){
            gtk_label_set_text(GTK_LABEL(feedback),"原连接未使用密钥。请明确输入要使用的新密钥。");
            gtk_widget_grab_focus(key);continue;
        }
        if (strlen(token)>16384 || strpbrk(token,"\r\n") || (!strcmp(mode,"bearer")&&!*token&&!*prior)) {
            gtk_label_set_text(GTK_LABEL(feedback),"请填写有效的 API 密钥，或为免密服务选择“无凭据”。");
            gtk_widget_grab_focus(key);continue;
        }
        gboolean changed_route=old && (g_strcmp0(strfield(old,"endpoint"),typed(url))||g_strcmp0(strfield(old,"protocolName"),chosen(proto)));
        if (changed_route && *prior && !*token && strcmp(mode,"none")!=0) {
            gtk_label_set_text(GTK_LABEL(feedback),"连接地址或协议已更改，请为新连接重新输入密钥。");
            gtk_widget_grab_focus(key);continue;
        }
        if (*token&&number(old,"credentialRevision")==G_MAXINT64) {
            gtk_label_set_text(GTK_LABEL(feedback),"此连接的凭据版本已达上限，请新建服务商。");continue;
        }
        gboolean changed_auth=old&&g_strcmp0(*strfield(old,"authentication")?strfield(old,"authentication"):"auto",mode);
        Json *draft=clone_row(base),*p=clone_row(old);
        gchar *fresh=g_uuid_string_random(),*new_key=NULL;
        putstr(p,"id",old?id:fresh);g_free(fresh);putstr(p,"name",typed(name));putstr(p,"endpoint",typed(url));putstr(p,"protocolName",chosen(proto));
        if(!old||changed_auth)putstr(p,"authentication",mode);
        const char *retry_mode=chosen(retry);
        if (!strcmp(retry_mode,"off")) {
            if(strcmp(saved_retry_mode,"off"))json_object_object_del(p,"retryPolicy");
        }
        else if(ofm.suggested_retry&&!strcmp(retry_mode,"normal")) {
            Json *policy=json_tokener_parse("{\"mode\":\"normal\",\"maxRetries\":1,\"retryableCodes\":[\"RATE_LIMIT\"],"
                                           "\"backoff\":{\"initialDelayMs\":1000,\"maxDelayMs\":10000,\"jitterRatio\":0}}");
            json_object_object_add(p,"retryPolicy",policy);
        } else if (strcmp(retry_mode,saved_retry_mode)) {
            if (!strcmp(retry_mode,"always")) {
                Json *policy=json_object_new_object();
                putstr(policy,"mode","always");
                json_object_object_add(p,"retryPolicy",policy);
            } else putstr(p,"retryPolicy","normal");
        }
        if(*token||changed_route||changed_auth)json_object_object_del(p,"keyEnvironment");
        if (*token) {
            GError *key_error=NULL;new_key=g_uuid_string_random();
            if (!secret_write(s->client,new_key,token,&key_error)) {
                gtk_label_set_text(GTK_LABEL(feedback),"无法写入系统钥匙串。请解锁当前登录会话的 Secret Service 后重试。");
                g_clear_error(&key_error);g_free(new_key);json_object_put(p);json_object_put(draft);continue;
            }
            putstr(p,"credentialID",new_key);putint(p,"credentialRevision",1+number(old,"credentialRevision"));
        } else if (changed_auth&&!strcmp(mode,"none")) {
            json_object_object_del(p,"credentialID");json_object_object_del(p,"credentialRevision");
        }
        if(changed_route||changed_auth||new_key){
            Json *models=field(draft,"models");
            for(gsize i=0;i<(gsize)json_object_array_length(models);i++){
                Json *m=json_object_array_get_idx(models,i);
                if(!g_strcmp0(strfield(m,"providerID"),strfield(p,"id")))link_provider(m,p);
            }
        }
        g_autofree gchar *provider_id=g_strdup(strfield(p,"id"));
        upsert(field(draft,"providers"),p);
        Json *saved=save_registry(s,draft,&err);json_object_put(draft);
        if (saved) {
            gboolean cleanup=TRUE;
            if(*prior&&(new_key||(changed_auth&&!strcmp(mode,"none")))&&!credential_referenced(saved,prior))
                cleanup=secret_remove(s->client,prior);
            if(!old||changed_route||changed_auth||new_key)discover=g_strdup(provider_id);
            saved_revision=number(saved,"revision");
            changed=TRUE;
            cleanup_pending=!cleanup;
            json_object_put(saved);g_free(new_key);
            break;
        }
        gboolean cleanup=TRUE;
        if(new_key){
            /* 回复丢失时配置可能已经写入。无法复核引用时绝不删除新凭据。 */
            Json *current=request(s->client,operation("config.list"),NULL);
            cleanup=!credential_referenced(current,new_key)&&secret_remove(s->client,new_key);
            json_object_put(current);
            g_free(new_key);
        }
        gtk_label_set_text(GTK_LABEL(feedback),cleanup?
            save_error(err,"请检查服务商名称、API 地址和认证方式。地址应包含 http:// 或 https://。"):
            "未能确认保存结果，已保留新凭据。请重新打开服务商设置核对。");
        g_clear_pointer(&err,g_free);
    }
    g_free(ofm.file);g_free(ofm.endpoint);
    json_object_put(base);
    if(response==GTK_RESPONSE_NONE)return;
    gtk_entry_set_text(GTK_ENTRY(key),"");gtk_widget_destroy(d);
    if(!changed)return;
    show_saved(s,discover,NULL,saved_revision,discover!=NULL,cleanup_pending);
}

typedef struct {
    GtkWidget *limit,*output,*budget,*precise,*caption;
    Json *old,*registry;
    GtkWidget *provider,*model,*choices;
    gboolean filling;
    dc_context_status status;
    guint64 recommended;
} BudgetEditor;
static void bounds_changed(GtkSpinButton *unused,gpointer data)
{
    (void)unused;BudgetEditor *e=data;
    dc_context_capabilities c={.deployment_limit=(guint64)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e->limit)),.client_limit=4194304,
        .requested_output=(guint64)gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e->output)),.output_limit=65536,.overhead_reserve=512};
    gboolean original=e->old && !g_strcmp0(chosen(e->provider),strfield(e->old,"providerID")) && !g_strcmp0(typed(e->model),strfield(e->old,"model"));
    if(original){
        c.model_limit=(guint64)number(e->old,"contextLimit");
        guint64 configured=(guint64)number(e->old,"outputLimit"), advertised=(guint64)number(e->old,"advertisedOutputLimit");
        if(configured)c.output_limit=MIN(c.output_limit,configured);
        if(advertised)c.output_limit=MIN(c.output_limit,advertised);
        if(field(e->old,"contextReserve"))c.overhead_reserve=(guint64)number(e->old,"contextReserve");
    }
    dc_context_range r;
    guint64 input=original?(guint64)number(e->old,"inputLimit"):0;
    e->status=dc_context_budget_with_input_limit(&c,input,&r);
    if (e->status!=DC_CONTEXT_VALID) {
        gtk_widget_set_sensitive(e->budget,FALSE);
        gtk_widget_set_sensitive(e->precise,FALSE);
        gtk_label_set_text(GTK_LABEL(e->caption),e->status==DC_CONTEXT_INVALID?
            "上下文上限不足以容纳输出和保留空间。":"上限未知。输入已确认的模型或部署限制后可选择预算。");
        return;
    }
    /* GtkRange 需要不同的端点，只有一个可选值时两个入口都必须锁定。 */
    guint64 chosen_budget=(guint64)gtk_range_get_value(GTK_RANGE(e->budget));
    if(!e->recommended||chosen_budget==e->recommended)chosen_budget=r.recommended;
    e->recommended=r.recommended;
    gtk_range_set_range(GTK_RANGE(e->budget),r.minimum,r.maximum>r.minimum?r.maximum:r.minimum+1);
    gtk_widget_set_sensitive(e->budget,r.maximum>r.minimum);
    gtk_widget_set_sensitive(e->precise,r.maximum>r.minimum);
    gtk_range_set_value(GTK_RANGE(e->budget),CLAMP(chosen_budget,r.minimum,r.maximum));
    /* 旧账号配置的裸窗口只限制本地预算，不能把它推荐成新账号已核验的额度。 */
    const char *auth=strfield(e->old,"authentication");
    gboolean local=original&&c.model_limit&&!field(e->old,"contextSource")&&!field(e->old,"capabilitiesRecord")&&
        (dc_plan_account_mode(auth)||!strcmp(auth,"deepseek-account"));
    gchar *t=local?g_strdup_printf("本地预算上限 %"G_GUINT64_FORMAT"（来源未确认）。可选范围 %"G_GUINT64_FORMAT" – %"G_GUINT64_FORMAT"。请核对当前账号的实际限制。",
        c.model_limit,r.minimum,r.maximum):
        g_strdup_printf("可选范围 %"G_GUINT64_FORMAT" – %"G_GUINT64_FORMAT"；建议 %"G_GUINT64_FORMAT"。",r.minimum,r.maximum,r.recommended);
    gtk_label_set_text(GTK_LABEL(e->caption),t);g_free(t);
}
static void route_edited(GtkWidget *control,gpointer data)
{
    (void)control;BudgetEditor *e=data;if(e->filling)return;
    const char *provider_id=chosen(e->provider),*loaded=g_object_get_data(G_OBJECT(e->choices),"catalog-provider");
    if(g_strcmp0(provider_id,loaded)){
        gchar *manual=g_strdup(typed(e->model));e->filling=TRUE;gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(e->choices));
        Json *models=field(e->registry,"models");
        for(size_t i=0;i<json_object_array_length(models);i++){Json *m=json_object_array_get_idx(models,i);if(!g_strcmp0(provider_id,strfield(m,"providerID")))gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e->choices),strfield(m,"model"),strfield(m,"model"));}
        gtk_entry_set_text(GTK_ENTRY(e->model),manual);g_free(manual);g_object_set_data_full(G_OBJECT(e->choices),"catalog-provider",g_strdup(provider_id),g_free);e->filling=FALSE;
    }
    gboolean original=e->old&&!g_strcmp0(chosen(e->provider),strfield(e->old,"providerID"))&&!g_strcmp0(typed(e->model),strfield(e->old,"model"));
    e->recommended=0;
    gtk_spin_button_set_range(GTK_SPIN_BUTTON(e->limit),0,original&&number(e->old,"contextLimit")>0?number(e->old,"contextLimit"):4194304);
    if(e->old)gtk_spin_button_set_value(GTK_SPIN_BUTTON(e->limit),original?MAX(number(e->old,"deploymentLimit"),0):0);
    gint64 output=65536;
    if(original && number(e->old,"outputLimit")>0)output=MIN(output,number(e->old,"outputLimit"));
    if(original && number(e->old,"advertisedOutputLimit")>0)output=MIN(output,number(e->old,"advertisedOutputLimit"));
    gtk_spin_button_set_range(GTK_SPIN_BUTTON(e->output),1,output);
    bounds_changed(NULL,e);
    if(original&&number(e->old,"contextBudget")>0)gtk_range_set_value(GTK_RANGE(e->budget),number(e->old,"contextBudget"));
}
static void model_editor(Settings *s,const char *id)
{
    if (!editable(s)) return;
    g_autofree gchar *target=g_strdup(id),*focus=NULL,*group=NULL;
    id=target;
    gboolean discover=FALSE;
    gint64 saved_revision=0;
    gchar *err=NULL;Json *base=request(s->client,operation("config.list"),&err);
    if (!base) {failed(s,"无法读取模型",err);return;}
    Json *providers=field(base,"providers"),*old=id?lookup(field(base,"models"),id):NULL;
    if (id&&!old){json_object_put(base);notify(s,"该模型已删除，请刷新后重试。");return;}
    gboolean standalone=old&&!*strfield(old,"providerID");
    if (!standalone&&(!providers||!json_object_array_length(providers))) {json_object_put(base);notify(s,"请先添加一个服务商。");return;}
    GtkWidget *d=editor(s,old?"编辑模型":"添加模型"),*g=form_grid(),*provider=gtk_combo_box_text_new();
    GtkWidget *name=entry(strfield(old,"name")),*choices=gtk_combo_box_text_new_with_entry(),*model=gtk_bin_get_child(GTK_BIN(choices));
    fit_combo(provider);
    fit_combo(choices);
    gtk_entry_set_activates_default(GTK_ENTRY(name),TRUE);
    gtk_entry_set_activates_default(GTK_ENTRY(model),TRUE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(name),"在聊天中显示的名称");
    gtk_entry_set_placeholder_text(GTK_ENTRY(model),"服务商提供的完整模型 ID");
    gtk_entry_set_text(GTK_ENTRY(model),strfield(old,"model"));
    if(standalone)item(provider,"","独立连接（保留当前地址和认证）");
    for (gsize i=0;i<(gsize)json_object_array_length(providers);i++) {Json *p=json_object_array_get_idx(providers,i);item(provider,strfield(p,"id"),strfield(p,"name"));}
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(provider),old?strfield(old,"providerID"):chosen(s->model_group))) gtk_combo_box_set_active(GTK_COMBO_BOX(provider),0);
    BudgetEditor e={.old=old,.registry=base,.provider=provider,.model=model,.choices=choices};e.output=gtk_spin_button_new_with_range(1,65536,1);e.limit=gtk_spin_button_new_with_range(0,4194304,1);
    GtkAdjustment *budget_adjustment=gtk_adjustment_new(0,0,1,1,100,0);
    e.budget=gtk_scale_new(GTK_ORIENTATION_HORIZONTAL,budget_adjustment);e.precise=gtk_spin_button_new(budget_adjustment,1,0);gtk_scale_set_digits(GTK_SCALE(e.budget),0);e.caption=label("");
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(e.output),old?MAX(1,number(old,"maxOutput")):4096);
    explain(provider,"模型服务商","决定请求地址、协议和认证。切换服务商后请核对模型 ID。");
    explain(name,"显示名称","仅用于本机显示，可给同一服务端模型的不同配置分别取名。");
    explain(model,"模型 ID","填写服务商要求的完整模型 ID，或从本服务商已保存的模型中选择。");
    explain(e.output,"最大输出","一次回复最多生成的词元数。数值越高，可用于聊天历史的空间越少。");
    explain(e.limit,"已确认的上下文上限","输入部署允许的总词元数。填 0 表示不额外设置部署上限。");
    explain(e.precise,"上下文预算","控制本轮可用的总窗口，包括历史、系统提示、工具和回复。");
    gtk_widget_set_tooltip_text(e.budget,"拖动调整上下文预算，也可以在下方输入精确值。");
    form_row(g,0,"服务商",provider);form_row(g,1,"显示名称",name);form_row(g,2,"模型 ID",choices);
    form_row(g,3,"最大输出",e.output);form_row(g,4,"已确认的上下文上限",e.limit);GtkWidget *budget_box=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);gtk_box_pack_start(GTK_BOX(budget_box),e.budget,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(budget_box),e.precise,FALSE,FALSE,0);
    form_row(g,5,"上下文预算（词元）",budget_box);
    gtk_grid_attach(GTK_GRID(g),e.caption,0,6,2,1);
    g_signal_connect(e.limit,"value-changed",G_CALLBACK(bounds_changed),&e);g_signal_connect(e.output,"value-changed",G_CALLBACK(bounds_changed),&e);
    g_signal_connect(model,"changed",G_CALLBACK(route_edited),&e);g_signal_connect(provider,"changed",G_CALLBACK(route_edited),&e);
    route_edited(NULL,&e);
    GtkWidget *feedback=label("");
    show_editor(d,g,feedback,name);
    gint response;
    while ((response=editor_response(s,d,feedback))==GTK_RESPONSE_ACCEPT && editable(s)) {
        if(!required_entry(name,feedback,"请填写显示名称。")||
           !required_entry(model,feedback,"请填写服务端模型 ID。"))continue;
        if(e.status==DC_CONTEXT_INVALID){gtk_label_set_text(GTK_LABEL(feedback),"请降低最大输出，或核对上下文上限后再保存。");continue;}
        Json *draft=clone_row(base),*m=clone_row(old),*p=lookup(providers,chosen(provider));
        if(!p&&(!standalone||*chosen(provider))){
            json_object_put(m);json_object_put(draft);
            gtk_label_set_text(GTK_LABEL(feedback),"请先选择模型服务商。");continue;
        }
        gboolean changed_model=!old||g_strcmp0(typed(model),strfield(old,"model"))||g_strcmp0(chosen(provider),strfield(old,"providerID"));
        if(changed_model)clear_route_options(m);
        gchar *uuid=g_uuid_string_random();putstr(m,"id",old?id:uuid);g_free(uuid);
        if(p&&changed_model)link_provider(m,p);
        putstr(m,"name",typed(name));putstr(m,"model",typed(model));
        putint(m,"maxOutput",gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e.output)));
        gint limit=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e.limit));
        if(limit!=number(m,"deploymentLimit")){
            if(limit>0){putint(m,"deploymentLimit",limit);putstr(m,"contextSource","explicit-deployment");}
            else{
                json_object_object_del(m,"deploymentLimit");
                if(!strcmp(strfield(m,"contextSource"),"explicit-deployment"))json_object_object_del(m,"contextSource");
            }
        }
        guint64 budget=(guint64)gtk_range_get_value(GTK_RANGE(e.budget));
        if(e.status==DC_CONTEXT_VALID&&(field(m,"contextBudget")||budget!=e.recommended||
           (limit>0&&(changed_model||limit!=number(old,"deploymentLimit")))))
            putint(m,"contextBudget",budget);
        else if(e.status!=DC_CONTEXT_VALID)json_object_object_del(m,"contextBudget");
        g_autofree gchar *local_id=g_strdup(strfield(m,"id"));
        upsert(field(draft,"models"),m);
        Json *saved=save_registry(s,draft,&err);json_object_put(draft);
        if (saved) {
            focus=g_steal_pointer(&local_id);
            saved_revision=number(saved,"revision");
            group=g_strdup(p?chosen(provider):standalone_group);
            const char *auth=strfield(p,"authentication");
            discover=p&&changed_model&&!dc_plan_account_mode(auth)&&strcmp(auth,"deepseek-account");
            json_object_put(saved);break;
        }
        gtk_label_set_text(GTK_LABEL(feedback),save_error(err,"请检查模型 ID、最大输出、上下文上限和预算。"));
        g_clear_pointer(&err,g_free);
    }
    json_object_put(base);
    if(response==GTK_RESPONSE_NONE)return;
    gtk_widget_destroy(d);
    if(focus)show_saved(s,group,focus,saved_revision,discover,FALSE);
}
static void review_model(Settings *s,const char *target,gint64 rev,const char *effort,gboolean from_chat)
{
    LinuxClient *c=s->client;
    if (!editable(s)) return;
    gchar *id=g_strdup(target),*chat=g_strdup(c->chat_id),*err=NULL;
    g_autofree gchar *directory=g_strdup(c->data_dir);
    GtkWindow *window=c->window;
    if (!*id) {notify(s,"请先配置并选择一个模型。");goto end;}
    if (!chat || !*chat) {notify(s,"请打开要切换的对话。新聊天的模型可通过“设为默认”选择。");goto end;}
    const char *policy=NULL;
    for (;;) {
        Json *q=operation("chats.model.preview");putstr(q,"chat",chat);putstr(q,"target",id);putint(q,"revision",rev);if (policy) putstr(q,"imagePolicy",policy);
        if(effort)putstr(q,"thinkingControl",effort);
        Json *plan=request(c,q,&err);
        if (!plan) {failed(s,"模型切换预览失败",err);break;}
        gboolean can=json_object_get_boolean(field(plan,"canSwitch"));
        const char *fit=strfield(plan,"contextFit");
        gchar *budget=json_object_get_boolean(field(plan,"contextKnown"))?
            g_strdup_printf("已选窗口 %"G_GINT64_FORMAT"，可用输入 %"G_GINT64_FORMAT"。",number(plan,"contextSelected"),number(plan,"inputBudget")):
            g_strdup("目标模型的上下文上限尚未确认。");
        gchar *details=g_strdup_printf("%s → %s（%s）\n\n原对话保留 %"G_GINT64_FORMAT" 条消息、%"G_GINT64_FORMAT" 项工具结果和 %"G_GINT64_FORMAT" 项文件回执。\n历史图片 %"G_GINT64_FORMAT" 张，待发送图片 %"G_GINT64_FORMAT" 张。\n%s%s%s%s",
            strfield(plan,"currentName"),strfield(plan,"targetName"),strfield(plan,"protocol"),number(plan,"messageCount"),number(plan,"toolResults"),number(plan,"fileReceipts"),
            number(plan,"imageCount"),number(plan,"pendingImageCount"),budget,!strcmp(fit,"requires_compaction")?" 历史可能超出输入预算，下一轮需要压缩。":"",
            !g_strcmp0(strfield(plan,"imagePolicy"),"textOnly")?" 下一轮仅发送文字，原图片保留。":"",can?"":" 当前图片或协议与目标模型不兼容。");
        g_free(budget);
        if(effort){
            const char *codes[]={"default","none","minimal","low","medium","high","xhigh","max","ultra","thinking-on","thinking-off"};
            const char *labels[]={"默认","关闭","最小","低","中","高","极高","最大","超高","开启思考","关闭思考"};
            const char *value=effort;
            for(size_t i=0;i<G_N_ELEMENTS(codes);i++)if(!strcmp(effort,codes[i]))value=labels[i];
            gchar *updated=g_strdup_printf("%s\n同时将目标模型的默认思考强度改为「%s」。",details,value);
            g_free(details);details=updated;
        }
        GtkWidget *d=gtk_message_dialog_new(from_chat?window:ui_window_owner(s->page,c->window),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
            can?GTK_MESSAGE_QUESTION:GTK_MESSAGE_WARNING,GTK_BUTTONS_NONE,"确认下一轮模型");
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),"%s",details);g_free(details);
        gtk_dialog_add_button(GTK_DIALOG(d),"取消",GTK_RESPONSE_CANCEL);
        if (json_object_get_boolean(field(plan,"canTextOnly")) && g_strcmp0(strfield(plan,"imagePolicy"),"textOnly"))
            gtk_dialog_add_button(GTK_DIALOG(d),"仅文字预览",2);
        if (can) gtk_dialog_add_button(GTK_DIALOG(d),"确认切换",GTK_RESPONSE_ACCEPT);
        int response=gtk_dialog_run(GTK_DIALOG(d));
        if(response==GTK_RESPONSE_NONE){json_object_put(plan);break;}
        gtk_widget_destroy(d);
        if(c->window!=window||g_strcmp0(directory,c->data_dir)||g_strcmp0(chat,c->chat_id)||!editable(s)){
            json_object_put(plan);break;
        }
        if (response==2) {json_object_put(plan);policy="textOnly";continue;}
        if (can && response==GTK_RESPONSE_ACCEPT) {
            q=operation("chats.model.apply");
            copy_field(q,"chat",plan,"chat");copy_field(q,"target",plan,"targetID");copy_field(q,"revision",plan,"configRevision");
            const char *keys[]={"historyHash","currentID","currentImagePolicy","imagePolicy","pendingID","thinkingControl",NULL};
            for (int i=0;keys[i];i++) copy_field(q,keys[i],plan,keys[i]);
            Json *applied=request(c,q,&err);
            if (applied) {g_free(c->model_id);c->model_id=g_strdup(id);json_object_put(applied);copilot_chat_refresh(c);copilot_settings_refresh(c);notify(s,"已切换下一轮模型，原始对话与工具记录保留。");}
            else failed(s,"模型切换未完成，请重新预览",err);
        }
        json_object_put(plan);break;
    }
end: g_free(chat);g_free(id);
}
static void switch_model(GtkButton *button,gpointer data)
{
    (void)button;
    Settings *s=data;
    if(!editable(s))return;
    gchar *error=NULL;
    Json *registry=request(s->client,operation("config.list"),&error);
    if(!registry){failed(s,"无法读取模型",error);return;}
    gint64 revision=number(registry,"revision");
    json_object_put(registry);
    review_model(s,chosen(s->selected),revision,NULL,FALSE);
}
gchar *copilot_read_local_utf8(const gchar *path,gsize limit)
{
    int fd=open(path,O_RDONLY|O_NONBLOCK|O_CLOEXEC);
    if (fd<0) return NULL;
    struct stat st;
    if (fstat(fd,&st)!=0 || !S_ISREG(st.st_mode) || st.st_size<1 || st.st_size>(off_t)limit) {close(fd);return NULL;}
    char *data=g_malloc(limit+2);gsize count=0;
    while(count<=limit) {
        ssize_t got=read(fd,data+count,limit+1-count);
        if (got<0 && errno==EINTR)continue;
        if (got<0){count=limit+1;break;}
        if (!got)break;
        count+=(gsize)got;
    }
    close(fd);
    if (!count||count>limit||memchr(data,0,count)||!g_utf8_validate(data,(gssize)count,NULL)) {g_free(data);return NULL;}
    data[count]=0;return data;
}
static void import_file(GtkButton *unused,gpointer data)
{
    (void)unused;Settings *s=data;
    if (!editable(s))return;
    GtkWidget *file=gtk_file_chooser_dialog_new("导入本地模型配置",ui_window_owner(s->page,s->client->window),GTK_FILE_CHOOSER_ACTION_OPEN,"取消",GTK_RESPONSE_CANCEL,"检查",GTK_RESPONSE_ACCEPT,NULL);
    gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(file),TRUE);
    int response=gtk_dialog_run(GTK_DIALOG(file));gchar *path=response==GTK_RESPONSE_ACCEPT?gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(file)):NULL;
    gtk_widget_destroy(file);if(!path)return;
    gchar *text=copilot_read_local_utf8(path,1048576);g_free(path);
    if(!text){notify(s,"请选择 1 MiB 以内的 UTF-8 配置文件。");return;}
    Json *q=operation("config.preview");putstr(q,"source",text);g_free(text);
    gchar *error=NULL;Json *plan=request(s->client,q,&error);
    if (!plan){failed(s,"配置预检失败",error);return;}
    GString *details=g_string_new("新增配置将与现有聊天分开保存。凭据需要另行关联到系统钥匙串。\n");
    const char *groups[]={"providers","models","warnings"};
    for (int k=0;k<3;k++) {
        Json *list=field(plan,groups[k]);if (!json_object_is_type(list,json_type_array))continue;
        for (gsize i=0;i<(gsize)json_object_array_length(list);i++) {
            Json *v=json_object_array_get_idx(list,i);
            if (k==0) g_string_append_printf(details,"\n服务商  %s · %s · %s",strfield(v,"name"),strfield(v,"protocolName"),strfield(v,"endpoint"));
            else if (k==1) g_string_append_printf(details,"\n模型  %s · %s",strfield(v,"name"),strfield(v,"model"));
            else g_string_append_printf(details,"\n%s",json_object_get_string(v));
        }
    }
    GtkWidget *d=gtk_dialog_new_with_buttons("确认导入配置",ui_window_owner(s->page,s->client->window),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
        "取消",GTK_RESPONSE_CANCEL,"确认导入",GTK_RESPONSE_ACCEPT,NULL);gtk_window_set_default_size(GTK_WINDOW(d),560,400);
    GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*content=label(details->str);gtk_container_set_border_width(GTK_CONTAINER(scroll),14);
    gtk_container_add(GTK_CONTAINER(scroll),content);gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))),scroll,TRUE,TRUE,0);
    g_string_free(details,TRUE);gtk_widget_show_all(d);response=gtk_dialog_run(GTK_DIALOG(d));gtk_widget_destroy(d);
    if (response==GTK_RESPONSE_ACCEPT && editable(s)) {
        q=operation("config.apply");copy_field(q,"plan",plan,"plan");json_object_object_add(q,"confirmed",json_object_new_boolean(TRUE));
        Json *result=request(s->client,q,&error);
        if (result){json_object_put(result);copilot_settings_refresh(s->client);notify(s,"配置已导入。");}
        else failed(s,"导入未完成，请重新检查文件",error);
    }
    json_object_put(plan);
}
static void default_model(GtkButton *unused,gpointer data)
{
    (void)unused;Settings *s=data;const char *id=chosen(s->selected);
    if (!editable(s) || !*id) return;
    if (!copilot_pref_save(s->client,"default-model",id)) {notify(s,"默认模型写入失败。");return;}
    if (!s->client->chat_id || !*s->client->chat_id) {g_free(s->client->model_id);s->client->model_id=g_strdup(id);}
    notify(s,"已设为新聊天的默认模型。");
}
static Json *theme_row(Json *rows,const gchar *value,gboolean *ambiguous)
{
    Json *match=lookup(rows,value);*ambiguous=FALSE;if(match)return match;
    for(gsize i=0;rows && i<(gsize)json_object_array_length(rows);i++){
        Json *r=json_object_array_get_idx(rows,i);
        if(!g_strcmp0(strfield(r,"preference"),value)){
            if(match){*ambiguous=TRUE;return NULL;}match=r;
        }
    }
    return match;
}
static const char *color_token(Json *row,const char *name,const char *fallback)
{
    const char *hex=strfield(row,name);if(strlen(hex)!=7 || hex[0]!='#')return fallback;
    for(int i=1;i<7;i++)if(!g_ascii_isxdigit(hex[i]))return fallback;
    return hex;
}
static void draw_theme(Settings *s,const char *val,Json *row)
{
    g_free(s->displayed_theme);
    s->displayed_theme=g_strdup(row?strfield(row,"id"):val);
    GtkSettings *gtk=gtk_widget_get_settings(s->page);
    if(s->palette){
        gtk_style_context_remove_provider_for_screen(gtk_widget_get_screen(s->page),GTK_STYLE_PROVIDER(s->palette));
        g_clear_object(&s->palette);
    }
    if(!strcmp(val,"system"))gtk_settings_reset_property(gtk,"gtk-application-prefer-dark-theme");
    else g_object_set(gtk,"gtk-application-prefer-dark-theme",row?!strcmp(strfield(row,"scheme"),"dark"):!strcmp(val,"dark"),NULL);
    if(!row)return;
    gboolean dark=!strcmp(strfield(row,"scheme"),"dark");
    Json *tokens=field(row,"tokens");const char *background=color_token(tokens,"background",dark?"#1b1d21":"#f7f8fa");
    const char *surface=color_token(tokens,"surface",dark?"#2a2e35":"#ffffff"),*text=color_token(tokens,"text",dark?"#eeeeee":"#202124");
    const char *accent=color_token(row,"accent",dark?"#92baff":"#2671bd"),*secondary=color_token(tokens,"secondary",dark?"#b5b9bd":"#636970");
    gchar *css=g_strdup_printf("@define-color theme_bg_color %s; @define-color theme_fg_color %s; @define-color theme_base_color %s; @define-color theme_text_color %s; @define-color theme_selected_bg_color %s; window.background, stack { background-color:%s; color:%s; } list, textview text, entry { background-color:%s; color:%s; } .dim-label { color:%s; } selection, row:selected { background-color:%s; }",background,text,surface,text,accent,background,text,surface,text,secondary,accent);
    s->palette=gtk_css_provider_new();GError *err=NULL;
    if(gtk_css_provider_load_from_data(s->palette,css,-1,&err))gtk_style_context_add_provider_for_screen(gtk_widget_get_screen(s->page),GTK_STYLE_PROVIDER(s->palette),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION+1);
    g_clear_error(&err);g_free(css);
}
static void refill_themes(Settings *s)
{
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(s->theme));
    item(s->theme,"system","跟随系统");item(s->theme,"light","科技白");item(s->theme,"dark","科技黑");
    for(gsize i=0;s->theme_rows&&i<(gsize)json_object_array_length(s->theme_rows);i++){Json *r=json_object_array_get_idx(s->theme_rows,i);item(s->theme,strfield(r,"id"),strfield(r,"name"));}
}
static gboolean refresh_theme_inventory(LinuxClient *c)
{
    Settings *s=g_object_get_data(G_OBJECT(c->window),"dunlin-settings");if(!s||c->busy)return FALSE;
    if(!g_mutex_trylock(&c->lock))return FALSE;
    char *raw=dc_extensions_call(c->store,"{\"op\":\"extensions.themes\"}",NULL);g_mutex_unlock(&c->lock);
    Json *reply=raw?json_tokener_parse(raw):NULL;dc_free(raw);
    if(!reply||!json_object_get_boolean(field(reply,"ok"))||!json_object_is_type(field(reply,"data"),json_type_array)){json_object_put(reply);return FALSE;}
    json_object_put(s->theme_rows);s->theme_rows=json_object_get(field(reply,"data"));json_object_put(reply);
    gboolean previous=s->syncing,ambiguous=FALSE;s->syncing=TRUE;refill_themes(s);
    gchar *val=copilot_pref_read(c,"theme");const gchar *id=val?val:"system";Json *row=theme_row(s->theme_rows,id,&ambiguous);
    if(!row && strcmp(id,"system")&&strcmp(id,"dark")&&strcmp(id,"light")){
        id="system";copilot_pref_save(c,"theme",id);
    }
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->theme),row?strfield(row,"id"):id);
    draw_theme(s,id,row);g_free(val);s->syncing=previous;return TRUE;
}
void copilot_settings_refresh_themes(LinuxClient *c) { (void)refresh_theme_inventory(c); }
gboolean copilot_settings_apply_theme(LinuxClient *c,const gchar *preference)
{
    if(!preference||!*preference||!c->window || c->busy)return FALSE;
    Settings *s=g_object_get_data(G_OBJECT(c->window),"dunlin-settings");if(!s)return FALSE;
    gboolean builtin=!strcmp(preference,"system")||!strcmp(preference,"light")||!strcmp(preference,"dark"),ambiguous=FALSE;
    /* Recheck the live host inventory. A package can be disabled between a web event and its native delivery. */
    gchar *wanted=g_strdup(preference);
    if(!builtin && !refresh_theme_inventory(c)){g_free(wanted);return FALSE;}
    Json *row=theme_row(s->theme_rows,wanted,&ambiguous);
    if(!builtin && (!row||ambiguous)){g_free(wanted);return FALSE;}
    const char *id=builtin?wanted:strfield(row,"id");
    gboolean saved=copilot_pref_save(c,"theme",id);
    if(saved){gboolean was=s->syncing;s->syncing=TRUE;gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->theme),id);draw_theme(s,id,row);s->syncing=was;}
    g_free(wanted);return saved;
}
static const char theme_error[]="主题已不可用或外观偏好未能写入。";
static void theme_changed(GtkComboBox *button,gpointer data)
{
    Settings *s=data;if(s->syncing)return;
    const char *val=gtk_combo_box_get_active_id(button);if(!val)return;
    if(!copilot_settings_apply_theme(s->client,val)){
        /* 忙状态前排队的 changed 也可能迟到。按已应用值恢复，不再触发保存。 */
        s->syncing=TRUE;
        gtk_combo_box_set_active_id(button,s->displayed_theme?s->displayed_theme:"system");
        s->syncing=FALSE;
        if(!s->client->busy)notify(s,theme_error);
    }else if(!g_strcmp0(gtk_label_get_text(GTK_LABEL(s->notice)),theme_error)){
        gtk_widget_hide(s->notice);
        gtk_label_set_text(GTK_LABEL(s->notice),"");
        gtk_widget_set_tooltip_text(s->notice,NULL);
        if(GTK_IS_LABEL(s->client->status)&&!g_strcmp0(gtk_label_get_text(GTK_LABEL(s->client->status)),theme_error))
            copilot_status(s->client,"");
    }
}
static void apply_text_size(Settings *s,const gchar *id)
{
    GtkStyleContext *style=gtk_widget_get_style_context(GTK_WIDGET(s->client->window));
    gtk_style_context_remove_class(style,"chat-text-small");
    gtk_style_context_remove_class(style,"chat-text-large");
    if(!g_strcmp0(id,"small"))gtk_style_context_add_class(style,"chat-text-small");
    else if(!g_strcmp0(id,"large"))gtk_style_context_add_class(style,"chat-text-large");
}
static void read_text_size(Settings *s)
{
    gchar *saved=copilot_pref_read(s->client,"text-size");
    gboolean previous=s->syncing;s->syncing=TRUE;
    if(!saved || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->text_size),saved))
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->text_size),"standard");
    apply_text_size(s,gtk_combo_box_get_active_id(GTK_COMBO_BOX(s->text_size)));
    s->syncing=previous;g_free(saved);
}
static void text_size_changed(GtkComboBox *combo,gpointer data)
{
    Settings *s=data;if(s->syncing)return;
    const gchar *id=gtk_combo_box_get_active_id(combo);if(!id)return;
    if(copilot_pref_save(s->client,"text-size",id))apply_text_size(s,id);
    else{read_text_size(s);notify(s,"文字大小未能保存。");}
}
static void read_permission_default(Settings *s){
    /* 模型运行时由工作线程持有存储，不能从设置页重入写连接。 */
    s->busy=s->client->busy;
    gtk_widget_set_sensitive(s->theme,!s->busy);
    gboolean pending=s->retry_read&&gtk_widget_get_visible(s->retry_read);
    gtk_widget_set_sensitive(s->model_group,!s->busy&&!pending);
    gtk_widget_set_sensitive(s->model_inventory,!s->busy&&!pending);
    if(s->retry_read)gtk_widget_set_sensitive(s->retry_read,!s->busy);
    Json *reply=s->busy?NULL:request(s->client,operation("permissions.default.get"),NULL);
    const char *mode=strfield(reply,"mode");
    const char *title=!strcmp(mode,"request")?"请求批准":!strcmp(mode,"agent")?"帮我批准":
        !strcmp(mode,"full-access")?"完全访问":s->busy?"回合结束后可查看":"读取失败";
    gtk_label_set_text(GTK_LABEL(s->permission_value),title);
    gtk_widget_set_sensitive(s->permission_reset,!strcmp(mode,"agent")||!strcmp(mode,"full-access"));
    json_object_put(reply);
}
void copilot_settings_chat_state(LinuxClient *c,gboolean permission_changed)
{
    Settings *s=c->window?g_object_get_data(G_OBJECT(c->window),"dunlin-settings"):NULL;
    if(!s||(!permission_changed&&s->busy==c->busy))return;
    read_permission_default(s);
    if(!c->busy&&s->notice&&!g_strcmp0(gtk_label_get_text(GTK_LABEL(s->notice)),busy_notice)){
        gtk_label_set_text(GTK_LABEL(s->notice),"");
        gtk_widget_set_tooltip_text(s->notice,NULL);
        gtk_widget_hide(s->notice);
        if(GTK_IS_LABEL(c->status)&&!g_strcmp0(gtk_label_get_text(GTK_LABEL(c->status)),busy_notice))
            copilot_status(c,"");
    }
}
static void reset_permission_default(GtkButton *button,Settings *s){
    (void)button;
    if(!editable(s))return;
    Json *reply=request(s->client,operation("permissions.default.reset"),NULL);
    notify(s,reply?"新聊天已恢复为请求批准。已有聊天的权限保持不变。":"未能恢复默认权限，请重试。");
    json_object_put(reply);
    read_permission_default(s);
}
static void read_general(Settings *s){
 gboolean previous=s->syncing;s->syncing=TRUE;gchar *key=copilot_pref_read(s->client,"send-key");
 read_permission_default(s);
 if(!key||!gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->send_key),key))gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->send_key),"return");
 gtk_switch_set_active(GTK_SWITCH(s->completion_notice),copilot_pref_enabled(s->client,"completion-notice"));
 gtk_switch_set_active(GTK_SWITCH(s->public_reasoning),copilot_pref_enabled(s->client,"show-reasoning"));
 gtk_switch_set_active(GTK_SWITCH(s->ptc_only),copilot_pref_enabled(s->client,"project-ptc-only"));
 gtk_switch_set_active(GTK_SWITCH(s->inbox_auto_turn),copilot_pref_enabled(s->client,"project-inbox-auto-turn"));
 gtk_switch_set_active(GTK_SWITCH(s->suggest_skill_drafts),copilot_pref_enabled(s->client,"suggest-skill-drafts"));
 g_free(key);s->syncing=previous;
}
static void refresh_general_chat(Settings *s){if(!s->client->busy)copilot_chat_flush(s->client);copilot_chat_refresh(s->client);}
static void send_key_changed(GtkComboBox *combo,Settings *s){
 if(s->syncing)return;
 const char *key=gtk_combo_box_get_active_id(combo);if(!key)return;
 if(!copilot_pref_save(s->client,"send-key",key)){read_general(s);notify(s,"发送键未能保存。");return;}refresh_general_chat(s);
}
static void general_switch_changed(GObject *object,GParamSpec *spec,Settings *s){
 (void)spec;if(s->syncing)return;const char *key=g_object_get_data(object,"preference");
 if(s->client->busy&&(object==G_OBJECT(s->ptc_only)||object==G_OBJECT(s->inbox_auto_turn))){read_general(s);return;}
 if(!copilot_pref_save(s->client,key,gtk_switch_get_active(GTK_SWITCH(object))?"true":"false")){read_general(s);notify(s,"偏好未能保存。");return;}refresh_general_chat(s);
}
static GtkWidget *general_row(GtkWidget *body,const char *title,const char *detail){
 GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,24),*words=gtk_box_new(GTK_ORIENTATION_VERTICAL,4);
 gtk_box_pack_start(GTK_BOX(words),label(title),FALSE,FALSE,0);GtkWidget *description=label(detail);gtk_style_context_add_class(gtk_widget_get_style_context(description),"dim-label");gtk_box_pack_start(GTK_BOX(words),description,FALSE,FALSE,0);
 gtk_box_pack_start(GTK_BOX(row),words,TRUE,TRUE,0);gtk_widget_set_margin_top(row,8);gtk_widget_set_margin_bottom(row,8);gtk_widget_set_size_request(row,-1,48);gtk_box_pack_start(GTK_BOX(body),row,FALSE,FALSE,0);return row;
}
static GtkWidget *general_switch(Settings *s,GtkWidget *body,const char *title,const char *detail,const char *key,const char *name){
 GtkWidget *row=general_row(body,title,detail),*toggle=gtk_switch_new();gtk_widget_set_valign(toggle,GTK_ALIGN_CENTER);gtk_widget_set_name(toggle,name);explain(toggle,title,detail);
 g_object_set_data(G_OBJECT(toggle),"preference",(gpointer)key);gtk_box_pack_end(GTK_BOX(row),toggle,FALSE,FALSE,0);g_signal_connect(toggle,"notify::active",G_CALLBACK(general_switch_changed),s);return toggle;
}
static void free_settings(gpointer data)
{
    Settings *s=data;
    if(s->palette){
        GdkScreen *screen=gdk_screen_get_default();if(screen)gtk_style_context_remove_provider_for_screen(screen,GTK_STYLE_PROVIDER(s->palette));
        g_object_unref(s->palette);
    }
    g_free(s->saved_provider);g_free(s->saved_model);g_free(s->displayed_theme);
    json_object_put(s->theme_rows);g_hash_table_destroy(s->batch_ids);g_free(s->displayed_group);g_free(s);
}
static void settings_destroyed(GtkWidget *page,GObject *window)
{
    /* 独立宿主可能先销毁设置页。后续聊天通知不得再访问旧控件，也不能移除已替换的新页。 */
    Settings *s=g_object_get_data(window,"dunlin-settings");
    if(s&&s->page==page)g_object_set_data(window,"dunlin-settings",NULL);
}
static GtkWidget *action(const char *title,GCallback cb,Settings *s)
{
    GtkWidget *b=gtk_button_new_with_label(title);
    g_signal_connect(b,"clicked",cb,s);return b;
}
static void add_provider(GtkButton *b,gpointer data){provider_editor(data,b,NULL);}
static void add_model(GtkButton *b,gpointer data){(void)b;model_editor(data,NULL);}
static void edit_provider(GtkButton *b,gpointer data){
    provider_editor(data,b,g_object_get_data(G_OBJECT(b),"row-id"));
}
static void remove_provider(GtkButton *button,gpointer data)
{
    Settings *s=data;
    LinuxClient *client=s->client;
    if(!editable(s)||client->transition||client->closing)return;
    const char *id=g_object_get_data(G_OBJECT(button),"row-id");
    GtkWindow *window=client->window;
    g_autofree gchar *directory=g_strdup(client->data_dir);
    gchar *error=NULL;
    Json *registry=request(client,operation("config.list"),&error);
    if(!registry){failed(s,"无法读取服务商",error);return;}
    Json *providers=field(registry,"providers"),*provider=lookup(providers,id);
    if(!provider){json_object_put(registry);notify(s,"服务商已发生变化，请刷新。");return;}

    Json *models=field(registry,"models"),*remaining=json_object_new_array();
    size_t linked=0;
    for(size_t i=0;i<json_object_array_length(models);i++){
        Json *model=json_object_array_get_idx(models,i);
        if(!g_strcmp0(strfield(model,"providerID"),id))linked++;
        else json_object_array_add(remaining,json_object_get(model));
    }
    g_autofree gchar *detail=linked?
        g_strdup_printf("将删除「%s」和 %zu 个关联模型配置。聊天记录和账号凭据会保留，后续发送消息时需选择其他模型。",strfield(provider,"name"),linked):
        g_strdup_printf("将删除「%s」的连接配置。聊天记录和账号凭据会保留。",strfield(provider,"name"));
    gboolean confirmed=ui_confirm_on(ui_window_owner(GTK_WIDGET(button),window),"删除服务商配置？",
        detail,linked?"删除服务商和关联模型":"删除服务商");
    if(confirmed&&client->window==window&&!client->transition&&!client->closing&&
       !g_strcmp0(client->data_dir,directory)&&editable(s)){
        for(size_t i=0;i<json_object_array_length(providers);i++){
            if(json_object_array_get_idx(providers,i)==provider){
                json_object_array_del_idx(providers,i,1);
                break;
            }
        }
        json_object_object_add(registry,"models",json_object_get(remaining));
        Json *saved=save_registry(s,registry,&error);
        if(saved)notify(s,"已删除服务商配置。");
        else if(!g_strcmp0(error,"configuration_revision_conflict"))
            notify(s,"配置已发生变化，请重新确认后重试。");
        else failed(s,"无法删除服务商",g_steal_pointer(&error));
        json_object_put(saved);
        g_free(error);
        copilot_settings_refresh(client);
    }
    json_object_put(remaining);
    json_object_put(registry);
}
static void edit_model(GtkButton *b,gpointer data){model_editor(data,g_object_get_data(G_OBJECT(b),"row-id"));}
static void clear_rows(GtkWidget *box)
{
    GList *list=gtk_container_get_children(GTK_CONTAINER(box));
    for (GList *p=list;p;p=p->next)gtk_widget_destroy(GTK_WIDGET(p->data));
    g_list_free(list);
}
static void restore_group(Settings *s)
{
    if(!s->displayed_group||!g_strcmp0(chosen(s->model_group),s->displayed_group))return;
    gboolean previous=s->syncing;
    s->syncing=TRUE;
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->model_group),s->displayed_group);
    s->syncing=previous;
}
static void group_changed(GtkComboBox *combo,Settings *s)
{
    (void)combo;
    if(s->syncing)return;
    /* 旧列表仍持有当前勾选集。只有成功读到替换列表后才能一并更换。 */
    if(!editable(s)){restore_group(s);return;}
    notify(s,"");
    copilot_settings_refresh(s->client);
}

static void provider_models(GtkButton *button,Settings *s)
{
    if(!editable(s))return;
    g_autofree gchar *id=g_strdup(g_object_get_data(G_OBJECT(button),"row-id"));
    reveal_models(s,id,NULL,FALSE);
}
typedef struct {
 Settings *settings;
 Json *base;
 char *group;
 GHashTable *ids;
 GtkWidget *output_on,*budget_on,*effort_on,*output,*budget,*effort,*feedback;
} BatchEditor;
static void batch_destroyed(GtkWidget *dialog,BatchEditor *e){
 (void)dialog;json_object_put(e->base);g_free(e->group);g_hash_table_destroy(e->ids);g_free(e);
}
static void batch_response(GtkDialog *dialog,gint response,BatchEditor *e){
 if(response!=GTK_RESPONSE_ACCEPT){gtk_widget_destroy(GTK_WIDGET(dialog));return;}
 Settings *s=e->settings;if(!editable(s))return;
 gboolean change_output=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e->output_on));
 gboolean change_budget=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e->budget_on));
 gboolean change_effort=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e->effort_on));
 if(!change_output&&!change_budget&&!change_effort){gtk_label_set_text(GTK_LABEL(e->feedback),"请至少勾选一项要修改的参数。");return;}
 Json *draft=clone_row(e->base),*models=field(draft,"models");guint changed=0;gboolean valid=TRUE;
 for(size_t i=0;i<json_object_array_length(models);i++){
  Json *m=json_object_array_get_idx(models,i);
  if(g_strcmp0(strfield(m,"providerID"),e->group)||!g_hash_table_contains(e->ids,strfield(m,"id")))continue;
  changed++;
  if(change_output)putint(m,"maxOutput",gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e->output)));
  if(change_budget)putint(m,"contextBudget",gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e->budget)));
  if(change_effort&&!set_thinking_control(m,chosen(e->effort)))valid=FALSE;
  if(change_budget||field(m,"contextBudget")){
   dc_context_capabilities cap={.model_limit=number(m,"contextLimit"),.deployment_limit=number(m,"deploymentLimit"),.client_limit=4194304,.requested_output=number(m,"maxOutput"),.output_limit=65536,.overhead_reserve=field(m,"contextReserve")?number(m,"contextReserve"):512};
   if(number(m,"outputLimit")>0)cap.output_limit=MIN(cap.output_limit,(guint64)number(m,"outputLimit"));
   if(number(m,"advertisedOutputLimit")>0)cap.output_limit=MIN(cap.output_limit,(guint64)number(m,"advertisedOutputLimit"));
   dc_context_range range;
   cap.selected_limit=(guint64)number(m,"contextBudget");
   if(dc_context_budget_with_input_limit(&cap,(guint64)number(m,"inputLimit"),&range)!=DC_CONTEXT_VALID||
      range.selected!=cap.selected_limit)valid=FALSE;
  }
 }
 if(!valid||changed!=g_hash_table_size(e->ids)){json_object_put(draft);gtk_label_set_text(GTK_LABEL(e->feedback),"所选模型中有不支持该参数或预算不兼容的配置。本次未保存任何更改。");return;}
 gchar *error=NULL;Json *saved=save_registry(s,draft,&error);json_object_put(draft);
 if(!saved){gtk_label_set_text(GTK_LABEL(e->feedback),save_error(error,"所选模型中有不支持该参数的配置。本次未保存任何更改。"));g_free(error);return;}
 json_object_put(saved);copilot_settings_refresh(s->client);notify(s,"已保存所有选中模型的参数。");gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void batch_parameters(GtkButton *button,Settings *s){
 (void)button;if(!editable(s))return;const char *group=chosen(s->model_group);
 if(!group||!*group||!strcmp(group,standalone_group)||!g_hash_table_size(s->batch_ids)){notify(s,"请先勾选同一服务商下已保存的模型。");return;}
 gchar *error=NULL;Json *base=request(s->client,operation("config.list"),&error);
 if(!base){failed(s,"无法读取模型",error);return;}
 BatchEditor *e=g_new0(BatchEditor,1);e->settings=s;e->base=base;e->group=g_strdup(group);e->ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
 GHashTableIter ids;gpointer id;g_hash_table_iter_init(&ids,s->batch_ids);while(g_hash_table_iter_next(&ids,&id,NULL))g_hash_table_add(e->ids,g_strdup(id));
 GtkWidget *dialog=editor(s,"\u6279\u91cf\u8bbe\u7f6e\u6a21\u578b\u53c2\u6570"),*grid=form(dialog);
 e->output_on=gtk_check_button_new_with_label("\u4fee\u6539\u6700\u5927\u8f93\u51fa");
 e->budget_on=gtk_check_button_new_with_label("\u4fee\u6539\u4e0a\u4e0b\u6587\u9884\u7b97");
 e->effort_on=gtk_check_button_new_with_label("\u4fee\u6539\u601d\u8003\u5f3a\u5ea6");
 e->output=gtk_spin_button_new_with_range(1,65536,1);e->budget=gtk_spin_button_new_with_range(1,4194304,1);e->effort=gtk_combo_box_text_new();e->feedback=label("");
 explain(e->output,"批量最大输出","一次回复允许生成的最大词元数。仅修改勾选的选项。");
 explain(e->budget,"批量上下文预算","设置历史、提示、工具和回复可用的总窗口。");
 explain(e->effort,"批量思考强度","所有选中模型都支持所选强度时才能一起保存。");
 gtk_spin_button_set_value(GTK_SPIN_BUTTON(e->output),4096);gtk_spin_button_set_value(GTK_SPIN_BUTTON(e->budget),32768);
 const char *efforts[]={"default","none","low","medium","high","xhigh","max","minimal","ultra","thinking-on","thinking-off"};
 const char *titles[]={"默认","关闭","低","中","高","极高","最大","最小","超高","开启思考","关闭思考"};
 for(size_t i=0;i<G_N_ELEMENTS(efforts);i++)item(e->effort,efforts[i],titles[i]);
 gtk_combo_box_set_active(GTK_COMBO_BOX(e->effort),0);
 form_row(grid,0,"",e->output_on);form_row(grid,1,"最大输出",e->output);form_row(grid,2,"",e->budget_on);form_row(grid,3,"上下文预算（tokens）",e->budget);form_row(grid,4,"",e->effort_on);form_row(grid,5,"思考强度",e->effort);form_row(grid,6,"",e->feedback);
 g_signal_connect(dialog,"response",G_CALLBACK(batch_response),e);g_signal_connect(dialog,"destroy",G_CALLBACK(batch_destroyed),e);gtk_widget_show_all(dialog);
}

static gchar *provider_usage_summary(const char *raw)
{
    Json *reply = raw ? json_tokener_parse(raw) : NULL;
    Json *data = json_object_get_boolean(field(reply, "ok")) ? field(reply, "data") : NULL;
    GString *summary = g_string_new(NULL);
    Json *tokens = field(data, "remainingTokens");
    if (json_object_is_type(tokens, json_type_int) && json_object_get_int64(tokens) >= 0)
        g_string_append_printf(summary, "剩余 %" G_GINT64_FORMAT " Token", json_object_get_int64(tokens));
    Json *balances = field(data, "balances"), *windows = field(data, "windows");
    for (gsize i = 0; json_object_is_type(balances, json_type_array) && i < json_object_array_length(balances); i++) {
        Json *item = json_object_array_get_idx(balances, i);
        const char *kind = strfield(item, "kind"), *amount = strfield(item, "amount");
        const char *currency = strfield(item, "currency");
        const char *name = !strcmp(kind, "available") ? "可用余额" :
                           !strcmp(kind, "recharge") ? "充值余额" :
                           !strcmp(kind, "bonus") ? "赠送余额" : NULL;
        /* The C service projects amounts to bounded, plain decimal strings. */
        if (name && strlen(currency) == 3 && *amount)
            g_string_append_printf(summary, "%s%s %s %s", summary->len ? " · " : "", name, currency, amount);
    }
    for (gsize i = 0; json_object_is_type(windows, json_type_array) && i < json_object_array_length(windows); i++) {
        Json *item = json_object_array_get_idx(windows, i);
        const char *window = strfield(item, "window");
        const char *name = !strcmp(window, "5h") ? "5 小时" :
                           !strcmp(window, "7d") ? "7 天" :
                           !strcmp(window, "monthTotal") ? "本月会员" :
                           !strcmp(window, "monthCode") ? "本月 Kimi Code" : NULL;
        Json *percent = field(item, "remainingPercent");
        if (!name || (!json_object_is_type(percent, json_type_double) &&
                      !json_object_is_type(percent, json_type_int))) continue;
        double remaining = json_object_get_double(percent);
        if (!isfinite(remaining) || remaining < 0 || remaining > 100) continue;
        g_string_append_printf(summary, "%s%s剩余 %.1f%%", summary->len ? " · " : "", name, remaining);
    }
    json_object_put(reply);
    return g_string_free(summary, FALSE);
}

typedef struct {
    gint references;
    LinuxClient *client;
    GtkWidget *status, *button;
    gchar *directory, *auth, *endpoint, *reference;
    GCancellable *cancel;
    gboolean started;
} ProviderUsage;

typedef struct {
    dc_linux_vault native;
    GCancellable *cancel;
} ProviderUsageVault;

static int provider_usage_load(void *raw, const char *reference, char **value)
{
    ProviderUsageVault *vault = raw;
    return dc_linux_vault_load_optional_unlocked(&vault->native, reference, value, vault->cancel);
}

static void provider_usage_free(gpointer raw)
{
    ProviderUsage *usage = raw;
    if (!g_atomic_int_dec_and_test(&usage->references)) return;
    g_object_unref(usage->cancel);
    g_free(usage->directory);
    g_free(usage->auth);
    g_free(usage->endpoint);
    g_free(usage->reference);
    g_free(usage);
}

static void provider_usage_fetch(GTask *task, gpointer source, gpointer raw, GCancellable *cancel)
{
    (void)source;
    ProviderUsage *usage = raw;
    if (g_task_return_error_if_cancelled(task)) return;
    ProviderUsageVault storage = {{"org.dunlin.Copilot.Provider", usage->directory, 0}, cancel};
    dc_model_vault vault = {&storage, provider_usage_load, NULL};
    char *credential = dc_account_model_credential_current(
        usage->directory, usage->auth, usage->reference, &vault, NULL);
    char *result = credential && *credential && !g_cancellable_is_cancelled(cancel) ?
        dc_provider_usage_query(usage->auth, usage->endpoint, credential) : NULL;
    if (credential) {
        for (volatile char *p = credential; *p; ++p) *p = '\0';
        dc_free(credential);
    }
    g_task_return_pointer(task, result, dc_free);
}

static void provider_usage_done(GObject *object, GAsyncResult *result, gpointer raw)
{
    (void)object;
    (void)raw;
    GTask *task = G_TASK(result);
    ProviderUsage *usage = g_task_get_task_data(task);
    char *response = g_task_propagate_pointer(task, NULL);
    LinuxClient *client = usage->client;
    if (client && !client->closing) {
        gboolean current = !client->pending_identity && !g_strcmp0(client->data_dir, usage->directory);
        gchar *summary = provider_usage_summary(current ? response : NULL);
        gtk_label_set_text(GTK_LABEL(usage->status), *summary ? summary : "额度暂不可用");
        gtk_widget_set_sensitive(usage->button, TRUE);
        g_free(summary);
    }
    dc_free(response);
}

static void provider_usage_start(GtkWidget *widget, ProviderUsage *usage)
{
    if (widget != usage->button && usage->started) return;
    if (!usage->client || usage->client->closing || usage->client->pending_identity ||
        !gtk_widget_get_sensitive(usage->button)) return;
    usage->started = TRUE;
    gtk_widget_set_sensitive(usage->button, FALSE);
    gtk_label_set_text(GTK_LABEL(usage->status), "正在查询额度…");
    GTask *task = g_task_new(NULL, usage->cancel, provider_usage_done, NULL);
    g_atomic_int_inc(&usage->references);
    g_task_set_task_data(task, usage, provider_usage_free);
    g_task_run_in_thread(task, provider_usage_fetch);
    g_object_unref(task);
}

static void provider_usage_destroy(GtkWidget *widget, ProviderUsage *usage)
{
    (void)widget;
    usage->client = NULL;
    g_cancellable_cancel(usage->cancel);
}

static void add_provider_usage(Settings *settings, GtkWidget *line, GtkWidget *inner, Json *row)
{
    const char *auth = strfield(row, "authentication"), *endpoint = strfield(row, "endpoint");
    if (!*auth) auth = "auto";
    if (!dc_provider_usage_supported(auth, endpoint)) return;
    const char *reference = strfield(row, "credentialID");
    if (!*reference) reference = strfield(row, "id");
    if (!*reference) return;
    ProviderUsage *usage = g_new0(ProviderUsage, 1);
    usage->references = 1;
    usage->client = settings->client;
    usage->directory = g_strdup(settings->client->data_dir);
    usage->auth = g_strdup(auth);
    usage->endpoint = g_strdup(endpoint);
    usage->reference = g_strdup(reference);
    usage->cancel = g_cancellable_new();
    usage->status = label("");
    usage->button = gtk_button_new_with_label("刷新额度");
    g_signal_connect(usage->button, "clicked", G_CALLBACK(provider_usage_start), usage);
    gtk_box_pack_start(GTK_BOX(inner), usage->status, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(line), usage->button, FALSE, FALSE, 0);
    g_object_set_data_full(G_OBJECT(line), "provider-usage", usage, provider_usage_free);
    g_signal_connect(line, "map", G_CALLBACK(provider_usage_start), usage);
    g_signal_connect(line, "destroy", G_CALLBACK(provider_usage_destroy), usage);
}

static void refresh_list(Settings *s,GtkWidget *box,Json *list,gboolean legacy)
{
    CopilotSettingsPager *pager=legacy?&s->legacy_pager:&s->provider_pager;
    clear_rows(box);
    GPtrArray *rows=g_ptr_array_new();
    for(size_t i=0;json_object_is_type(list,json_type_array)&&i<json_object_array_length(list);i++){
        Json *row=json_object_array_get_idx(list,i);
        if(legacy&&*strfield(row,"providerID"))continue;
        if(legacy&&s->focus_model&&!g_strcmp0(s->focus_model,strfield(row,"id")))
            pager->index=rows->len/COPILOT_SETTINGS_PAGE_SIZE;
        g_ptr_array_add(rows,row);
    }
    copilot_settings_pager_update(pager,rows->len,legacy?"模型":"服务商");
    if(!rows->len)gtk_box_pack_start(GTK_BOX(box),label(legacy?"尚未配置独立连接。":"尚未配置服务商。"),FALSE,FALSE,0);
    guint start=pager->index*COPILOT_SETTINGS_PAGE_SIZE;
    for(guint i=start;i<MIN(rows->len,start+COPILOT_SETTINGS_PAGE_SIZE);i++){
        Json *row=g_ptr_array_index(rows,i);
        const char *id=strfield(row,"id");
        GtkWidget *line=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
        gchar *desc=legacy?g_strdup_printf("%s · %s",strfield(row,"model"),strfield(row,"protocolName")):g_strdup(strfield(row,"endpoint"));
        GtkWidget *inner=gtk_box_new(GTK_ORIENTATION_VERTICAL,2);
        gtk_box_pack_start(GTK_BOX(inner),ui_label(strfield(row,"name")),FALSE,FALSE,0);
        gtk_box_pack_start(GTK_BOX(inner),ui_label(desc),FALSE,FALSE,0);
        g_free(desc);
        gtk_box_pack_start(GTK_BOX(line),inner,TRUE,TRUE,0);
        GtkWidget *edit=action("编辑",legacy?G_CALLBACK(edit_model):G_CALLBACK(edit_provider),s);
        g_object_set_data_full(G_OBJECT(edit),"row-id",g_strdup(id),g_free);
        gchar *tip=g_strdup_printf("编辑「%s」的%s。",strfield(row,"name"),legacy?"模型参数":"连接和认证方式");
        gtk_widget_set_tooltip_text(edit,tip);
        g_free(tip);
        if(!legacy){
            GtkWidget *remove=action("删除服务商…",G_CALLBACK(remove_provider),s);
            g_object_set_data_full(G_OBJECT(remove),"row-id",g_strdup(id),g_free);
            gtk_widget_set_tooltip_text(remove,"删除连接前会列出关联的模型数量。保留聊天和账号凭据。");
            gtk_box_pack_end(GTK_BOX(line),remove,FALSE,FALSE,0);
            add_provider_usage(s,line,inner,row);
            GtkWidget *models=action("管理模型",G_CALLBACK(provider_models),s);
            g_object_set_data_full(G_OBJECT(models),"row-id",g_strdup(id),g_free);
            gtk_widget_set_tooltip_text(models,"查看此服务商的模型，设置聊天入口和参数。");
            gtk_box_pack_end(GTK_BOX(line),models,FALSE,FALSE,0);
        }
        gtk_box_pack_end(GTK_BOX(line),edit,FALSE,FALSE,0);
        gtk_box_pack_start(GTK_BOX(box),line,FALSE,FALSE,0);
    }
    g_ptr_array_unref(rows);
    gtk_widget_show_all(box);
}

static void turn_settings_page(GtkButton *button,Settings *s)
{
    if(!editable(s))return;
    gboolean legacy=GTK_WIDGET(button)==s->legacy_pager.back||GTK_WIDGET(button)==s->legacy_pager.next;
    CopilotSettingsPager *pager=legacy?&s->legacy_pager:&s->provider_pager;
    gchar *error=NULL;
    Json *registry=request(s->client,operation("config.list"),&error);
    if(!registry){failed(s,"无法读取配置",error);return;}
    if(GTK_WIDGET(button)==pager->next)pager->index++;
    else if(pager->index)pager->index--;
    refresh_list(s,legacy?s->models:s->providers,field(registry,legacy?"models":"providers"),legacy);
    json_object_put(registry);
}
void copilot_settings_refresh(LinuxClient *c)
{
    Settings *s=g_object_get_data(G_OBJECT(c->window),"dunlin-settings");
    if (!s) return;
    read_text_size(s);
    read_general(s);
    if(c->busy)return;
    gchar *err=NULL;Json *registry=request(c,operation("config.list"),&err);
    if (!registry){restore_group(s);failed(s,"本地设置不可用",err);return;}
    s->loaded_revision=number(registry,"revision");
    gtk_widget_hide(s->retry_read);
    gtk_widget_set_sensitive(s->model_group,TRUE);
    gtk_widget_set_sensitive(s->model_inventory,TRUE);
    s->syncing=TRUE;gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(s->selected));
    gchar *group=g_strdup(s->focus_provider?s->focus_provider:chosen(s->model_group));
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(s->model_group));
    item(s->model_group,"","请选择服务商");
    item(s->model_group,standalone_group,"独立连接");
    Json *providers=field(registry,"providers"),*models=field(registry,"models");
    for(size_t i=0;i<json_object_array_length(providers);i++){
        Json *p=json_object_array_get_idx(providers,i);
        item(s->model_group,strfield(p,"id"),strfield(p,"name"));
    }
    gboolean restored=gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->model_group),group);
    guint total_providers=json_object_array_length(providers);
    if(!restored||(!s->had_providers&&!*group)){
        gtk_combo_box_set_active(GTK_COMBO_BOX(s->model_group),total_providers?2:json_object_array_length(models)?1:0);
    }
    s->had_providers=total_providers>0;
    const char *selection=chosen(s->model_group);
    if(g_strcmp0(selection,s->displayed_group))s->legacy_pager.index=0;
    g_free(s->displayed_group);
    s->displayed_group=g_strdup(selection);
    gboolean has_provider=lookup(providers,selection)!=NULL;
    gboolean standalone=!strcmp(selection,standalone_group);
    GtkWidget *model_actions=g_object_get_data(G_OBJECT(s->page),"models.actions");
    if(model_actions)gtk_widget_set_visible(model_actions,has_provider);
    g_free(group);
    refresh_list(s,s->providers,providers,FALSE);
    gboolean same_revision=s->loaded_revision==s->saved_revision;
    gboolean discover=s->discover&&same_revision&&!g_strcmp0(selection,s->focus_provider);
    gboolean kept=has_provider&&s->focus_model&&same_revision&&
        copilot_provider_models_edited(s->inventory_view,registry,selection,s->focus_model,discover);
    if(!kept){
        s->inventory_view=NULL;
        ui_clear(s->model_inventory);
        g_hash_table_remove_all(s->batch_ids);
    }
    if(has_provider){
        if(!kept){
            s->inventory_view=copilot_provider_models_view(c,registry,selection,GTK_COMBO_BOX(s->model_group),
                s->batch_ids,G_CALLBACK(edit_model),s,s->focus_model,discover);
            gtk_box_pack_start(GTK_BOX(s->model_inventory),s->inventory_view,FALSE,FALSE,0);
        }
    }else if(!standalone){
        gtk_box_pack_start(GTK_BOX(s->model_inventory),label(total_providers?
            "请选择上方服务商，查看或添加模型。":"添加服务商后即可读取模型目录。"),FALSE,FALSE,0);
        if(!total_providers)ui_button(s->model_inventory,"添加服务商…",G_CALLBACK(add_provider),s);
    }
    gtk_widget_show_all(s->model_inventory);
    GtkWidget *legacy=g_object_get_data(G_OBJECT(s->page),"models.legacy");
    if(legacy)gtk_widget_set_visible(legacy,standalone);
    if(standalone)refresh_list(s,s->models,models,TRUE);
    else clear_rows(s->models);
    /* 聊天和默认模型下拉框须包含所有可见配置，不能受当前搜索或页码影响。 */
    for(size_t i=0;i<json_object_array_length(models);i++){
        Json *row=json_object_array_get_idx(models,i);
        if(!field(row,"chatVisible")||json_object_get_boolean(field(row,"chatVisible")))
            item(s->selected,strfield(row,"id"),strfield(row,"name"));
    }
    gchar *def=copilot_pref_read(c,"default-model");
    Json *default_row=lookup(field(registry,"models"),def);
    if (!default_row || (field(default_row,"chatVisible")&&!json_object_get_boolean(field(default_row,"chatVisible")))) {
        g_free(def);def=g_strdup("");Json *models=field(registry,"models");
        for(gsize i=0;i<(gsize)json_object_array_length(models);i++){Json *m=json_object_array_get_idx(models,i);if(!field(m,"chatVisible")||json_object_get_boolean(field(m,"chatVisible"))){g_free(def);def=g_strdup(strfield(m,"id"));break;}}
        copilot_pref_save(c,"default-model",def);
    }
    /* 无会话时的选择器和下一次新建聊天共用有效默认值。已绑定的聊天不跟随偏好改变。 */
    if((!c->chat_id||!*c->chat_id)&&g_strcmp0(def,c->model_id)){
        g_free(c->model_id);c->model_id=g_strdup(def);
    }
    copilot_chat_sync_model_caption(c,registry);
    /* 本区展示新聊天的默认值，当前聊天未绑定或另有模型时也要正确回显。 */
    gboolean available=def&&*def&&gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->selected),def);
    gtk_widget_set_sensitive(s->selected,available);
    gtk_widget_set_sensitive(s->default_button,available);
    gtk_widget_set_sensitive(s->switch_button,available&&c->chat_id&&*c->chat_id);
    g_free(def);s->syncing=FALSE;json_object_put(registry);copilot_settings_refresh_themes(c);
}
static GtkWidget *section(GtkWidget *parent,const gchar *title,GtkWidget *button)
{
    GtkWidget *bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,10),*heading=label(title);
    PangoAttrList *attrs=pango_attr_list_new();pango_attr_list_insert(attrs,pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    gtk_label_set_attributes(GTK_LABEL(heading),attrs);pango_attr_list_unref(attrs);
    gtk_box_pack_start(GTK_BOX(bar),heading,TRUE,TRUE,0);if(button)gtk_box_pack_end(GTK_BOX(bar),button,FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(parent),bar,FALSE,FALSE,0);
    GtkWidget *content=gtk_box_new(GTK_ORIENTATION_VERTICAL,10);gtk_style_context_add_class(gtk_widget_get_style_context(content),"mac-card");
    gtk_box_pack_start(GTK_BOX(parent),content,FALSE,FALSE,0);return content;
}
static GtkWidget *presentation_settings_page(GtkWidget *stack,const char *id,const char *title,const char *subtitle){
 GtkWidget *body,*page=ui_page(title,&body);gtk_style_context_add_class(gtk_widget_get_style_context(page),"mac-settings-content");
 GtkWidget *description=ui_label(subtitle);gtk_style_context_add_class(gtk_widget_get_style_context(description),"dim-label");gtk_box_pack_start(GTK_BOX(body),description,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(body),gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),FALSE,FALSE,8);
 gtk_stack_add_named(GTK_STACK(stack),page,id);return body;
}
void copilot_settings_section(LinuxClient *c,const char *section){
 Settings *s=g_object_get_data(G_OBJECT(c->window),"dunlin-settings");if(!s)return;notify(s,"");GtkStack *stack=g_object_get_data(G_OBJECT(s->page),"presentation.settings.stack");if(!strcmp(section,"通用")||!strcmp(section,"外观")){
 GtkWidget *controls=g_object_get_data(G_OBJECT(s->page),"presentation.appearance.controls"),*body=g_object_get_data(G_OBJECT(s->page),!strcmp(section,"通用")?"presentation.general.body":"presentation.appearance.body");
 if(controls&&gtk_widget_get_parent(controls)!=body){g_object_ref(controls);gtk_container_remove(GTK_CONTAINER(gtk_widget_get_parent(controls)),controls);gtk_box_pack_start(GTK_BOX(body),controls,FALSE,FALSE,0);g_object_unref(controls);}
 }
 /* Refresh before mapping the selected page so discarded provider rows cannot
  * start credential lookups and contend with the replacement rows. */
 if(c->busy)copilot_settings_chat_state(c,FALSE);
 else copilot_settings_refresh(c);
 if(gtk_stack_get_child_by_name(stack,section))gtk_stack_set_visible_child_name(stack,section);
}
GtkWidget *copilot_settings_new(LinuxClient *client)
{
    Settings *s=g_new0(Settings,1);s->client=client;s->batch_ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
    s->page=gtk_box_new(GTK_ORIENTATION_VERTICAL,0);GtkWidget *stack=gtk_stack_new();gtk_stack_set_homogeneous(GTK_STACK(stack),FALSE);gtk_box_pack_start(GTK_BOX(s->page),stack,TRUE,TRUE,0);g_object_set_data(G_OBJECT(s->page),"presentation.settings.stack",stack);
    g_object_set_data_full(G_OBJECT(client->window),"dunlin-settings",s,free_settings);
    g_signal_connect_object(s->page,"destroy",G_CALLBACK(settings_destroyed),client->window,G_CONNECT_AFTER);
    GtkWidget *general=presentation_settings_page(stack,"通用","通用","为日常聊天设置默认行为。");
    GtkWidget *providers=presentation_settings_page(stack,"服务商","服务商","仅管理服务地址、协议与账号认证；模型在“模型”页管理。");
    GtkWidget *models=presentation_settings_page(stack,"模型","模型","按服务商加载并勾选聊天模型，在同一处管理模型参数。");
    GtkWidget *mcp=presentation_settings_page(stack,"MCP 工具","MCP 工具","配置工具连接与调用方式。");
    GtkWidget *web_search=presentation_settings_page(stack,"网页搜索","网页搜索","为当前身份设置 Exa 网页搜索。");
    GtkWidget *appearance=presentation_settings_page(stack,"外观","外观与皮肤","选择整体外观；第三方主题可以先预览，再决定应用。");
    GtkWidget *imports=presentation_settings_page(stack,"导入配置","导入配置","从静态配置生成当前身份的配置草案。");
    GtkWidget *calls=presentation_settings_page(stack,"语音与视频","语音与视频","选择设备、AI 服务与通话记录方式。");
    GtkWidget *account_box=section(providers,"DeepSeek 账号",NULL);
    ui_button(account_box,"网页登录 DeepSeek 账号…",G_CALLBACK(copilot_deepseek_open),client);
    GtkWidget *plan_box=section(providers,"账号套餐",NULL);
    ui_button(plan_box,"网页登录 Kimi Code…",G_CALLBACK(copilot_kimi_open),client);
    ui_button(plan_box,"Continue with ChatGPT",G_CALLBACK(copilot_chatgpt_open),client);
    GtkWidget *mcp_box=section(mcp,"MCP 工具",NULL);
    ui_button(mcp_box,"配置 MCP 工具服务器…",G_CALLBACK(copilot_mcp_open),client);
    ui_button(section(web_search,"Exa",NULL),"配置网页搜索…",G_CALLBACK(copilot_web_search_open),client);
    GtkWidget *add=action("添加服务商",G_CALLBACK(add_provider),s);
    gtk_widget_set_tooltip_text(add,"添加 API 或本地连接，保存后自动读取服务商的模型目录。");
    GtkWidget *provider_section=section(providers,"服务商",add);
    copilot_settings_pager_init(&s->provider_pager,provider_section,G_CALLBACK(turn_settings_page),s);
    s->providers=gtk_box_new(GTK_ORIENTATION_VERTICAL,10);
    gtk_box_pack_start(GTK_BOX(provider_section),s->providers,FALSE,FALSE,0);
    GtkWidget *group_row=section(models,"选择服务商",NULL);
    s->model_group=gtk_combo_box_text_new();
    fit_combo(s->model_group);
    explain(s->model_group,"Configuration provider","仅筛选当前设置页，切换服务商不会改变进行中的聊天。");
    gtk_box_pack_start(GTK_BOX(group_row),s->model_group,FALSE,FALSE,0);
    s->model_inventory=gtk_box_new(GTK_ORIENTATION_VERTICAL,10);
    gtk_box_pack_start(GTK_BOX(group_row),s->model_inventory,FALSE,FALSE,0);
    GtkWidget *model_actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    g_object_set_data(G_OBJECT(s->page),"models.actions",model_actions);
    gtk_box_pack_start(GTK_BOX(group_row),model_actions,FALSE,FALSE,0);
    GtkWidget *batch=ui_button(model_actions,"批量设置已勾选模型…",G_CALLBACK(batch_parameters),s);
    gtk_widget_set_tooltip_text(batch,"一次修改当前服务商下所有页中已保存并勾选的模型。新模型请先保存选择。");
    GtkWidget *manual=ui_button(model_actions,"在此服务商下手动添加模型…",G_CALLBACK(add_model),s);
    gtk_widget_set_tooltip_text(manual,"目录未列出需要的模型时，可按服务端 ID 手动添加。");
    gtk_widget_show_all(model_actions);
    gtk_widget_set_no_show_all(model_actions,TRUE);
    g_signal_connect(s->model_group,"changed",G_CALLBACK(group_changed),s);
    GtkWidget *parameters=gtk_box_new(GTK_ORIENTATION_VERTICAL,10);
    gtk_box_pack_start(GTK_BOX(models),parameters,FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(parameters),label("独立连接模型"),FALSE,FALSE,0);
    g_object_set_data(G_OBJECT(s->page),"models.legacy",parameters);
    copilot_settings_pager_init(&s->legacy_pager,parameters,G_CALLBACK(turn_settings_page),s);
    s->models=gtk_box_new(GTK_ORIENTATION_VERTICAL,10);
    gtk_box_pack_start(GTK_BOX(parameters),s->models,FALSE,FALSE,0);
    gtk_widget_show_all(parameters);
    gtk_widget_set_no_show_all(parameters,TRUE);
    GtkWidget *row=section(models,"新聊天默认模型",NULL),*line=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    s->selected=gtk_combo_box_text_new();
    fit_combo(s->selected);
    explain(s->selected,"选择聊天模型","选择模型后，可切换当前聊天或仅设为新聊天的默认值。");
    gtk_box_pack_start(GTK_BOX(line),s->selected,TRUE,TRUE,0);
    s->switch_button=ui_button(line,"切换当前聊天模型",G_CALLBACK(switch_model),s);
    s->default_button=ui_button(line,"设为默认",G_CALLBACK(default_model),s);
    gtk_widget_set_tooltip_text(s->switch_button,"先打开对话，再预览并确认下一轮使用的模型。");
    gtk_widget_set_tooltip_text(s->default_button,"仅影响随后创建的聊天，现有对话继续使用原模型。");
    gtk_box_pack_start(GTK_BOX(row),line,FALSE,FALSE,0);
    row=section(general,"外观与显示",NULL);s->theme=gtk_combo_box_text_new();
    item(s->theme,"system","跟随系统");item(s->theme,"light","科技白");item(s->theme,"dark","科技黑");
    g_signal_connect(s->theme,"changed",G_CALLBACK(theme_changed),s);line=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);
    gtk_box_pack_start(GTK_BOX(line),label("外观"),TRUE,TRUE,0);gtk_box_pack_end(GTK_BOX(line),s->theme,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(row),line,FALSE,FALSE,0);
    line=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);s->text_size=gtk_combo_box_text_new();
    item(s->text_size,"small","较小");item(s->text_size,"standard","标准");item(s->text_size,"large","较大");
    explain(s->text_size,"文字大小","调整界面文字大小，不改变消息内容。");
    gtk_box_pack_start(GTK_BOX(line),label("文字大小"),TRUE,TRUE,0);gtk_box_pack_end(GTK_BOX(line),s->text_size,FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(row),line,FALSE,FALSE,0);g_signal_connect(s->text_size,"changed",G_CALLBACK(text_size_changed),s);
    GtkWidget *language=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);gtk_box_pack_start(GTK_BOX(language),label("语言"),TRUE,TRUE,0);gtk_box_pack_end(GTK_BOX(language),label("简体中文"),FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(row),language,FALSE,FALSE,0);
    g_object_set_data(G_OBJECT(s->page),"presentation.appearance.controls",row);g_object_set_data(G_OBJECT(s->page),"presentation.general.body",general);g_object_set_data(G_OBJECT(s->page),"presentation.appearance.body",appearance);
    GtkWidget *access=section(general,"工具权限",NULL);
    GtkWidget *defaults=general_row(access,"新聊天默认权限","跟随你在聊天中选择的权限。恢复默认只影响以后新建的聊天。");
    s->permission_value=label("");
    s->permission_reset=action("恢复为请求批准",G_CALLBACK(reset_permission_default),s);
    gtk_widget_set_name(s->permission_reset,"settings.permission.reset");
    gtk_widget_set_valign(s->permission_reset,GTK_ALIGN_CENTER);
    explain(s->permission_reset,"恢复为请求批准","后续新建的聊天在修改文件前会询问你。已有聊天的权限保持不变。");
    gtk_box_pack_end(GTK_BOX(defaults),s->permission_reset,FALSE,FALSE,0);
    gtk_box_pack_end(GTK_BOX(defaults),s->permission_value,FALSE,FALSE,0);
    GtkWidget *input=section(general,"输入与通知",NULL),*send_row=general_row(input,"发送消息","Shift + Return 换行，输入法候选确认不会发送。");
    s->send_key=gtk_combo_box_text_new();item(s->send_key,"return","Return 发送");item(s->send_key,"control-return","Ctrl + Return 发送");gtk_widget_set_name(s->send_key,"settings.send-key");explain(s->send_key,"发送消息","选择发送消息的快捷键。Shift + Return 始终换行。");gtk_widget_set_valign(s->send_key,GTK_ALIGN_CENTER);gtk_box_pack_end(GTK_BOX(send_row),s->send_key,FALSE,FALSE,0);g_signal_connect(s->send_key,"changed",G_CALLBACK(send_key_changed),s);
    gtk_box_pack_start(GTK_BOX(input),gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),FALSE,FALSE,0);
    s->completion_notice=general_switch(s,input,"完成时通知","应用不在前台时提醒；由系统通知设置控制。","completion-notice","settings.completion-notice");
    gtk_box_pack_start(GTK_BOX(input),gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),FALSE,FALSE,0);
    s->public_reasoning=general_switch(s,input,"显示公开推理摘要","仅显示服务商返回的可展示内容。","show-reasoning","settings.public-reasoning");
    s->ptc_only=general_switch(s,input,"项目仅使用 run_code","需要启用兼容引擎。项目文件工具由 run_code 调用。","project-ptc-only","settings.project-ptc-only");
    s->inbox_auto_turn=general_switch(s,input,"自动处理项目协作消息","发送后按顺序处理排队的协作回合，直到队列清空或运行停止。","project-inbox-auto-turn","settings.project-inbox-auto-turn");
    s->suggest_skill_drafts=general_switch(s,input,"建议私有 Skill 草稿","在使用过工具的已完成回合显示建议，点开后由你编辑。","suggest-skill-drafts","settings.suggest-skill-drafts");
    gtk_box_pack_start(GTK_BOX(imports),action("导入本地配置…",G_CALLBACK(import_file),s),FALSE,FALSE,0);
    GtkWidget *media=section(calls,"语音与视频",NULL);
    gtk_box_pack_start(GTK_BOX(media),label("TODO · 语音聊天与视频通话是尚未开发完成的试验性功能。"),FALSE,FALSE,0);
    s->notice=label("");gtk_widget_set_name(s->notice,"settings-status");gtk_label_set_line_wrap(GTK_LABEL(s->notice),FALSE);gtk_label_set_single_line_mode(GTK_LABEL(s->notice),TRUE);gtk_label_set_ellipsize(GTK_LABEL(s->notice),PANGO_ELLIPSIZE_END);gtk_widget_set_no_show_all(s->notice,TRUE);gtk_widget_hide(s->notice);gtk_box_pack_start(GTK_BOX(s->page),s->notice,FALSE,FALSE,0);
    s->retry_read=action("重新读取配置",G_CALLBACK(reload_saved),s);
    gtk_widget_set_no_show_all(s->retry_read,TRUE);
    gtk_widget_set_tooltip_text(s->retry_read,"仅重读已保存的配置。连接未变时继续原来的目录检查。");
    gtk_box_pack_start(GTK_BOX(s->page),s->retry_read,FALSE,FALSE,0);
    gtk_stack_set_visible_child_name(GTK_STACK(stack),"通用");
    copilot_settings_refresh(client);gtk_widget_show_all(s->page);return s->page;
}

gchar *copilot_settings_default_model(LinuxClient *c) { return copilot_pref_read(c,"default-model"); }

gchar *copilot_model_config(LinuxClient *c,gchar **credential) {return resolve_model(c,NULL,credential);}
gchar *copilot_model_config_for_id(LinuxClient *c,const gchar *id,gchar **credential) {return resolve_model(c,id?id:"",credential);}

/* 目录检查只读已解锁的凭据，不触发登录或钥匙串弹窗。 */
gchar *copilot_provider_credential(LinuxClient *c,Json *provider)
{
    const char *id=strfield(provider,"credentialID"),*auth=strfield(provider,"authentication");
    if(!*auth)auth="auto";
    if(!strcmp(auth,"none")||(!strcmp(auth,"auto")&&!*id&&!number(provider,"credentialRevision")))return g_strdup("");
    if(!*id)id=strfield(provider,"id");
    dc_linux_vault native=native_vault(c);
    dc_model_vault vault={&native,dc_linux_vault_load_unlocked,NULL};
    char *value=dc_account_model_credential_current(c->data_dir,auth,id,&vault,NULL);
    if(!value)return NULL;
    gchar *copy=*value?g_strdup(value):NULL;
    for(volatile char *p=value;*p;p++)*p=0;
    dc_free(value);
    return copy;
}

void copilot_settings_choose_model(LinuxClient *c,const char *id,const char *effort,gint64 revision)
{
    if(!c->window||c->closing||c->pending_identity||!id||!*id||!effort||!*effort)return;
    Settings *s=g_object_get_data(G_OBJECT(c->window),"dunlin-settings");
    if(!s||!editable(s))return;
    Json *base=request(c,operation("config.list"),NULL);
    Json *model=lookup(field(base,"models"),id);
    if(!model||number(base,"revision")!=revision||(field(model,"chatVisible")&&!json_object_get_boolean(field(model,"chatVisible")))){
        json_object_put(base);
        notify(s,"模型配置已变化，请重新选择。");
        return;
    }
    gboolean change=g_strcmp0(thinking_control(model),effort)!=0;
    gboolean chat=c->chat_id&&*c->chat_id;
    if(chat){
        /* 同一模型也可能改变共享的思考强度，必须在预览确认后一起提交。 */
        json_object_put(base);
        review_model(s,id,revision,change?effort:NULL,TRUE);
        return;
    }
    if(change){
        if(!set_thinking_control(model,effort)){
            json_object_put(base);
            notify(s,"该模型不支持所选思考强度。");
            return;
        }
        gchar *error=NULL;
        Json *saved=save_registry(s,base,&error);
        if(!saved){
            json_object_put(base);
            failed(s,"无法保存思考强度",error);
            return;
        }
        json_object_put(saved);
    }
    json_object_put(base);
    copilot_settings_refresh(c);
    if(gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->selected),id))default_model(NULL,s);
}
