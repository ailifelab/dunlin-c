/* 只在测试进程替换单次故障和模型边界。其余调用使用真实 GTK 控制器及隔离的桌面存储。 */
#include "chat.h"
#include "ui.h"
#include "local_index.h"
#include "settings.h"
#include <string.h>

typedef enum { NONE, PROJECTS, CHATS, MISSING, WRONG_MODEL, METADATA, MESSAGES, MALFORMED, OUTCOMES, DRAFT } Fault;
static Fault fault,after_take;
static int hits,runs,binds,finished,failures;
static gboolean queued,committed_input,newer_draft;
static char *ran_chat,*bound_chat,*terminal;

static gboolean inject(Fault point)
{
    if(fault!=point)return FALSE;
    fault=NONE;
    hits++;
    return TRUE;
}
static char *test_request(dc_store *store,const char *wire)
{
    UiJson *r=json_tokener_parse(wire);
    const char *op=ui_text(r,"op");
    gboolean fail=(!strcmp(op,"projects.list")&&inject(PROJECTS))||
        (!strcmp(op,"chats.metadata")&&inject(METADATA))||
        (!strcmp(op,"chats.update")&&!strcmp(ui_text(r,"field"),"draft")&&inject(DRAFT));
    json_object_put(r);
    return fail?strdup("{\"ok\":false,\"error\":\"storage_error\"}"):dc_workspace_request(store,wire);
}
static char *test_chats(dc_store *store)
{
    if(inject(CHATS))return NULL;
    char *raw=dc_chats(store);
    if(fault!=MISSING&&fault!=WRONG_MODEL)return raw;
    UiJson *rows=json_tokener_parse(raw),*view=json_object_new_array();
    dc_free(raw);
    for(size_t i=0;i<json_object_array_length(rows);i++){
        UiJson *row=json_object_array_get_idx(rows,i);
        if(!strcmp(ui_text(row,"title"),"外部任务")){
            if(inject(MISSING))continue;
            if(inject(WRONG_MODEL))ui_string(row,"model","other");
        }
        json_object_array_add(view,json_object_get(row));
    }
    char *result=strdup(json_object_to_json_string(view));
    json_object_put(view);json_object_put(rows);
    return result;
}
static char *test_read(const char *dir,const char *wire)
{
    UiJson *r=json_tokener_parse(wire);
    gboolean messages=!strcmp(ui_text(r,"op"),"chat.messages");
    gboolean outcomes=!strcmp(ui_text(r,"op"),"chat.outcomes");
    json_object_put(r);
    if((messages&&inject(MESSAGES))||(outcomes&&inject(OUTCOMES)))return strdup("{\"ok\":false}");
    if(messages&&inject(MALFORMED))return strdup("{\"ok\":true,\"data\":{}}");
    return dc_read_view(dir,wire);
}
static char *test_take(dc_native_service *service)
{
    g_assert_nonnull(service);
    if(!queued)return NULL;
    queued=FALSE;
    fault=after_take;
    return strdup("{\"id\":\"test-job\",\"operation\":\"start\",\"origin\":\"command\","
        "\"prompt\":\"test input\",\"model_id\":\"mock\",\"project_id\":\"\",\"tools\":\"noTools\"}");
}
static int test_progress(dc_native_service *s,const char *task,const char *phase)
{
    g_assert_nonnull(s);g_assert_cmpstr(task,==,"test-job");g_assert_nonnull(phase);return 1;
}
static int test_bind(dc_native_service *service,const char *job,const char *chat,const char *model,const char *project)
{
    g_assert_nonnull(service);g_assert_cmpstr(job,==,"test-job");
    g_assert_cmpstr(model,==,"mock");g_assert_cmpstr(project,==,"");
    binds++;bound_chat=g_strdup(chat);return 1;
}
static int test_finish(dc_native_service *service,const char *job,const char *status,
                       const char *text,size_t length,int redacted)
{
    (void)redacted;
    g_assert_nonnull(service);g_assert_cmpstr(job,==,"test-job");g_assert_cmpuint(strlen(text),==,length);
    finished++;terminal=g_strdup(status);return 1;
}
/* 合成任务没有额外诊断，仍由同一收据检查任务、状态、字节数和完成次数。 */
static int test_finish_diagnostic(dc_native_service *service,const char *job,const char *status,
                                  const char *text,size_t length,int redacted,const char *diagnostic)
{
    g_assert_true(!diagnostic||!*diagnostic);
    return test_finish(service,job,status,text,length,redacted);
}
static char *test_run(LinuxClient *client,const char *chat,int *committed)
{
    runs++;ran_chat=g_strdup(chat);*committed=committed_input;
    if(newer_draft){
        /* 同一工作线程、同一持锁存储模拟回包前已另存的输入。不创建第二个写者。 */
        g_assert_cmpstr(chat,==,"A");
        char *raw=dc_workspace_request(client->store,
            "{\"op\":\"chats.update\",\"id\":\"A\",\"field\":\"draft\",\"value\":\"A newer\"}");
        g_assert_nonnull(raw);
        UiJson *reply=json_tokener_parse(raw);
        dc_free(raw);
        g_assert_true(json_object_get_boolean(ui_get(reply,"ok")));
        json_object_put(reply);
    }
    return strdup("{\"status\":\"completed\",\"text\":\"fixture answer\"}");
}
static gchar *test_config(gchar **credential){*credential=g_strdup("");return g_strdup("{}");}
void copilot_status(LinuxClient *c,const gchar *message){gtk_label_set_text(GTK_LABEL(c->status),message);}
void copilot_show(LinuxClient *c,const gchar *page){(void)c;g_assert_cmpstr(page,==,"chat");}
int copilot_chat_approval(LinuxClient *c,const char *tool,const char *args)
{
    (void)c;(void)tool;(void)args;g_error("测试不允许执行工具");return 0;
}

