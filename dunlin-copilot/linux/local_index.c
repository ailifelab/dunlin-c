#include "local_index.h"
#include "native_vault_optional.h"
#include "ui.h"
#include "dunlin/local_index_host.h"
#include "dunlin/knowledge.h"
#include "dunlin/desktop_schedule.h"
#include <stdlib.h>
#include <string.h>

#define SETTINGS_REQUEST "{\"op\":\"local.settings\"}"
#define VAULT_NAMESPACE "org.dunlin.Copilot.LocalEmbedding"

enum { AUTH_ERROR=1, EMBEDDING_ERROR, QUOTA_ERROR, STORE_ERROR };

typedef struct {
    LinuxClient *client;
    const char *settings;
    gboolean contended;
} IndexWork;

static int index_cancelled(void *raw)
{
    IndexWork *work=raw;
    return g_cancellable_is_cancelled(work->client->index_cancel);
}

static char *store_call(IndexWork *work, int vector, const char *wire)
{
    LinuxClient *c=work->client;
    if(index_cancelled(work))return NULL;
    if(!g_mutex_trylock(&c->lock)){
        work->contended=TRUE;
        return NULL;
    }
    char *reply=NULL;
    if(!index_cancelled(work))
        reply=vector?dc_knowledge_vector_call(c->store,wire):dc_knowledge_call(c->store,wire);
    g_mutex_unlock(&c->lock);
    return reply;
}

static char *index_request(void *raw, int vector, const char *wire)
{
    IndexWork *work=raw;
    if(vector&&!strcmp(wire,SETTINGS_REQUEST))
        return !index_cancelled(work)?strdup(work->settings):NULL;
    return store_call(work,vector,wire);
}

static void index_release(void *raw, char *reply)
{
    (void)raw;
    dc_free(reply);
}

void copilot_local_index_tick(LinuxClient *c)
{
    if(!g_atomic_int_compare_and_exchange(&c->local_index_wake,1,0)&&
       g_get_monotonic_time()<c->local_index_retry_at)return;
    IndexWork work={.client=c};
    char *snapshot=store_call(&work,1,SETTINGS_REQUEST);
    if(!snapshot)return;
    work.settings=snapshot;
    UiJson *reply=json_tokener_parse(snapshot),*settings=ui_get(reply,"data");
    gboolean enabled=json_object_get_boolean(ui_get(reply,"ok"))&&
                     json_object_get_boolean(ui_get(settings,"enabled"));
    const char *model=ui_text(settings,"model");
    c->local_index_retry_at=0;
    if(enabled&&*model){
        dc_linux_vault vault={VAULT_NAMESPACE,c->data_dir,0};
        char *bearer=NULL;
        gboolean protected=json_object_get_boolean(ui_get(settings,"requiresBearer"));
        gboolean loaded=!protected||
            dc_linux_vault_load_optional_unlocked(&vault,model,&bearer,c->index_cancel);
        dc_embed_result transport=DC_EMBED_OK;
        const dc_index_callbacks callbacks={index_request,index_release,NULL,index_cancelled};
        dc_index_tick_result tick=loaded?dc_local_index_tick(&callbacks,&work,bearer,&transport):DC_INDEX_EMBED_FAILED;
        dc_free(bearer);
        if(!index_cancelled(&work)&&!work.contended){
            int error=0;
            if(tick==DC_INDEX_EMBED_FAILED)
                error=!loaded||transport==DC_EMBED_AUTH?AUTH_ERROR:EMBEDDING_ERROR;
            else if(tick==DC_INDEX_QUOTA)error=QUOTA_ERROR;
            else if(tick==DC_INDEX_STORE_FAILED||tick==DC_INDEX_INVALID)error=STORE_ERROR;
            g_atomic_int_set(&c->local_index_error,error);
            if(error)c->local_index_retry_at=g_get_monotonic_time()+30*G_TIME_SPAN_SECOND;
        }
    }
    json_object_put(reply);
    dc_free(snapshot);
}

