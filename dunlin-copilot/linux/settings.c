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
typedef struct {
    LinuxClient *client;
    GtkWidget *page, *providers, *models, *selected, *theme, *text_size, *notice;
    GtkWidget *model_group,*model_inventory,*send_key,*completion_notice,*public_reasoning,*ptc_only;
    GtkWidget *inbox_auto_turn;
    GtkWidget *suggest_skill_drafts;
    GHashTable *batch_ids;
    gboolean syncing,had_providers;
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
static gboolean editable(Settings *s)
{
    if (!s->client->busy) return TRUE;
    notify(s,"当前任务仍在运行，请在回合结束后修改配置。");return FALSE;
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
    if (dc_context_budget(&caps,&range)!=DC_CONTEXT_VALID) return;
    Json *policy=json_object_new_object();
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
    if (!registry) return NULL;
    gchar *id=g_strdup(explicit_model?explicit_model:c->model_id);
    if (!explicit_model && c->chat_id && *c->chat_id) {
        Json *q=operation("chats.metadata");putstr(q,"id",c->chat_id);
        Json *meta=request(c,q,NULL);
        if (!meta) {g_free(id);json_object_put(registry);return NULL;}
        const gchar *bound=strfield(meta,"model");
        g_free(id);id=*bound?g_strdup(bound):NULL;
        json_object_put(meta);
    }
    if (!explicit_model && (!c->chat_id || !*c->chat_id) && (!id || !*id)) {g_free(id);id=copilot_pref_read(c,"default-model");}
    Json *models=field(registry,"models");
    Json *model=lookup(models,id);
    if (!model) {g_free(id);json_object_put(registry);return NULL;}
    Json *q=operation("config.model");putstr(q,"id",id);putint(q,"revision",number(registry,"revision"));
    Json *cfg=request(c,q,NULL);g_free(id);
    if (!cfg) {json_object_put(registry);return NULL;}
    gboolean needs=uses_secret(cfg);const char *credential_id=strfield(cfg,"desktop_credential_id");
    if (!*credential_id) credential_id=strfield(model,"id");
    char *key=NULL;int credential_error=0;
    if(needs)key=model_credential(c,strfield(cfg,"desktop_auth"),credential_id,&credential_error);
    if(needs&&!key){json_object_put(cfg);json_object_put(registry);return NULL;}
    runtime_budget(c,cfg,model);
    Json *selection=explicit_model?NULL:source_selection(c,c->chat_id);
    if(selection&&!field(cfg,"desktop_context")){
        json_object_put(selection);if(key)dc_free(key);json_object_put(cfg);json_object_put(registry);return NULL;
    }
    if(selection)json_object_object_add(field(cfg,"desktop_context"),"reinclude",selection);
    *credential=g_strdup(key?key:"");if(key)dc_free(key);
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
static GtkWidget *form(GtkWidget *dialog)
{
    GtkWidget *grid=gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid),10);gtk_grid_set_column_spacing(GTK_GRID(grid),12);
    gtk_container_set_border_width(GTK_CONTAINER(grid),16);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),grid,TRUE,TRUE,0);
    return grid;
}
static void form_row(GtkWidget *grid,int row,const char *title,GtkWidget *control)
{
    GtkWidget *l=label(title);gtk_widget_set_halign(l,GTK_ALIGN_START);gtk_grid_attach(GTK_GRID(grid),l,0,row,1,1);
    gtk_widget_set_hexpand(control,TRUE);gtk_grid_attach(GTK_GRID(grid),control,1,row,1,1);
}
static GtkWidget *editor(Settings *s,const char *title)
{
    GtkWidget *d=gtk_dialog_new_with_buttons(title,ui_window_owner(s->page,s->client->window),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
                                              "取消",GTK_RESPONSE_CANCEL,"保存",GTK_RESPONSE_ACCEPT,NULL);
    gtk_window_set_default_size(GTK_WINDOW(d),470,-1);return d;
}
static GtkWidget *entry(const char *text) {GtkWidget *e=gtk_entry_new();gtk_entry_set_text(GTK_ENTRY(e),text?text:"");return e;}
static const char *typed(GtkWidget *e) {return gtk_entry_get_text(GTK_ENTRY(e));}
static void item(GtkWidget *combo,const char *id,const char *title) {gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo),id,title);}
static const char *chosen(GtkWidget *combo) {const char *v=gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));return v?v:"";}
static Json *save_registry(Settings *s,Json *r,gchar **err)
{
    Json *q=operation("config.save");
    copy_field(q,"revision",r,"revision");copy_field(q,"providers",r,"providers");copy_field(q,"models",r,"models");
    return request(s->client,q,err);
}
static void link_provider(Json *m,Json *p)
{
    gboolean route=g_strcmp0(strfield(m,"endpoint"),strfield(p,"endpoint")) ||
                   g_strcmp0(strfield(m,"protocolName"),strfield(p,"protocolName"));
    if (route) {
        const char *limits[]={"contextLimit","contextSource","advertisedOutputLimit","contextBudget","deploymentLimit","outputLimit",
                              "reasoningSupported","thinkingToggleSupported","reasoningCapabilities","reasoningEffort","inputModalities","temperature","enableThinking","chatTemplate",NULL};
        for (size_t i=0;limits[i];i++) json_object_object_del(m,limits[i]);
    }
    const char *fields[]={"endpoint","protocolName","authentication","credentialID","credentialRevision",NULL};
    for (size_t i=0;fields[i];i++) copy_field(m,fields[i],p,fields[i]);
    json_object_object_del(m,"keyEnvironment");putstr(m,"providerID",strfield(p,"id"));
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
    GtkWidget *dialog,*name,*url,*protocol,*auth,*key,*feedback,*retry;
    char *file,*endpoint;
    gboolean existing,suggested_retry;
} OfmEditor;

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