/* 仅替换控制器的直接调用，不改 SDK、全局符号、IPC 服务或生产编译选项。 */
#define dc_workspace_request test_request
#define dc_chats test_chats
#define dc_read_view test_read
#define dc_native_service_catalog(s,wire,ready) ((wire)!=NULL&&(ready))
#define dc_native_service_take test_take
#define dc_native_service_bind test_bind
#define dc_native_service_finish test_finish
#define dc_native_service_finish_with_diagnostic test_finish_diagnostic
#define dc_native_service_progress test_progress
#define dc_native_service_cancelled(s,task) (0)
#define copilot_model_config(c,credential) test_config(credential)
#define copilot_local_run_native(c,chat,cfg,input,hooks,secret,committed) test_run(c,chat,committed)
#define copilot_run_message(c,chat,cfg,input,hooks,secret,draft,committed,knowledge) test_run(c,chat,committed)
#ifndef CHAT_SOURCE
#define CHAT_SOURCE "chat.c"
#endif
#include CHAT_SOURCE

static GtkWidget *reload_button(GtkWidget *root)
{
    if(GTK_IS_BUTTON(root)&&!g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)),"重新加载对话"))return root;
    if(!GTK_IS_CONTAINER(root))return NULL;
    GList *children=gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *result=NULL;
    for(GList *p=children;p&&!result;p=p->next)result=reload_button(p->data);
    g_list_free(children);
    return result;
}
static void check(gboolean ok,const char *description)
{
    if(!ok){g_printerr("FAIL %s\n",description);failures++;}
}
static void expect_input(ChatUI *ui,const char *text)
{
    g_autofree char *current=buffer_text(ui->entry);
    check(!strcmp(current,text),"输入框只保留当前聊天未提交的草稿");
}
static void type_input(ChatUI *ui,const char *text)
{
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(ui->entry)),text,-1);
}
static void wait_idle(LinuxClient *c)
{
    gint64 until=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND;
    while(c->busy&&g_get_monotonic_time()<until){
        g_main_context_iteration(NULL,FALSE);
        g_usleep(1000);
    }
    g_assert_false(c->busy);
}
static void recover_view(ChatUI *ui)
{
    GtkWidget *button=reload_button(ui->chat);
    int prior=runs;
    check(!gtk_widget_get_visible(ui->stop),"停止按钮已收起");
    check(!strstr(gtk_label_get_text(GTK_LABEL(ui->busy_label)),"正在运行"),"清除运行中提示");
    check(!strstr(gtk_label_get_text(GTK_LABEL(ui->client->status)),"请查看上方"),"不以成功提示覆盖读取失败");
    check(!gtk_widget_is_sensitive(ui->send),"刷新完成前禁止发送");
    check(strstr(gtk_label_get_text(GTK_LABEL(ui->client->status)),"重新加载")!=NULL,"错误提示告知用户如何恢复");
    check(button&&gtk_widget_is_visible(button)&&gtk_widget_is_sensitive(button),"显示可用的重新加载对话入口");
    if(button)gtk_button_clicked(GTK_BUTTON(button));
    check(!button||!gtk_widget_is_visible(button),"成功重读后收起错误入口");
    check(gtk_widget_is_sensitive(ui->entry)&&gtk_widget_is_sensitive(ui->send)&&
          gtk_widget_is_sensitive(ui->model_picker),"恢复输入、发送和模型选择");
    check(!ui->client->busy&&runs==prior,"重读不发送模型请求");
}