typedef struct {
    LinuxClient *client;
    dc_store *store;
    GCancellable *cancel;
    char *directory,*request,*bearer;
    void (*ready)(UiJson *,gpointer);
    gpointer context;
    GDestroyNotify release;
    const dc_hooks *turn;
} QueryWork;

static int query_cancelled(void *raw)
{
    QueryWork *work=raw;
    return (work->cancel&&g_cancellable_is_cancelled(work->cancel))||
        (work->turn&&work->turn->cancelled&&work->turn->cancelled(work->turn->user));
}

static char *query_request(void *raw,int vector,const char *wire)
{
    QueryWork *work=raw;
    GMutex *lock=&work->client->lock;
    const gint64 deadline=g_get_monotonic_time()+250*G_TIME_SPAN_MILLISECOND;
    while(!g_mutex_trylock(lock)){
        if(query_cancelled(work)||g_get_monotonic_time()>=deadline)return NULL;
        g_usleep(5000);
    }
    char *reply=NULL;
    if(!query_cancelled(work))
        reply=vector?dc_knowledge_vector_call(work->store,wire):dc_knowledge_call(work->store,wire);
    g_mutex_unlock(lock);
    return reply;
}

static int query_credential(void *raw,const char *model,const char **token)
{
    QueryWork *work=raw;
    if(query_cancelled(work))return 0;
    dc_linux_vault vault={VAULT_NAMESPACE,work->directory,0};
    gboolean loaded=dc_linux_vault_load_optional_unlocked(&vault,model,&work->bearer,work->cancel);
    *token=loaded?work->bearer:NULL;
    return !query_cancelled(work);
}

char *copilot_local_prepare_turn(LinuxClient *client,const char *chat,const char *input,const dc_hooks *hooks)
{
    QueryWork work={.client=client,.store=client->store,.directory=client->data_dir,.turn=hooks};
    const dc_index_callbacks callbacks={query_request,index_release,NULL,query_cancelled};
    char *prepared=dc_local_index_prepare_agent(&callbacks,&work,chat,input,query_credential);
    dc_free(work.bearer);
    return prepared;
}

static int background_credential(void *raw,const char *model,char **token)
{
    return dc_linux_vault_load_optional_unlocked(raw,model,token,NULL);
}

char *copilot_local_run_native(LinuxClient *client,const char *chat,const char *settings,const char *input,
                              const dc_hooks *hooks,const char *secret,int *committed)
{
    dc_linux_vault native={VAULT_NAMESPACE,client->data_dir,0};
    const dc_model_vault vault={&native,background_credential,NULL};
    return dc_run_native_message_with_knowledge(client->store,chat,settings,input,hooks,secret,committed,&vault);
}

char *copilot_local_run_message(LinuxClient *client,const char *chat,const char *settings,const char *input,
                               const dc_hooks *hooks,const char *secret,const char *draft,int *committed,
                               const dc_model_vault *model_vault,const char *knowledge)
{
    dc_linux_vault native={VAULT_NAMESPACE,client->data_dir,0};
    const dc_model_vault embedding_vault={&native,background_credential,NULL};
    return dc_run_message_with_inbox_knowledge(client->store,chat,settings,input,hooks,secret,draft,
        committed,model_vault,knowledge,&embedding_vault);
}

char *copilot_local_goal(LinuxClient *client,const char *chat,const char *settings,
                         const char *goal,int64_t revision,const dc_hooks *hooks,const char *secret)
{
    dc_linux_vault native={VAULT_NAMESPACE,client->data_dir,0};
    const dc_model_vault vault={&native,background_credential,NULL};
    return dc_goal_continue_with_knowledge(client->store,chat,settings,goal,revision,hooks,secret,&vault);
}

char *copilot_local_schedule(LinuxClient *client,const char *chat,const char *settings,
                            int64_t now,const dc_hooks *hooks,const char *secret)
{
    dc_linux_vault native={VAULT_NAMESPACE,client->data_dir,0};
    const dc_model_vault vault={&native,background_credential,NULL};
    return dc_schedule_tick_with_knowledge(client->store,chat,settings,now,hooks,secret,&vault);
}