static void provider_editor(Settings *s,const char *id)
{
    if (!editable(s)) return;
    gchar *err=NULL;Json *base=request(s->client,operation("config.list"),&err);
    if (!base) {failed(s,"无法读取服务商",err);return;}
    Json *old=id?lookup(field(base,"providers"),id):NULL;
    if (id&&!old) {json_object_put(base);notify(s,"服务商已发生变化，请刷新。");return;}
    GtkWidget *d=editor(s,old?"编辑服务商":"添加服务商"),*grid=form(d);
    GtkWidget *name=entry(strfield(old,"name")),*url=entry(old?strfield(old,"endpoint"):"http://127.0.0.1:8080/v1");
    GtkWidget *proto=gtk_combo_box_text_new(),*auth=gtk_combo_box_text_new(),*key=entry("");
    const char *pr[][2]={{"chat","Chat Completions"},{"responses","OpenAI Responses"},{"anthropic","Anthropic Messages"},{"gemini","Gemini"},{"ollama","Ollama"}};
    for (size_t i=0;i<G_N_ELEMENTS(pr);i++) item(proto,pr[i][0],pr[i][1]);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(proto),old?strfield(old,"protocolName"):"chat");
    item(auth,"none","无凭据");item(auth,"bearer","系统钥匙串中的 API 密钥");item(auth,"auto","按协议自动认证");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(auth),old&&*strfield(old,"authentication")?strfield(old,"authentication"):old?"auto":"none");
    gtk_entry_set_visibility(GTK_ENTRY(key),FALSE);gtk_entry_set_input_purpose(GTK_ENTRY(key),GTK_INPUT_PURPOSE_PASSWORD);
    gtk_entry_set_placeholder_text(GTK_ENTRY(key),old?"留空以保留当前凭据":"输入服务商 API 密钥");
    form_row(grid,0,"名称",name);form_row(grid,1,"连接地址",url);form_row(grid,2,"协议",proto);
    form_row(grid,3,"认证方式",auth);form_row(grid,4,"API 密钥",key);
    GtkWidget *retry=gtk_combo_box_text_new();
    atk_object_set_name(gtk_widget_get_accessible(retry),"模型请求重试");
    item(retry,"off","关闭");
    item(retry,"normal","有限重试");
    item(retry,"always","重试至回合期限");
    Json *saved_retry=field(old,"retryPolicy");
    gboolean configured_retry=json_object_is_type(saved_retry,json_type_object);
    const char *saved_retry_mode=configured_retry?strfield(saved_retry,"mode"):strfield(old,"retryPolicy");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(retry),*saved_retry_mode?saved_retry_mode:"off");
    form_row(grid,5,"模型重试",retry);
    GtkWidget *feedback=label("");gtk_grid_attach(GTK_GRID(grid),feedback,0,7,2,1);
    OfmEditor ofm={.settings=s,.dialog=d,.name=name,.url=url,.protocol=proto,.auth=auth,.key=key,
                   .feedback=feedback,.retry=retry,.existing=old!=NULL};
    GtkWidget *import=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    ui_button(import,"从 Our Free Model 导入…",G_CALLBACK(ofm_choose),&ofm);
    ui_button(import,"使用实际监听地址…",G_CALLBACK(ofm_address),&ofm);
    form_row(grid,6,"本地转发",import);
    gtk_widget_show_all(d);
    while (gtk_dialog_run(GTK_DIALOG(d))==GTK_RESPONSE_ACCEPT && editable(s)) {
        const char *token=typed(key),*mode=chosen(auth);
        const char *prior=strfield(old,"credentialID");
        if(dc_ofm_is_forward_key(token)&&
           (strcmp(mode,"bearer")||!dc_ofm_is_loopback_url(typed(url))||
            (ofm.endpoint&&strcmp(ofm.endpoint,typed(url))))){
            gtk_label_set_text(GTK_LABEL(feedback),"转发令牌只用于所导入的回环地址。请按实际监听地址重新导入。");
            continue;
        }
        if (!*typed(name)||!*typed(url)||(!strcmp(mode,"none")&&*token) ||
            (strlen(token)>16384 || strpbrk(token,"\r\n")) ||
            (!strcmp(mode,"bearer")&&!*token&&!*prior)) {
            gtk_label_set_text(GTK_LABEL(feedback),"请填写名称和地址，并为所选认证方式配置有效的密钥。");continue;
        }
        gboolean changed_route=old && (g_strcmp0(strfield(old,"endpoint"),typed(url))||g_strcmp0(strfield(old,"protocolName"),chosen(proto)));
        if (changed_route && *prior && !*token && strcmp(mode,"none")!=0) {
            gtk_label_set_text(GTK_LABEL(feedback),"连接地址或协议已更改，请为新连接重新输入密钥。");continue;
        }
        Json *draft=clone_row(base),*p=clone_row(old);
        gchar *fresh=g_uuid_string_random(),*new_key=NULL;
        putstr(p,"id",old?id:fresh);g_free(fresh);putstr(p,"name",typed(name));putstr(p,"endpoint",typed(url));putstr(p,"protocolName",chosen(proto));putstr(p,"authentication",mode);
        const char *retry_mode=chosen(retry);
        if (!strcmp(retry_mode,"off")) json_object_object_del(p,"retryPolicy");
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
        json_object_object_del(p,"keyEnvironment");
        if (*token) {
            GError *key_error=NULL;new_key=g_uuid_string_random();
            if (!secret_write(s->client,new_key,token,&key_error)) {
                gtk_label_set_text(GTK_LABEL(feedback),"无法写入系统钥匙串。请解锁当前登录会话的 Secret Service 后重试。");
                g_clear_error(&key_error);g_free(new_key);json_object_put(p);json_object_put(draft);continue;
            }
            putstr(p,"credentialID",new_key);putint(p,"credentialRevision",1+number(old,"credentialRevision"));
        } else if (!strcmp(mode,"none")) {
            json_object_object_del(p,"credentialID");json_object_object_del(p,"credentialRevision");
        }
        Json *models=field(draft,"models");
        for (gsize i=0;i<(gsize)json_object_array_length(models);i++) {
            Json *m=json_object_array_get_idx(models,i);
            if (g_strcmp0(strfield(m,"providerID"),strfield(p,"id"))==0) link_provider(m,p);
        }
        upsert(field(draft,"providers"),p);
        Json *saved=save_registry(s,draft,&err);json_object_put(draft);
        if (saved) {
            gboolean cleanup=TRUE;
            if (*prior && (new_key || !strcmp(mode,"none"))) {
                gboolean referenced=FALSE;
                const char *groups[]={"models","providers"};
                for (size_t k=0;k<G_N_ELEMENTS(groups);k++) {
                    Json *list=field(saved,groups[k]);
                    for (gsize i=0;i<(gsize)json_object_array_length(list);i++)
                        if (g_strcmp0(strfield(json_object_array_get_idx(list,i),"credentialID"),prior)==0) referenced=TRUE;
                }
                if (!referenced) cleanup=secret_remove(s->client,prior);
            }
            json_object_put(saved);g_free(new_key);
            notify(s,cleanup?"服务商已保存。":"配置已保存，旧凭据未能从系统钥匙串删除。");break;
        }
        gboolean cleanup=!new_key||secret_remove(s->client,new_key);g_free(new_key);
        gtk_label_set_text(GTK_LABEL(feedback),cleanup?(err?err:"保存失败，请重新打开设置。"):"保存失败，新凭据仍需从系统钥匙串清理。");
        g_clear_pointer(&err,g_free);
    }
    g_free(ofm.file);g_free(ofm.endpoint);
    gtk_entry_set_text(GTK_ENTRY(key),"");gtk_widget_destroy(d);json_object_put(base);copilot_settings_refresh(s->client);
}

