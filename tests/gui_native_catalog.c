#define _POSIX_C_SOURCE 200809L
#include "gui_native_catalog_probe.h"
#include "dunlin/native_task_service.h"
#include "dunlin/desktop.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

struct dc_native_service { int open; };
static dc_native_service service;
char *dc_desktop_command_inbox(dc_store *s,int root,const char *request){
    (void)s;(void)root;(void)request;abort();
}
int dc_native_service_set_inbox(dc_native_service *s,dc_store *owner,dc_native_inbox_fn inbox){
    assert(s==&service&&s->open&&owner&&inbox==dc_desktop_command_inbox);
    return 1;
}
GuiCatalogProbe probe;
static char *wire;
const char *probe_wire(void){return wire ? wire : "";}
dc_native_service *dc_native_service_open_modes(const char *dir,int mcp,int command) {
    assert(dir && !service.open && command);
    service.open=1;probe.last_mcp=mcp;return &service;
}
void dc_native_service_close(dc_native_service *s){
    assert(s==&service && s->open);
    s->open=0;free(wire);wire=NULL;
}
int dc_native_service_catalog(dc_native_service *s,const char *body,int ready){
    assert(s && s->open);
    free(wire);wire=body?strdup(body):NULL;
    if(!body)probe.invalidated++;
    else probe.published++;
    probe.ready=ready && body && !probe.fail;
    return body && !probe.fail;
}
char *dc_native_service_take(dc_native_service *s){
    assert(s && s->open);
    probe.takes++;
    if(!probe.queue)return NULL;
    probe.queue=0;
    return strdup("{\"id\":\"task\",\"operation\":\"start\",\"model_id\":\"m0\",\"tools\":\"none\",\"prompt\":\"fixture\"}");
}
int dc_native_service_bind(dc_native_service *s,const char *task,const char *chat,const char *model,const char *project){
    assert(s && task && chat && !strcmp(model,"m0") && project && !*project);
    probe.binds++;return 1;
}
int dc_native_service_cancelled(dc_native_service *s,const char *task){
    assert(s && s->open && task);return probe.cancel;
}
int dc_native_service_finish(dc_native_service *s,const char *task,const char *state,const char *text,size_t n,int redacted){
    assert(s && s->open && task && text && n==strlen(text) && !redacted);
    probe.finishes++;probe.cancelled+=!strcmp(state,"cancelled");return 1;
}
int dc_native_service_finish_with_diagnostic(dc_native_service *s,const char *task,const char *state,
                                            const char *text,size_t n,int redacted,const char *facts){
    /* 目录发布测试没有模型回合，不能凭空出现回合诊断。 */
    assert(!facts||!*facts);
    return dc_native_service_finish(s,task,state,text,n,redacted);
}
int dc_native_service_progress(dc_native_service *s,const char *task,const char *phase){
    assert(s && task && phase);return 1;
}
int dc_native_service_review_begin(dc_native_service *s,const char *t,const char *name,const char *args,unsigned ms){
    (void)s;(void)t;(void)name;(void)args;(void)ms;abort();
}
int dc_native_service_review_poll(dc_native_service *s,const char *task,int cancelled){
    (void)s;(void)task;(void)cancelled;abort();
}
char *dc_read_view(const char *dir,const char *body){(void)dir;(void)body;abort();}
void dc_free(void *data){free(data);}