char *copilot_local_execute_agent(LinuxClient *client,dc_store *store,const char *job,const char *settings,
                                 const char *secret,const dc_hooks *hooks,const dc_model_vault *model_vault)
{
    dc_linux_vault native={VAULT_NAMESPACE,client->data_dir,0};
    const dc_model_vault embedding_vault={&native,background_credential,NULL};
    return dc_agent_execute_with_knowledge(store,job,settings,secret,hooks,model_vault,&embedding_vault);
}

static void query_work_free(gpointer raw)
{
    QueryWork *work=raw;
    work->release(work->context);
    g_free(work->request);
    g_free(work->directory);
    dc_free(work->bearer);
    g_free(work);
}

static void query_thread(GTask *task,gpointer source,gpointer raw,GCancellable *cancel)
{
    (void)source;
    QueryWork *work=raw;
    work->cancel=cancel;
    const dc_index_callbacks callbacks={query_request,index_release,NULL,query_cancelled};
    g_task_return_pointer(task,dc_local_index_query(&callbacks,work,work->request,query_credential),dc_free);
}

static void query_finished(GObject *source,GAsyncResult *result,gpointer unused)
{
    (void)source;(void)unused;
    GTask *task=G_TASK(result);
    QueryWork *work=g_task_get_task_data(task);
    LinuxClient *c=work->client;
    c->query_workers--;
    if(c->query_cancel==g_task_get_cancellable(task))g_clear_object(&c->query_cancel);
    char *raw=g_task_propagate_pointer(task,NULL);
    if(!c->closing&&!c->pending_identity&&c->store==work->store){
        UiJson *reply=raw?json_tokener_parse(raw):NULL;
        work->ready(json_object_get_boolean(ui_get(reply,"ok"))?ui_get(reply,"data"):NULL,work->context);
        json_object_put(reply);
    }
    dc_free(raw);
}

void copilot_local_query_cancel(LinuxClient *c)
{
    if(c->query_cancel)g_cancellable_cancel(c->query_cancel);
}

GCancellable *copilot_local_query(LinuxClient *c,const char *page,
                                 void (*ready)(UiJson *,gpointer),gpointer context,GDestroyNotify release)
{
    copilot_local_query_cancel(c);
    if(c->busy||c->closing||c->pending_identity){
        ready(NULL,context);
        release(context);
        return NULL;
    }
    QueryWork *work=g_new0(QueryWork,1);
    *work=(QueryWork){.client=c,.store=c->store,.directory=g_strdup(c->data_dir),.request=g_strdup(page),
                     .ready=ready,.context=context,.release=release};
    g_clear_object(&c->query_cancel);
    c->query_cancel=g_cancellable_new();
    c->query_workers++;
    GTask *task=g_task_new(NULL,c->query_cancel,query_finished,NULL);
    g_task_set_task_data(task,work,query_work_free);
    g_task_run_in_thread(task,query_thread);
    g_object_unref(task);
    return g_object_ref(c->query_cancel);
}

static UiJson *vector_request(LinuxClient *c,const char *wire)
{
    char *raw=NULL;
    if(!c->busy&&!c->pending_identity&&!c->closing&&g_mutex_trylock(&c->lock)){
        raw=dc_knowledge_vector_call(c->store,wire);
        g_mutex_unlock(&c->lock);
    }
    UiJson *reply=raw?json_tokener_parse(raw):NULL;
    dc_free(raw);
    return reply;
}

static UiJson *vector_data(LinuxClient *c,const char *wire)
{
    UiJson *reply=vector_request(c,wire);
    UiJson *data=json_object_get_boolean(ui_get(reply,"ok"))?json_object_get(ui_get(reply,"data")):NULL;
    if(!data)copilot_status(c,reply?ui_text(reply,"error"):"索引暂时忙，请重试。");
    json_object_put(reply);
    return data;
}

static GtkWidget *entry(GtkWidget *box,const char *name,const char *value,int limit,gboolean secret)
{
    GtkWidget *field=gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(field),name);
    atk_object_set_name(gtk_widget_get_accessible(field),name);
    gtk_entry_set_max_length(GTK_ENTRY(field),limit);
    gtk_entry_set_visibility(GTK_ENTRY(field),!secret);
    gtk_entry_set_text(GTK_ENTRY(field),value);
    gtk_box_pack_start(GTK_BOX(box),field,FALSE,FALSE,0);
    return field;
}