typedef struct {
    GtkWidget *limit,*output,*budget,*precise,*caption;
    Json *old,*registry;
    GtkWidget *provider,*model,*choices;
    gboolean filling;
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
    dc_context_range r;dc_context_status st=dc_context_editor_budget(&c,0,0,&r);gtk_widget_set_sensitive(e->budget,st==DC_CONTEXT_VALID);gtk_widget_set_sensitive(e->precise,st==DC_CONTEXT_VALID);
    if (st!=DC_CONTEXT_VALID) {gtk_label_set_text(GTK_LABEL(e->caption),c.deployment_limit?"上下文上限不足以容纳输出和保留空间。":"上限未知。输入已确认的模型或部署限制后可选择预算。");return;}
    /* GtkRange requires distinct endpoints even when only one value is possible. */
    gtk_range_set_range(GTK_RANGE(e->budget),r.minimum,r.maximum>r.minimum?r.maximum:r.minimum+1);
    gtk_widget_set_sensitive(e->budget,r.maximum>r.minimum);
    gtk_range_set_value(GTK_RANGE(e->budget),r.recommended);
    gchar *t=g_strdup_printf("可选范围 %"G_GUINT64_FORMAT" – %"G_GUINT64_FORMAT"；建议 %"G_GUINT64_FORMAT"。",r.minimum,r.maximum,r.recommended);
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
    gtk_spin_button_set_range(GTK_SPIN_BUTTON(e->limit),0,original&&number(e->old,"contextLimit")>0?number(e->old,"contextLimit"):4194304);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(e->limit),original?MAX(number(e->old,"deploymentLimit"),0):0);
    gint64 output=65536;
    if(original && number(e->old,"outputLimit")>0)output=MIN(output,number(e->old,"outputLimit"));
    if(original && number(e->old,"advertisedOutputLimit")>0)output=MIN(output,number(e->old,"advertisedOutputLimit"));
    gtk_spin_button_set_range(GTK_SPIN_BUTTON(e->output),1,output);
    bounds_changed(NULL,e);
}
static void model_editor(Settings *s,const char *id)
{
    if (!editable(s)) return;
    gchar *err=NULL;Json *base=request(s->client,operation("config.list"),&err);
    if (!base) {failed(s,"无法读取模型",err);return;}
    Json *providers=field(base,"providers"),*old=id?lookup(field(base,"models"),id):NULL;
    if (!providers||!json_object_array_length(providers)) {json_object_put(base);notify(s,"请先添加一个服务商。");return;}
    GtkWidget *d=editor(s,old?"编辑模型":"添加模型"),*g=form(d),*provider=gtk_combo_box_text_new();
    GtkWidget *name=entry(strfield(old,"name")),*choices=gtk_combo_box_text_new_with_entry(),*model=gtk_bin_get_child(GTK_BIN(choices));
    gtk_entry_set_text(GTK_ENTRY(model),strfield(old,"model"));
    for (gsize i=0;i<(gsize)json_object_array_length(providers);i++) {Json *p=json_object_array_get_idx(providers,i);item(provider,strfield(p,"id"),strfield(p,"name"));}
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(provider),old?strfield(old,"providerID"):chosen(s->model_group))) gtk_combo_box_set_active(GTK_COMBO_BOX(provider),0);
    BudgetEditor e={.old=old,.registry=base,.provider=provider,.model=model,.choices=choices};e.output=gtk_spin_button_new_with_range(1,65536,1);e.limit=gtk_spin_button_new_with_range(0,4194304,1);
    GtkAdjustment *budget_adjustment=gtk_adjustment_new(0,0,1,1,100,0);
    e.budget=gtk_scale_new(GTK_ORIENTATION_HORIZONTAL,budget_adjustment);e.precise=gtk_spin_button_new(budget_adjustment,1,0);gtk_scale_set_digits(GTK_SCALE(e.budget),0);e.caption=label("");
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(e.output),old?MAX(1,number(old,"maxOutput")):4096);
    guint64 model_limit=(guint64)number(old,"contextLimit"),deployment=(guint64)number(old,"deploymentLimit");
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(e.limit),deployment?deployment:model_limit);
    form_row(g,0,"服务商",provider);form_row(g,1,"显示名称",name);form_row(g,2,"模型 ID",choices);
    form_row(g,3,"最大输出",e.output);form_row(g,4,"已确认的上下文上限",e.limit);GtkWidget *budget_box=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);gtk_box_pack_start(GTK_BOX(budget_box),e.budget,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(budget_box),e.precise,FALSE,FALSE,0);
    form_row(g,5,"上下文预算（tokens，可拖动或填写）",budget_box);
    gtk_grid_attach(GTK_GRID(g),e.caption,0,6,2,1);
    g_signal_connect(e.limit,"value-changed",G_CALLBACK(bounds_changed),&e);g_signal_connect(e.output,"value-changed",G_CALLBACK(bounds_changed),&e);
    g_signal_connect(model,"changed",G_CALLBACK(route_edited),&e);g_signal_connect(provider,"changed",G_CALLBACK(route_edited),&e);
    route_edited(NULL,&e);if (old&&number(old,"contextBudget")>0)gtk_range_set_value(GTK_RANGE(e.budget),number(old,"contextBudget"));
    GtkWidget *feedback=label("");gtk_grid_attach(GTK_GRID(g),feedback,0,7,2,1);gtk_widget_show_all(d);
    while (gtk_dialog_run(GTK_DIALOG(d))==GTK_RESPONSE_ACCEPT && editable(s)) {
        if (!*typed(name)||!*typed(model)) {gtk_label_set_text(GTK_LABEL(feedback),"请填写显示名称和服务端模型 ID。");continue;}
        Json *draft=clone_row(base),*m=clone_row(old),*p=lookup(providers,chosen(provider));
        gboolean changed_model=old&&g_strcmp0(typed(model),strfield(old,"model"))!=0;
        if (changed_model) {json_object_object_del(m,"contextLimit");json_object_object_del(m,"advertisedOutputLimit");json_object_object_del(m,"inputModalities");json_object_object_del(m,"reasoningCapabilities");json_object_object_del(m,"reasoningSupported");json_object_object_del(m,"thinkingToggleSupported");json_object_object_del(m,"reasoningEffort");}
        gchar *uuid=g_uuid_string_random();putstr(m,"id",old?id:uuid);g_free(uuid);
        link_provider(m,p);putstr(m,"name",typed(name));putstr(m,"model",typed(model));
        putint(m,"maxOutput",gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e.output)));
        gint limit=gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e.limit));
        if (limit>0 || number(m,"contextLimit")>0) {
            if(limit>0)putint(m,"deploymentLimit",limit);else json_object_object_del(m,"deploymentLimit");
            putint(m,"contextBudget",(gint64)gtk_range_get_value(GTK_RANGE(e.budget)));
            putstr(m,"contextSource","explicit-deployment");
        } else {json_object_object_del(m,"deploymentLimit");json_object_object_del(m,"contextBudget");}
        upsert(field(draft,"models"),m);
        Json *saved=save_registry(s,draft,&err);json_object_put(draft);
        if (saved) {json_object_put(saved);notify(s,"模型已保存。");break;}
        gtk_label_set_text(GTK_LABEL(feedback),err?err:"无法保存模型。");g_clear_pointer(&err,g_free);
    }
    gtk_widget_destroy(d);json_object_put(base);copilot_settings_refresh(s->client);
}
static void switch_model(GtkButton *unused,gpointer data)
{
    (void)unused;Settings *s=data;LinuxClient *c=s->client;
    if (!editable(s)) return;
    gchar *id=g_strdup(chosen(s->selected)),*chat=g_strdup(c->chat_id),*err=NULL;
    if (!*id) {notify(s,"请先配置并选择一个模型。");goto end;}
    if (!chat || !*chat) {notify(s,"请打开要切换的对话。新聊天的模型可通过“设为默认”选择。");goto end;}
    Json *registry=request(c,operation("config.list"),&err);
    if (!registry) {failed(s,"无法读取模型",err);goto end;}
    gint64 rev=number(registry,"revision");json_object_put(registry);
    const char *policy=NULL;
    for (;;) {
        Json *q=operation("chats.model.preview");putstr(q,"chat",chat);putstr(q,"target",id);putint(q,"revision",rev);if (policy) putstr(q,"imagePolicy",policy);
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
        GtkWidget *d=gtk_message_dialog_new(ui_window_owner(s->page,c->window),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
            can?GTK_MESSAGE_QUESTION:GTK_MESSAGE_WARNING,GTK_BUTTONS_NONE,"确认下一轮模型");
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),"%s",details);g_free(details);
        gtk_dialog_add_button(GTK_DIALOG(d),"取消",GTK_RESPONSE_CANCEL);
        if (json_object_get_boolean(field(plan,"canTextOnly")) && g_strcmp0(strfield(plan,"imagePolicy"),"textOnly"))
            gtk_dialog_add_button(GTK_DIALOG(d),"仅文字预览",2);
        if (can) gtk_dialog_add_button(GTK_DIALOG(d),"确认切换",GTK_RESPONSE_ACCEPT);
        int response=gtk_dialog_run(GTK_DIALOG(d));gtk_widget_destroy(d);
        if (response==2) {json_object_put(plan);policy="textOnly";continue;}
        if (can && response==GTK_RESPONSE_ACCEPT && editable(s) && !g_strcmp0(chat,c->chat_id)) {
            q=operation("chats.model.apply");
            copy_field(q,"chat",plan,"chat");copy_field(q,"target",plan,"targetID");copy_field(q,"revision",plan,"configRevision");
            const char *keys[]={"historyHash","currentID","currentImagePolicy","imagePolicy","pendingID",NULL};
            for (int i=0;keys[i];i++) copy_field(q,keys[i],plan,keys[i]);
            Json *applied=request(c,q,&err);
            if (applied) {g_free(c->model_id);c->model_id=g_strdup(id);json_object_put(applied);copilot_chat_refresh(c);notify(s,"已切换下一轮模型，原始对话与工具记录保留。");}
            else failed(s,"模型切换未完成，请重新预览",err);
        }
        json_object_put(plan);break;
    }