int main(int argc,char **argv)
{
    gtk_init(&argc,&argv);
    g_assert_cmpint(argc,==,2);
    LinuxClient c={0};
    c.data_dir=g_dir_make_tmp("chat-recovery-XXXXXX",NULL);
    g_assert_nonnull(c.data_dir);
    c.store=dc_open(c.data_dir);g_assert_nonnull(c.store);g_mutex_init(&c.lock);
    c.window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));
    c.status=g_object_ref_sink(gtk_label_new(""));
    UiJson *seed=json_tokener_parse("{\"op\":\"config.save\",\"revision\":0,\"providers\":[],"
        "\"models\":[{\"id\":\"mock\",\"model\":\"mock\",\"name\":\"Mock\",\"endpoint\":\"http://127.0.0.1:9/v1\","
        "\"protocolName\":\"chat\",\"authentication\":\"none\",\"maxOutput\":256}]}");
    UiJson *saved=ui_call(&c,UI_WORKSPACE,seed);g_assert_nonnull(saved);json_object_put(saved);
    gtk_container_add(GTK_CONTAINER(c.window),copilot_chat_new(&c));
    gtk_widget_show_all(GTK_WIDGET(c.window));
    ChatUI *ui=state(&c);
    g_source_remove(ui->schedule_timer);ui->schedule_timer=0;
    g_assert_true(dc_add_chat(c.store,"A","Old",""));
    g_assert_true(dc_add_chat(c.store,"B","Other",""));
    g_assert_true(chat_prop(ui,"A","model",json_object_new_string("mock")));
    g_assert_true(chat_prop(ui,"B","model",json_object_new_string("mock")));
    g_assert_true(chat_prop(ui,"B","draft",json_object_new_string("B private")));
    copilot_chat_refresh(&c);select_chat(ui,"A");
    type_input(ui,"A pending");copilot_chat_flush(&c);
    g_assert_cmpstr(c.chat_id,==,"A");g_assert_true(gtk_widget_is_sensitive(ui->send));
    const char *test=argv[1];
    if(g_str_has_prefix(test,"dispatch-")){
        if(!strcmp(test,"dispatch-chats"))after_take=CHATS;
        else if(!strcmp(test,"dispatch-projects"))after_take=PROJECTS;
        else if(!strcmp(test,"dispatch-missing"))after_take=MISSING;
        else if(!strcmp(test,"dispatch-model"))after_take=WRONG_MODEL;
        else if(!strcmp(test,"dispatch-draft")){after_take=DRAFT;type_input(ui,"A fresh");}
        else if(!strcmp(test,"dispatch-metadata"))after_take=METADATA;
        else g_assert_cmpstr(test,==,"dispatch-ok");
        NativePoll *poll=g_new0(NativePoll,1);poll->client=&c;
        c.native_service=(dc_native_service *)poll;queued=TRUE;
        native_tick(poll);wait_idle(&c);
        check(!queued&&finished==1,"派发完成一次收尾");
        if(after_take==NONE){
            check(binds==1&&runs==1&&bound_chat&&g_strcmp0(bound_chat,"A")&&
                  !g_strcmp0(ran_chat,bound_chat)&&!g_strcmp0(terminal,"completed"),"只运行新绑定聊天一次");
            select_chat(ui,"A");
        }else {
            check(!binds&&!runs&&!g_strcmp0(terminal,"failed"),"读取或目标校验失败时禁止绑定和派发");
            check(!g_strcmp0(c.chat_id,"A"),"失败时原聊天仍被选中");
        }
        if(after_take==DRAFT){
            expect_input(ui,"A fresh");recover_view(ui);expect_input(ui,"A fresh");
        }else expect_input(ui,"A pending");
        if(after_take==CHATS||after_take==PROJECTS||after_take==METADATA)recover_view(ui);
        native_tick(poll);wait_idle(&c);
        check(runs==(after_take==NONE?1:0)&&finished==1,"后续轮询不重放任务");
        c.native_service=NULL;native_poll_free(poll);
    }else if(!strcmp(test,"finish-newer")){
        committed_input=newer_draft=TRUE;
        gtk_button_clicked(GTK_BUTTON(ui->send));g_assert_true(c.busy);
        fault=METADATA;
        wait_idle(&c);
        recover_view(ui);expect_input(ui,"A newer");
        select_chat(ui,"B");expect_input(ui,"B private");
        select_chat(ui,"A");expect_input(ui,"A newer");
        check(runs==1,"恢复时不覆盖新草稿或重发上轮");
    }else if(g_str_has_prefix(test,"finish-")){
        committed_input=strcmp(test,"finish-uncommitted")!=0;
        gtk_button_clicked(GTK_BUTTON(ui->send));g_assert_true(c.busy);
        fault=!strcmp(test,"finish-projects")?PROJECTS:!strcmp(test,"finish-messages")?MESSAGES:CHATS;
        if(!strcmp(test,"finish-metadata"))fault=METADATA;
        if(!strcmp(test,"finish-clear"))fault=DRAFT;
        wait_idle(&c);
        check(runs==1,"普通请求只派发一次");
        expect_input(ui,committed_input?"":"A pending");
        recover_view(ui);
        expect_input(ui,committed_input?"":"A pending");
    }else if(g_str_has_prefix(test,"draft-")){
        type_input(ui,"unsaved");
        fault=DRAFT;
        if(!strcmp(test,"draft-switch"))select_chat(ui,"B");
        else if(!strcmp(test,"draft-send")){gtk_button_clicked(GTK_BUTTON(ui->send));wait_idle(&c);}
        else if(!strcmp(test,"draft-timer")){
            gint64 until=g_get_monotonic_time()+3*G_TIME_SPAN_SECOND;
            while(ui->draft_timer&&g_get_monotonic_time()<until){
                g_main_context_iteration(NULL,FALSE);
                g_usleep(1000);
            }
            check(!ui->draft_timer,"定时保存已实际触发");
        }
        else copilot_chat_refresh(&c);
        check(!runs,"草稿未保存时不发起模型请求");
        check(gtk_widget_is_sensitive(ui->entry),"保存失败的原输入仍可编辑");
        check(!g_strcmp0(c.chat_id,"A"),"草稿写入失败时留在来源聊天");
        expect_input(ui,"unsaved");recover_view(ui);expect_input(ui,"unsaved");
        select_chat(ui,"B");expect_input(ui,"B private");
        select_chat(ui,"A");expect_input(ui,"unsaved");
    }else {
        gboolean switching=!strcmp(test,"switch-messages")||!strcmp(test,"switch-metadata");
        GtkWidget *prior=gtk_label_new("A only");
        gtk_container_add(GTK_CONTAINER(ui->messages),prior);gtk_widget_show(prior);
        gpointer evidence=prior;g_object_add_weak_pointer(G_OBJECT(prior),&evidence);
        if(g_str_has_suffix(test,"metadata"))fault=METADATA;
        else if(!strcmp(test,"outcomes"))fault=OUTCOMES;
        else if(!strcmp(test,"malformed"))fault=MALFORMED;
        else fault=MESSAGES;
        if(switching)select_chat(ui,"B");else copilot_chat_refresh(&c);
        check(switching?!evidence:evidence!=NULL,"同一聊天保留已显示消息，切换后隔离旧消息");
        if(evidence)g_object_remove_weak_pointer(G_OBJECT(prior),&evidence);
        check(!gtk_widget_is_sensitive(ui->send),"消息或草稿未恢复前拒绝发送");
        if(!switching)expect_input(ui,"A pending");
        else if(g_str_has_suffix(test,"metadata"))expect_input(ui,"");
        recover_view(ui);expect_input(ui,switching?"B private":"A pending");
        check(!runs,"读取失败和恢复均未调用模型");
    }
    check(hits==(!strcmp(test,"dispatch-ok")?0:1),"故障必须恰好触发一次");
    g_print("%s %s hits=%d calls=%d bound=%d finished=%d old_target=%d\n",failures?"FAIL":"PASS",
        test,hits,runs,binds,finished,!g_strcmp0(ran_chat,"A"));
    gtk_widget_destroy(GTK_WIDGET(c.window));g_object_unref(c.status);
    dc_close(c.store);g_mutex_clear(&c.lock);
    g_free(c.chat_id);g_free(c.model_id);g_free(c.project_id);g_free(c.data_dir);
    g_free(ran_chat);g_free(bound_chat);g_free(terminal);
    return failures?1:0;
}