static gint64 number(GtkWidget *field,gint64 max)
{
    const char *text=gtk_entry_get_text(GTK_ENTRY(field));
    if(!*text||strspn(text,"0123456789")!=strlen(text))return 0;
    gint64 value=g_ascii_strtoll(text,NULL,10);
    return value<=max?value:0;
}

static void invalidate(LinuxClient *c)
{
    g_cancellable_cancel(c->index_cancel);
    copilot_local_query_cancel(c);
    g_atomic_int_set(&c->local_index_error,0);
    g_atomic_int_set(&c->local_index_wake,1);
}

enum { APPLY=1, DISABLE, PAUSE, STORE_TOKEN, REMOVE_TOKEN };

typedef struct {
    LinuxClient *client;
    gchar *identity, *model;
    gboolean paused;
    GtkWidget *name, *revision, *port, *size, *ipv6, *requires, *token;
} IndexPanel;

static void index_panel_free(gpointer raw)
{
    IndexPanel *panel=raw;
    g_free(panel->identity);
    g_free(panel->model);
    g_free(panel);
}

static void index_panel_response(GtkDialog *dialog,int response,gpointer raw)
{
    IndexPanel *panel=raw;
    LinuxClient *c=panel->client;
    if(response>0&&!c->busy&&!c->closing&&!c->pending_identity&&!g_strcmp0(panel->identity,c->identity_id)){
        UiJson *request=NULL,*changed=NULL;
        if(response==APPLY){
            gint64 p=number(panel->port,65535),dimensions=number(panel->size,4096);
            if(p&&dimensions){
                request=ui_op("local.configure");
                json_object_object_add(request,"enabled",json_object_new_boolean(TRUE));
                ui_string(request,"wireModel",gtk_entry_get_text(GTK_ENTRY(panel->name)));
                ui_string(request,"version",gtk_entry_get_text(GTK_ENTRY(panel->revision)));
                json_object_object_add(request,"port",json_object_new_int64(p));
                json_object_object_add(request,"dimensions",json_object_new_int64(dimensions));
                json_object_object_add(request,"ipv6",json_object_new_boolean(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(panel->ipv6))));
                json_object_object_add(request,"requiresBearer",json_object_new_boolean(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(panel->requires))));
            }else copilot_status(c,"端口或向量维数无效。");
        }else if(response==DISABLE){
            request=ui_op("local.configure");
            json_object_object_add(request,"enabled",json_object_new_boolean(FALSE));
        }else if(response==PAUSE){
            invalidate(c);
            UiJson *pause=ui_op("knowledge.index.pause");
            json_object_object_add(pause,"value",json_object_new_boolean(!panel->paused));
            changed=ui_call(c,UI_KNOWLEDGE,pause);
        }else if(panel->token&&(response==STORE_TOKEN||response==REMOVE_TOKEN)){
            invalidate(c);
            const char *secret=response==STORE_TOKEN?gtk_entry_get_text(GTK_ENTRY(panel->token)):NULL;
            gboolean valid=!secret||*secret;
            for(const unsigned char *p=(const unsigned char *)secret;valid&&p&&*p;p++)
                if(*p<0x21||*p>0x7e)valid=FALSE;
            dc_linux_vault vault={VAULT_NAMESPACE,c->data_dir,0};
            gboolean saved=valid&&dc_linux_vault_save(&vault,panel->model,secret);
            copilot_status(c,saved?"本地服务令牌已更新。":"未能更新本地服务令牌，请检查格式和钥匙环。");
            gtk_entry_set_text(GTK_ENTRY(panel->token),"");
        }
        if(request){
            invalidate(c);
            changed=vector_data(c,json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN));
            json_object_put(request);
        }
        if(changed)copilot_status(c,"本地索引设置已更新。");
        json_object_put(changed);
    }
    gtk_widget_destroy(GTK_WIDGET(dialog));
}