end: g_free(chat);g_free(id);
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
static void theme_changed(GtkComboBox *button,gpointer data)
{
    Settings *s=data;if(s->syncing)return;
    const char *val=gtk_combo_box_get_active_id(button);if(!val)return;
    if(!copilot_settings_apply_theme(s->client,val))notify(s,"主题已不可用或外观偏好未能写入。");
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
static void read_general(Settings *s){
 gboolean previous=s->syncing;s->syncing=TRUE;gchar *key=copilot_pref_read(s->client,"send-key");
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
 GtkWidget *row=general_row(body,title,detail),*toggle=gtk_switch_new();gtk_widget_set_valign(toggle,GTK_ALIGN_CENTER);gtk_widget_set_name(toggle,name);atk_object_set_name(gtk_widget_get_accessible(toggle),title);
 g_object_set_data(G_OBJECT(toggle),"preference",(gpointer)key);gtk_box_pack_end(GTK_BOX(row),toggle,FALSE,FALSE,0);g_signal_connect(toggle,"notify::active",G_CALLBACK(general_switch_changed),s);return toggle;
}
static void free_settings(gpointer data)
{
    Settings *s=data;
    if(s->palette){
        GdkScreen *screen=gdk_screen_get_default();if(screen)gtk_style_context_remove_provider_for_screen(screen,GTK_STYLE_PROVIDER(s->palette));
        g_object_unref(s->palette);
    }
    json_object_put(s->theme_rows);g_hash_table_destroy(s->batch_ids);g_free(s);
}
static GtkWidget *action(const char *title,GCallback cb,Settings *s)
{
    GtkWidget *b=gtk_button_new_with_label(title);
    g_signal_connect(b,"clicked",cb,s);return b;
}
static void add_provider(GtkButton *b,gpointer data){(void)b;provider_editor(data,NULL);}
static void add_model(GtkButton *b,gpointer data){(void)b;model_editor(data,NULL);}
static void edit_provider(GtkButton *b,gpointer data){
 Settings *s=data;const char *id=g_object_get_data(G_OBJECT(b),"row-id");
 Json *registry=request(s->client,operation("config.list"),NULL);Json *provider=lookup(field(registry,"providers"),id);
 if(dc_plan_account_mode(strfield(provider,"authentication"))){gboolean kimi=!strcmp(strfield(provider,"authentication"),"kimi-account");json_object_put(registry);if(kimi)copilot_kimi_open(b,s->client);else copilot_chatgpt_open(b,s->client);return;}
 gboolean account=!strcmp(strfield(provider,"authentication"),"deepseek-account");json_object_put(registry);
 if(account)copilot_deepseek_open(b,s->client);else provider_editor(s,id);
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
static void batch_toggled(GtkToggleButton *button,Settings *s){
 const char *id=g_object_get_data(G_OBJECT(button),"model-id");
 if(gtk_toggle_button_get_active(button))g_hash_table_add(s->batch_ids,g_strdup(id));else g_hash_table_remove(s->batch_ids,id);
}
static void group_changed(GtkComboBox *combo,Settings *s){(void)combo;if(s->syncing)return;g_hash_table_remove_all(s->batch_ids);copilot_settings_refresh(s->client);}
static void group_catalog(GtkButton *button,Settings *s){(void)button;const char *id=chosen(s->model_group);if(id&&*id&&strcmp(id,"legacy"))copilot_provider_models_open_from(s->client,id,s->page);else notify(s,"Select a provider first.");}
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
 if(!change_output&&!change_budget&&!change_effort){gtk_label_set_text(GTK_LABEL(e->feedback),"Choose at least one parameter.");return;}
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
   if(dc_context_editor_budget(&cap,1,number(m,"contextBudget"),&range)!=DC_CONTEXT_VALID||range.selected!=(guint64)number(m,"contextBudget"))valid=FALSE;
  }
 }
 if(!valid||changed!=g_hash_table_size(e->ids)){json_object_put(draft);gtk_label_set_text(GTK_LABEL(e->feedback),"A selected model has an unknown limit or incompatible budget. No models saved.");return;}
 gchar *error=NULL;Json *saved=save_registry(s,draft,&error);json_object_put(draft);
 if(!saved){gtk_label_set_text(GTK_LABEL(e->feedback),error?error:"Unsupported parameters; no models saved.");g_free(error);return;}
 json_object_put(saved);copilot_settings_refresh(s->client);notify(s,"Selected model parameters saved atomically.");gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void batch_parameters(GtkButton *button,Settings *s){
 (void)button;if(!editable(s))return;const char *group=chosen(s->model_group);
 if(!group||!*group||!strcmp(group,"legacy")||!g_hash_table_size(s->batch_ids)){notify(s,"Select models under one provider first.");return;}
 gchar *error=NULL;Json *base=request(s->client,operation("config.list"),&error);
 if(!base){failed(s,"Cannot read models",error);return;}
 BatchEditor *e=g_new0(BatchEditor,1);e->settings=s;e->base=base;e->group=g_strdup(group);e->ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
 GHashTableIter ids;gpointer id;g_hash_table_iter_init(&ids,s->batch_ids);while(g_hash_table_iter_next(&ids,&id,NULL))g_hash_table_add(e->ids,g_strdup(id));
 GtkWidget *dialog=editor(s,"\u6279\u91cf\u8bbe\u7f6e\u6a21\u578b\u53c2\u6570"),*grid=form(dialog);
 e->output_on=gtk_check_button_new_with_label("\u4fee\u6539\u6700\u5927\u8f93\u51fa");
 e->budget_on=gtk_check_button_new_with_label("\u4fee\u6539\u4e0a\u4e0b\u6587\u9884\u7b97");
 e->effort_on=gtk_check_button_new_with_label("\u4fee\u6539\u601d\u8003\u5f3a\u5ea6");
 e->output=gtk_spin_button_new_with_range(1,65536,1);e->budget=gtk_spin_button_new_with_range(1,4194304,1);e->effort=gtk_combo_box_text_new();e->feedback=label("");
 atk_object_set_name(gtk_widget_get_accessible(e->output),"\u6279\u91cf\u6700\u5927\u8f93\u51fa");
 atk_object_set_name(gtk_widget_get_accessible(e->budget),"\u6279\u91cf\u4e0a\u4e0b\u6587\u9884\u7b97");
 atk_object_set_name(gtk_widget_get_accessible(e->effort),"\u6279\u91cf\u601d\u8003\u5f3a\u5ea6");
 gtk_spin_button_set_value(GTK_SPIN_BUTTON(e->output),4096);gtk_spin_button_set_value(GTK_SPIN_BUTTON(e->budget),32768);
 const char *efforts[]={"default","none","low","medium","high","xhigh","max","minimal","ultra","thinking-on","thinking-off"};for(size_t i=0;i<11;i++)item(e->effort,efforts[i],efforts[i]);gtk_combo_box_set_active(GTK_COMBO_BOX(e->effort),0);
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

static void refresh_list(Settings *s,GtkWidget *box,Json *list,gboolean models)
{
    clear_rows(box);
    if (!list || !json_object_array_length(list)) {
        gtk_box_pack_start(GTK_BOX(box),label(models?"尚未配置模型。":"尚未配置服务商。"),FALSE,FALSE,0);
    } else for (gsize i=0;i<(gsize)json_object_array_length(list);i++) {
        Json *row=json_object_array_get_idx(list,i);const char *id=strfield(row,"id");
        if(models){
            if(!field(row,"chatVisible")||json_object_get_boolean(field(row,"chatVisible")))item(s->selected,id,strfield(row,"name"));
            const char *group=chosen(s->model_group),*provider=strfield(row,"providerID");
            if(group&&*group&&((!strcmp(group,"legacy")&&*provider)||(strcmp(group,"legacy")&&strcmp(group,provider))))continue;
        }
        GtkWidget *line=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
        if(models){GtkWidget *check=gtk_check_button_new();gchar *choice_name=g_strconcat("Batch select ",strfield(row,"name"),NULL);atk_object_set_name(gtk_widget_get_accessible(check),choice_name);g_free(choice_name);gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check),g_hash_table_contains(s->batch_ids,id));g_object_set_data_full(G_OBJECT(check),"model-id",g_strdup(id),g_free);g_signal_connect(check,"toggled",G_CALLBACK(batch_toggled),s);gtk_box_pack_start(GTK_BOX(line),check,FALSE,FALSE,0);}
        gchar *desc=models?g_strdup_printf("%s · %s",strfield(row,"model"),strfield(row,"protocolName")):g_strdup(strfield(row,"endpoint"));
        GtkWidget *inner=gtk_box_new(GTK_ORIENTATION_VERTICAL,2);
        gtk_box_pack_start(GTK_BOX(inner),label(strfield(row,"name")),FALSE,FALSE,0);
        gtk_box_pack_start(GTK_BOX(inner),label(desc),FALSE,FALSE,0);g_free(desc);
        gtk_box_pack_start(GTK_BOX(line),inner,TRUE,TRUE,0);
        GtkWidget *edit=action("编辑",models?G_CALLBACK(edit_model):G_CALLBACK(edit_provider),s);
        g_object_set_data_full(G_OBJECT(edit),"row-id",g_strdup(id),g_free);
        if(!models){
            GtkWidget *remove=action("删除服务商…",G_CALLBACK(remove_provider),s);
            g_object_set_data_full(G_OBJECT(remove),"row-id",g_strdup(id),g_free);
            gtk_box_pack_end(GTK_BOX(line),remove,FALSE,FALSE,0);
            add_provider_usage(s,line,inner,row);
        }
        gtk_box_pack_end(GTK_BOX(line),edit,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(box),line,FALSE,FALSE,0);


    }
    gtk_widget_show_all(box);
}
void copilot_settings_refresh(LinuxClient *c)
{
    Settings *s=g_object_get_data(G_OBJECT(c->window),"dunlin-settings");
    if (!s) return;
    read_text_size(s);
    read_general(s);
    if(c->busy)return;
    gchar *err=NULL;Json *registry=request(c,operation("config.list"),&err);
    if (!registry){failed(s,"本地设置不可用",err);return;}
    s->syncing=TRUE;gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(s->selected));
    gchar *group=g_strdup(chosen(s->model_group));gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(s->model_group));item(s->model_group,"","请选择服务商");item(s->model_group,"legacy","独立连接");
    Json *providers=field(registry,"providers");for(size_t i=0;i<json_object_array_length(providers);i++){Json *p=json_object_array_get_idx(providers,i);item(s->model_group,strfield(p,"id"),strfield(p,"name"));}
    if(!gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->model_group),group))gtk_combo_box_set_active(GTK_COMBO_BOX(s->model_group),0);
    if(!s->had_providers&&json_object_array_length(providers)){gtk_combo_box_set_active(GTK_COMBO_BOX(s->model_group),2);}
    s->had_providers=json_object_array_length(providers)>0;
    GtkWidget *model_actions=g_object_get_data(G_OBJECT(s->page),"models.actions");if(model_actions)gtk_widget_set_sensitive(model_actions,lookup(providers,chosen(s->model_group))!=NULL);
    g_free(group);
    refresh_list(s,s->providers,field(registry,"providers"),FALSE);
    ui_clear(s->model_inventory);gtk_box_pack_start(GTK_BOX(s->model_inventory),copilot_provider_models_view(c,chosen(s->model_group),s->batch_ids,G_CALLBACK(edit_model),s),FALSE,FALSE,0);gtk_widget_show_all(s->model_inventory);
    refresh_list(s,s->models,field(registry,"models"),TRUE);
    GtkWidget *legacy=g_object_get_data(G_OBJECT(s->page),"models.legacy");if(legacy){gtk_widget_set_no_show_all(legacy,TRUE);gtk_widget_set_visible(legacy,!strcmp(chosen(s->model_group),"legacy"));}
    gchar *def=copilot_pref_read(c,"default-model");
    Json *default_row=lookup(field(registry,"models"),def);
    if (!default_row || (field(default_row,"chatVisible")&&!json_object_get_boolean(field(default_row,"chatVisible")))) {
        g_free(def);def=g_strdup("");Json *models=field(registry,"models");
        for(gsize i=0;i<(gsize)json_object_array_length(models);i++){Json *m=json_object_array_get_idx(models,i);if(!field(m,"chatVisible")||json_object_get_boolean(field(m,"chatVisible"))){g_free(def);def=g_strdup(strfield(m,"id"));break;}}
        copilot_pref_save(c,"default-model",def);
        if(!c->chat_id||!*c->chat_id){g_free(c->model_id);c->model_id=g_strdup(def);}
    }
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->selected),c->model_id?c->model_id:"") && (!c->chat_id || !*c->chat_id) && def)
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->selected),def);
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
 if(!c->busy)copilot_settings_refresh(c);
 if(gtk_stack_get_child_by_name(stack,section))gtk_stack_set_visible_child_name(stack,section);
}
GtkWidget *copilot_settings_new(LinuxClient *client)
{
    Settings *s=g_new0(Settings,1);s->client=client;s->batch_ids=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
    s->page=gtk_box_new(GTK_ORIENTATION_VERTICAL,0);GtkWidget *stack=gtk_stack_new();gtk_stack_set_homogeneous(GTK_STACK(stack),FALSE);gtk_box_pack_start(GTK_BOX(s->page),stack,TRUE,TRUE,0);g_object_set_data(G_OBJECT(s->page),"presentation.settings.stack",stack);
    g_object_set_data_full(G_OBJECT(client->window),"dunlin-settings",s,free_settings);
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
    s->providers=section(providers,"服务商",action("添加服务商",G_CALLBACK(add_provider),s));
    GtkWidget *group_row=section(models,"服务商 → 模型 → 参数",NULL);s->model_group=gtk_combo_box_text_new();atk_object_set_name(gtk_widget_get_accessible(s->model_group),"Configuration provider");gtk_box_pack_start(GTK_BOX(group_row),s->model_group,FALSE,FALSE,0);
    s->model_inventory=gtk_box_new(GTK_ORIENTATION_VERTICAL,10);gtk_box_pack_start(GTK_BOX(group_row),s->model_inventory,FALSE,FALSE,0);
    GtkWidget *model_actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);g_object_set_data(G_OBJECT(s->page),"models.actions",model_actions);gtk_box_pack_start(GTK_BOX(group_row),model_actions,FALSE,FALSE,0);ui_button(model_actions,"批量设置已勾选模型…",G_CALLBACK(batch_parameters),s);ui_button(model_actions,"在此服务商下手动添加模型…",G_CALLBACK(add_model),s);
    
    g_signal_connect(s->model_group,"changed",G_CALLBACK(group_changed),s);
    GtkWidget *parameters=gtk_expander_new("独立连接模型");g_object_set_data(G_OBJECT(s->page),"models.legacy",parameters);gtk_box_pack_start(GTK_BOX(models),parameters,FALSE,FALSE,0);GtkWidget *parameter_body=gtk_box_new(GTK_ORIENTATION_VERTICAL,10);gtk_container_add(GTK_CONTAINER(parameters),parameter_body);
    s->models=section(parameter_body,"模型参数",action("在此服务商下添加模型",G_CALLBACK(add_model),s));
    GtkWidget *parameter_actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);gtk_box_pack_start(GTK_BOX(parameter_body),parameter_actions,FALSE,FALSE,0);ui_button(parameter_actions,"加载并勾选模型…",G_CALLBACK(group_catalog),s);
    GtkWidget *row=section(models,"新聊天默认模型",NULL),*line=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    s->selected=gtk_combo_box_text_new();gtk_box_pack_start(GTK_BOX(line),s->selected,TRUE,TRUE,0);
    gtk_box_pack_start(GTK_BOX(line),action("切换当前聊天模型",G_CALLBACK(switch_model),s),FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(line),action("设为默认",G_CALLBACK(default_model),s),FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(row),line,FALSE,FALSE,0);
    row=section(general,"外观与显示",NULL);s->theme=gtk_combo_box_text_new();
    item(s->theme,"system","跟随系统");item(s->theme,"light","科技白");item(s->theme,"dark","科技黑");
    g_signal_connect(s->theme,"changed",G_CALLBACK(theme_changed),s);line=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);
    gtk_box_pack_start(GTK_BOX(line),label("外观"),TRUE,TRUE,0);gtk_box_pack_end(GTK_BOX(line),s->theme,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(row),line,FALSE,FALSE,0);
    line=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);s->text_size=gtk_combo_box_text_new();
    item(s->text_size,"small","较小");item(s->text_size,"standard","标准");item(s->text_size,"large","较大");
    atk_object_set_name(gtk_widget_get_accessible(s->text_size),"文字大小");
    gtk_box_pack_start(GTK_BOX(line),label("文字大小"),TRUE,TRUE,0);gtk_box_pack_end(GTK_BOX(line),s->text_size,FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(row),line,FALSE,FALSE,0);g_signal_connect(s->text_size,"changed",G_CALLBACK(text_size_changed),s);
    GtkWidget *language=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);gtk_box_pack_start(GTK_BOX(language),label("语言"),TRUE,TRUE,0);gtk_box_pack_end(GTK_BOX(language),label("简体中文"),FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(row),language,FALSE,FALSE,0);
    g_object_set_data(G_OBJECT(s->page),"presentation.appearance.controls",row);g_object_set_data(G_OBJECT(s->page),"presentation.general.body",general);g_object_set_data(G_OBJECT(s->page),"presentation.appearance.body",appearance);
    GtkWidget *input=section(general,"输入与通知",NULL),*send_row=general_row(input,"发送消息","Shift + Return 换行；输入法候选确认不会发送。");
    s->send_key=gtk_combo_box_text_new();item(s->send_key,"return","Return 发送");item(s->send_key,"control-return","Ctrl + Return 发送");gtk_widget_set_name(s->send_key,"settings.send-key");atk_object_set_name(gtk_widget_get_accessible(s->send_key),"发送消息");gtk_widget_set_valign(s->send_key,GTK_ALIGN_CENTER);gtk_box_pack_end(GTK_BOX(send_row),s->send_key,FALSE,FALSE,0);g_signal_connect(s->send_key,"changed",G_CALLBACK(send_key_changed),s);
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
    gtk_stack_set_visible_child_name(GTK_STACK(stack),"通用");
    copilot_settings_refresh(client);gtk_widget_show_all(s->page);return s->page;
}