#ifdef GUI_CATALOG_GTK
static int owner_placeholder;
#include <glib.h>
#include <json-c/json.h>
typedef struct json_object Json;
/* 保留真实 GLib 定时器和 json-c 所有权，替换窗口及执行器。 */
typedef struct {
    dc_native_service *native_service;
    guint native_timer;
    gboolean enable_mcp,busy,closing,pending_identity,native_dispatching;
    const char *data_dir;
    void *window;
    dc_store *store;
    GMutex lock;
} LinuxClient;
typedef struct {LinuxClient *client;Json *projects,*chats;gboolean capture;} ChatUI;
static ChatUI ui;
static Json *registry;
static int unavailable,reads,runs,revision_reads,project_reads;
static Json *project_store;
#include "catalog-json.inc"
#include "catalog-cli.inc"
static ChatUI *state(LinuxClient *c){assert(c==ui.client);return &ui;}
static Json *call(ChatUI *u,Json *query,gboolean *ok){
    assert(u==&ui && !ok);
    if(!strcmp(str(query,"op"),"config.revision")){
        json_object_put(query);revision_reads++;
        if(unavailable)return NULL;
        Json *r=json_object_new_object();
        json_object_object_add(r,"revision",json_object_get(get(registry,"revision")));
        return r;
    }
    if(!strcmp(str(query,"op"),"projects.list")){
        json_object_put(query);project_reads++;
        return unavailable?NULL:json_object_get(project_store?project_store:ui.projects);
    }
    assert(!strcmp(str(query,"op"),"config.list"));
    json_object_put(query);reads++;
    return unavailable?NULL:json_object_get(registry);
}
static void copilot_status(LinuxClient *c,const char *msg){assert(c && msg);}
static char *copilot_settings_default_model(LinuxClient *c){(void)c;abort();}
static void copilot_chat_flush(LinuxClient *c){(void)c;}
static void copilot_chat_refresh(LinuxClient *c){(void)c;}
/* 原目录探针也能使用旧控制器。新路径必须在刷新后按创建时的 ID 取回同一聊天。 */
static G_GNUC_UNUSED gboolean save_input(ChatUI *u){copilot_chat_flush(u->client);return TRUE;}
static G_GNUC_UNUSED gboolean refresh_chat(ChatUI *u){copilot_chat_refresh(u->client);return TRUE;}
int dc_add_chat(dc_store *s,const char *chat,const char *title,const char *workspace){
    (void)s;assert(chat && title && workspace);return 1;
}
static gboolean chat_prop(ChatUI *u,const char *id,const char *field,Json *value){
    assert(u==&ui && id && field);
    assert(!strcmp(field,"model"));
    Json *row=json_object_new_object();
    put(row,"id",id);put(row,"project","");
    json_object_object_add(row,"active",json_object_new_boolean(0));
    json_object_object_add(row,field,value);
    if(!u->chats)u->chats=json_object_new_array();
    json_object_array_add(u->chats,row);
    return TRUE;
}
static gboolean select_chat(ChatUI *u,const char *id){assert(u==&ui && id);return lookup(u->chats,id)!=NULL;}
static void start_run(ChatUI *u,gboolean resume,const char *retry,Json *native){
    assert(!resume && !retry && native);u->client->busy=TRUE;runs++;
}
#include "catalog-gtk.inc"
static void tick(LinuxClient *c){
    GSource *timer=g_main_context_find_source_by_id(NULL,c->native_timer);
    assert(timer);g_source_set_ready_time(timer,0);
    assert(g_main_context_iteration(NULL,FALSE));assert(!c->native_dispatching);
}
static void save(const char *path,const char *value){
    assert(value && g_file_set_contents(path,value,-1,NULL));
}
int main(int argc,char **argv){
    assert(argc==4);
    setbuf(stdout,NULL);
    registry=json_object_from_file(argv[1]);assert(registry);
    ui.projects=get(registry,"projects");
    Json *expected=cli_desktop_catalog(registry,ui.projects);
    assert(expected);
    save("cli.json",json_object_to_json_string_ext(expected,JSON_C_TO_STRING_PLAIN));
    json_object_put(expected);
    LinuxClient c={.window=&ui,.data_dir=".",.enable_mcp=atoi(argv[3]),.store=(dc_store *)&owner_placeholder};
    g_mutex_init(&c.lock);
    ui.client=&c;
    copilot_native_start(&c);assert(probe.last_mcp==c.enable_mcp);
    const char *mode=argv[2];
    if(!strcmp(mode,"rows")){
        tick(&c);save("gtk.json",probe_wire());
        gint64 start=g_get_monotonic_time();
        for(int i=0;i<50;i++)tick(&c);
        printf("gtk rows published=%d takes=%d reads=%d us50=%lld\n",probe.published,probe.takes,reads,
               (long long)(g_get_monotonic_time()-start));
        assert(probe.ready && probe.published==1 && probe.takes==51);
        printf("idle reads full=%d revision=%d projects=%d\n",reads,revision_reads,project_reads);
        assert(reads==1 && revision_reads>=50 && project_reads>=1 && project_reads<51);
    }else if(!strcmp(mode,"failure")){
        tick(&c);int taken=probe.takes;
        put(json_object_array_get_idx(get(registry,"models"),0),"model","changed");
        json_object_object_add(registry,"revision",json_object_new_int(2));
        probe.fail=probe.queue=1;tick(&c);
        printf("gtk reject takes=%d runs=%d pending=%d\n",probe.takes-taken,runs,probe.queue);
        assert(probe.takes==taken && probe.queue && !runs);
        probe.fail=0;tick(&c);
        assert(probe.ready && runs==1 && probe.binds==1 && !probe.queue && strstr(probe_wire(),"changed"));
        tick(&c);assert(runs==1);
    }else if(!strcmp(mode,"repeated")){
        tick(&c);
        int taken=probe.takes,writes=probe.published,before=reads;
        json_object_object_add(registry,"revision",json_object_new_int(2));probe.fail=1;
        for(int i=0;i<14;i++)tick(&c);
        printf("gtk failed catalog attempts=%d reads=%d takes=%d\n",probe.published-writes,reads-before,probe.takes-taken);
        fflush(stdout);
        assert(!probe.ready && probe.takes==taken && probe.published-writes==2 && reads-before==2);
        put(json_object_array_get_idx(get(registry,"models"),0),"name","new-version");
        json_object_object_add(registry,"revision",json_object_new_int(3));
        tick(&c);tick(&c);tick(&c);
        assert(probe.published-writes==4 && probe.takes==taken);
        probe.fail=0;tick(&c);
        assert(!probe.ready && probe.takes==taken);
        g_usleep(2100000);tick(&c);
        assert(probe.ready && probe.takes==taken+1 && strstr(probe_wire(),"new-version"));
    }else if(!strcmp(mode,"refresh")){
        tick(&c);int taken=probe.takes;
        unavailable=1;tick(&c);
        assert(!probe.ready && probe.takes==taken && !*probe_wire());
        unavailable=0;tick(&c);assert(probe.ready && probe.takes==taken+1);
        Json *p=json_object_array_get_idx(ui.projects,0);
        json_object_object_add(p,"available",json_object_new_boolean(0));tick(&c);
        assert(strstr(probe_wire(),"\"available\":false"));
        put(p,"name","updated-project");tick(&c);assert(strstr(probe_wire(),"updated-project"));
        /* 外部卸载不修改 GTK 现有列表。最晚在下一次定期复查后撤销原来的可用状态。 */
        json_object_object_add(p,"available",json_object_new_boolean(1));tick(&c);
        assert(strstr(probe_wire(),"\"available\":true"));
        project_store=json_tokener_parse("[{\"id\":\"pr\",\"name\":\"updated-project\",\"available\":false}]");
        g_usleep(2100000);tick(&c);
        assert(strstr(probe_wire(),"\"available\":false"));
        json_object_put(project_store);project_store=NULL;
        Json *models=get(registry,"models");
        Json *item=json_object_array_get_idx(models,0);
        json_object_object_add(item,"name",json_object_new_object());
        json_object_object_add(registry,"revision",json_object_new_int(2));taken=probe.takes;tick(&c);
        assert(!probe.ready && !*probe_wire() && probe.takes==taken);
        put(item,"name","recovered");tick(&c);assert(probe.ready && strstr(probe_wire(),"recovered"));
        copilot_native_stop(&c);
        put(item,"name","next-owner");copilot_native_start(&c);tick(&c);
        assert(strstr(probe_wire(),"next-owner") && !strstr(probe_wire(),"recovered"));
    }else abort();
    copilot_native_stop(&c);g_mutex_clear(&c.lock);json_object_put(registry);json_object_put(ui.chats);
    printf("PASS gtk %s\n",mode);
    return 0;
}
#endif