void copilot_local_index_open(GtkButton *button,LinuxClient *c)
{
    UiJson *settings=vector_data(c,SETTINGS_REQUEST);
    if(!settings)return;
    UiJson *queue=ui_call(c,UI_KNOWLEDGE,ui_op("knowledge.index.status"));
    gboolean paused=json_object_get_boolean(ui_get(queue,"paused"));
    gboolean enabled=json_object_get_boolean(ui_get(settings,"enabled"));
    const char *bound_model=ui_text(settings,"model");
    GtkWindow *owner=ui_window_owner(GTK_WIDGET(button),c->window);
    GtkWidget *dialog=gtk_dialog_new_with_buttons("本地语义索引",owner,
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"关闭",GTK_RESPONSE_CLOSE,NULL);
    GtkDialog *d=GTK_DIALOG(dialog);
    GtkWidget *box=gtk_dialog_get_content_area(d);
    gtk_box_set_spacing(GTK_BOX(box),8);
    gtk_container_set_border_width(GTK_CONTAINER(box),14);
    gtk_box_pack_start(GTK_BOX(box),ui_label("启用后，当前身份可索引的片段将发送给指定的本机服务。"),FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(box),ui_label(enabled?(paused?"已暂停":"已启用"):"已关闭"),FALSE,FALSE,0);
    if(enabled){
        const char *status=NULL;
        switch(g_atomic_int_get(&c->local_index_error)){
        case AUTH_ERROR:status="本地服务令牌不可用或已被拒绝。";break;
        case EMBEDDING_ERROR:status="本地嵌入请求失败，待办已保留。";break;
        case QUOTA_ERROR:status="已达到向量索引配额。";break;
        case STORE_ERROR:status="本地索引暂不可用，稍后重试。";break;
        }
        if(status)gtk_box_pack_start(GTK_BOX(box),ui_label(status),FALSE,FALSE,0);
    }
    const char *model=ui_text(settings,"wireModel"),*version=ui_text(settings,"version");
    GtkWidget *name=entry(box,"模型名",model,128,FALSE),*revision=entry(box,"模型版本",version,128,FALSE);
    GtkWidget *port=entry(box,"端口",ui_text(settings,"port"),5,FALSE);
    GtkWidget *size=entry(box,"向量维数",ui_text(settings,"dimensions"),4,FALSE);
    GtkWidget *ipv6=gtk_check_button_new_with_label("使用 IPv6 回环（::1）");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ipv6),json_object_get_boolean(ui_get(settings,"ipv6")));
    gtk_box_pack_start(GTK_BOX(box),ipv6,FALSE,FALSE,0);
    GtkWidget *requires=gtk_check_button_new_with_label("使用钥匙环中的服务令牌");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(requires),json_object_get_boolean(ui_get(settings,"requiresBearer")));
    gtk_box_pack_start(GTK_BOX(box),requires,FALSE,FALSE,0);
    gtk_dialog_add_button(d,enabled?"更新模型设置":"启用索引",APPLY);
    if(enabled){
        gtk_dialog_add_button(d,"关闭索引",DISABLE);
        if(queue)gtk_dialog_add_button(d,paused?"恢复":"暂停",PAUSE);
    }
    GtkWidget *token=NULL;
    if(*bound_model){
        token=entry(box,"本地服务令牌（可选）","",4096,TRUE);
        gtk_dialog_add_button(d,"保存令牌",STORE_TOKEN);
        gtk_dialog_add_button(d,"移除令牌",REMOVE_TOKEN);
    }
    IndexPanel *panel=g_new0(IndexPanel,1);
    *panel=(IndexPanel){
        .client=c,.identity=g_strdup(c->identity_id),.model=g_strdup(bound_model),.paused=paused,
        .name=name,.revision=revision,.port=port,.size=size,.ipv6=ipv6,.requires=requires,.token=token,
    };
    g_object_set_data_full(G_OBJECT(dialog),"local-index-panel",panel,index_panel_free);
    g_signal_connect(dialog,"response",G_CALLBACK(index_panel_response),panel);
    gtk_widget_show_all(dialog);
    json_object_put(queue);
    json_object_put(settings);
}