gchar *copilot_settings_default_model(LinuxClient *c) { return copilot_pref_read(c,"default-model"); }

gchar *copilot_model_config(LinuxClient *c,gchar **credential) {return resolve_model(c,NULL,credential);}
gchar *copilot_model_config_for_id(LinuxClient *c,const gchar *id,gchar **credential) {return resolve_model(c,id?id:"",credential);}

/* Resolves only an already configured provider in its captured native identity. */
gchar *copilot_provider_credential(LinuxClient *c,Json *provider){
 const char *id=strfield(provider,"credentialID");if(!*id)id=strfield(provider,"id");int error=0;char *value=model_credential(c,strfield(provider,"authentication"),id,&error);if(!value)return NULL;gchar *copy=g_strdup(value);dc_free(value);return copy;
}

typedef struct {LinuxClient *c;char *id;} Choose;
static gboolean choose_later(gpointer raw){Choose *q=raw;Settings *s=g_object_get_data(G_OBJECT(q->c->window),"dunlin-settings");if(s&&!q->c->closing&&!q->c->busy&&gtk_combo_box_set_active_id(GTK_COMBO_BOX(s->selected),q->id)){if(q->c->chat_id&&*q->c->chat_id)switch_model(NULL,s);else default_model(NULL,s);}g_free(q->id);g_free(q);return G_SOURCE_REMOVE;}
void copilot_settings_choose_model(LinuxClient *c,const char *id,const char *effort){
 Settings *s=g_object_get_data(G_OBJECT(c->window),"dunlin-settings");if(!s||!editable(s))return;
 Json *base=request(c,operation("config.list"),NULL),*model=lookup(field(base,"models"),id);if(!model||(field(model,"chatVisible")&&!json_object_get_boolean(field(model,"chatVisible")))){json_object_put(base);return;}
 const char *current=thinking_control(model);if(g_strcmp0(current,effort)){
  Json *draft=clone_row(base),*m=lookup(field(draft,"models"),id);if(!set_thinking_control(m,effort)){json_object_put(draft);json_object_put(base);return;}
  Json *saved=save_registry(s,draft,NULL);json_object_put(draft);if(!saved){json_object_put(base);return;}json_object_put(saved);
 }
 json_object_put(base);copilot_settings_refresh(c);Choose *job=g_new0(Choose,1);job->c=c;job->id=g_strdup(id);g_idle_add(choose_later,job);
}
