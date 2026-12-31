/* 复用同一个隔离夹具。真实窗口与本地存储，目录数据、账号引用和扩展上下文均为合成值。 */
#define DUNLIN_GTK_FIXTURE_ONLY
#define __wrap_dc_list_models fixture_no_network
#define __wrap_dc_extensions_call fixture_extensions
#define __wrap_dc_identity_request fixture_identities
#define __wrap_dc_workspace_request fixture_storage
#include "gtk_reliability.c"
#undef __wrap_dc_workspace_request
#undef __wrap_dc_identity_request
#undef __wrap_dc_extensions_call
#undef __wrap_dc_list_models
#include "../surface.c"
/* 两个独立翻译单元的静态函数同名，仅在这里区分。 */
#define message account_status_message
#include "../deepseek.c"
#undef message
#include <sys/wait.h>
#include "provider_models.h"

static int requests,fail_after_save,remote,completed;
static gboolean hold_draft;
static const char *mode;

int __wrap_dc_linux_vault_load(void *ctx,const char *id,char **secret)
{
    (void)ctx;(void)id;(void)secret;
    g_error("离线回归不应读取密钥库");
}
int __wrap_dc_linux_vault_save(void *ctx,const char *id,const char *secret)
{
    (void)ctx;(void)id;(void)secret;
    g_error("离线回归不应写入密钥库");
}

char *__wrap_dc_workspace_request(dc_store *s,const char *wire)
{
    UiJson *q=json_tokener_parse(wire);
    gboolean save=!strcmp(ui_text(q,"op"),"config.save");
    json_object_put(q);
    if(hold_draft)fail_draft=TRUE;
    char *out=fixture_storage(s,wire);
    if(fail_after_save&&save){fail_after_save=0;fail_list=TRUE;}
    return out;
}

char *__wrap_dc_extensions_call(dc_store *s,const char *wire,const dc_hooks *h)
{
    (void)s;(void)h;
    if(strstr(wire,"extensions.clientContext"))
        return strdup("{\"ok\":true,\"data\":{\"sessions\":{\"byId\":{\"A\":{},\"B\":{}}}}}");
    if(strstr(wire,"extensions.themes"))return strdup("{\"ok\":true,\"data\":[]}");
    g_error("未预期的扩展请求");
}
char *__wrap_dc_identity_request(dc_identity_catalog *c,const char *wire)
{
    (void)c;
    g_assert_nonnull(strstr(wire,"list"));
    return strdup("{\"ok\":true,\"data\":[{\"id\":\"a\",\"name\":\"alpha\",\"selected\":true},"
        "{\"id\":\"b\",\"name\":\"beta\"},{\"id\":\"c\",\"name\":\"gamma\"}]}");
}
char *__wrap_copilot_account_models(const char *dir,const char *auth,const char *id)
{
    (void)dir;(void)auth;(void)id;
    g_error("本次不允许账号访问");
}
gchar *__wrap_copilot_provider_credential(LinuxClient *c,UiJson *p)
{
    (void)c;
    g_assert_cmpstr(ui_text(p,"authentication"),==,"none");
    return g_strdup("");
}
char *__wrap_dc_list_models(const char *cfg,const char *token,const dc_hooks *h)
{
    (void)h;
    g_assert_nonnull(cfg);
    g_assert_true(!token||!*token);
    g_atomic_int_inc(&requests);
    if(remote==3)return strdup("{\"ok\":true,\"models\":[{\"id\":\"mA\",\"name\":\"mA\","
        "\"reasoningCapabilities\":[\"low\"],\"inputModalities\":[\"text\",\"image\"]}]}");
    if(remote==1)return strdup("{\"ok\":true,\"models\":[{\"id\":\"x\",\"name\":\"remote-x\"}]}");
    return strdup("{\"ok\":true,\"models\":[{\"id\":\"beta-revised\",\"name\":\"remote-y\"}]}");
}
static void settle(void)
{
    gint64 end=g_get_monotonic_time()+200*G_TIME_SPAN_MILLISECOND;
    while(g_get_monotonic_time()<end){g_main_context_iteration(NULL,FALSE);g_usleep(500);}
}
static void wait_load(void)
{
    gint64 end=g_get_monotonic_time()+3*G_TIME_SPAN_SECOND;
    while(!gtk_widget_get_sensitive(widget(page,"刷新模型列表"))&&g_get_monotonic_time()<end){
        g_main_context_iteration(NULL,FALSE);g_usleep(500);
    }
    g_assert_true(gtk_widget_get_sensitive(widget(page,"刷新模型列表")));
}
static const char *active(GtkWidget *root,const char *name)
{
    return gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(root,name)));
}
static const char *status(void){return gtk_label_get_text(GTK_LABEL(client.status));}
static GtkWidget *combo_in(GtkWidget *container)
{
    if(GTK_IS_COMBO_BOX(container))return container;
    if(!GTK_IS_CONTAINER(container))return NULL;
    GList *rows=gtk_container_get_children(GTK_CONTAINER(container));
    GtkWidget *result=NULL;
    for(GList *it=rows;it&&!result;it=it->next)result=combo_in(it->data);
    g_list_free(rows);return result;
}

static gboolean edit_form(gpointer data)
{
    const char *target=data;
    gboolean provider=g_str_has_prefix(target,"provider");
    GtkWidget *d=dialog_named(provider?"编辑服务商":"编辑模型");g_assert_nonnull(d);
    if(provider){
        gtk_entry_set_text(GTK_ENTRY(widget(d,"连接地址")),"http://127.0.0.1:9/changed");
    }else if(g_str_has_prefix(target,"route")){
        g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(d,"模型服务商")),"pB"));
        gtk_entry_set_text(GTK_ENTRY(widget(d,"模型 ID")),"beta-revised");
        gtk_entry_set_text(GTK_ENTRY(widget(d,"显示名称")),"renamed");
    }else gtk_entry_set_text(GTK_ENTRY(widget(d,"显示名称")),"renamed");
    completed++;
    if(strstr(target,"close"))gtk_window_close(GTK_WINDOW(d));
    else if(strstr(target,"cancel"))gtk_dialog_response(GTK_DIALOG(d),GTK_RESPONSE_CANCEL);
    else gtk_dialog_response(GTK_DIALOG(d),GTK_RESPONSE_ACCEPT);
    return G_SOURCE_REMOVE;
}
static void run_form(const char *target)
{
    gboolean provider=g_str_has_prefix(target,"provider");
    if(provider)copilot_settings_section(&client,"服务商");
    UiJson *before=snapshot();
    fail_after_save=strstr(target,"retry")!=NULL;
    g_idle_add(edit_form,(gpointer)target);
    click(row_button(provider?"编辑":"参数…",provider?"pA":"mA"));
    g_assert_cmpint(completed,==,1);
    wait_load();
    UiJson *after=snapshot();
    UiJson *p=json_object_array_get_idx(ui_get(after,"providers"),0);
    UiJson *m=json_object_array_get_idx(ui_get(after,"models"),0);
    if(strstr(target,"close")||strstr(target,"cancel")){
        check(json_object_equal(before,after)&&!saves&&!requests,"关闭或取消误写入或触发目录调用");
    }else if(strstr(target,"retry")){
        check(hits==1&&saves==1&&!requests,"保存后故障没有命中或多写");
        check(provider?strstr(ui_text(p,"endpoint"),"changed")!=NULL:!strcmp(ui_text(m,"providerID"),"pB"),
              "已提交的配置丢失");
        check(strstr(status(),"已保存")&&strstr(status(),"重新")&&!strstr(status(),"已连接"),
              "回读失败被保存成功覆盖");
        GtkWidget *retry=lookup_widget(page,"重新读取配置",NULL);
        check(retry&&gtk_widget_get_visible(retry),"未提供回读重试入口");
        if(retry&&gtk_widget_get_visible(retry)){
            if(strstr(target,"stale")){
                /* 同一写者在重试前保存了下一版连接。旧检查不得转向新地址。 */
                ui_string(p,"endpoint","http://127.0.0.1:9/changed-again");
                ui_string(m,"endpoint","http://127.0.0.1:9/changed-again");
                ui_string(after,"op","config.save");
                UiJson *saved=ui_call(&client,UI_WORKSPACE,json_object_get(after));
                g_assert_nonnull(saved);json_object_put(saved);
                click(retry);wait_load();
                check(!requests&&saves==2&&!gtk_widget_get_visible(retry)&&strstr(status(),"变化"),
                      "过期回读请求不能连接新地址或再次提交");
                json_object_put(before);json_object_put(after);
                return;
            }
            click(retry);wait_load();
            check(requests==1&&saves==1&&!gtk_widget_get_visible(retry)&&
                  !g_strcmp0(active(page,"Configuration provider"),provider?"pA":"pB"),
                  "重试时重复提交或未检查正确的连接");
            check(has_label(page,"已连接服务商"),"重试未显示连接检查结果");
        }
    }else if(!strcmp(target,"route")||!strcmp(target,"route-auth")){
        check(saves==1&&requests==1&&!hits,"路由变更应恰好触发一次目录检查");
        check(!g_strcmp0(active(page,"Configuration provider"),"pB"),"编辑后未定位 B");

        g_assert_true(has_label(page,"目录中已找到该模型"));
        gchar *secret=NULL,*wire=copilot_model_config(&client,&secret);
        g_assert_nonnull(wire);g_assert_true(!secret||!*secret);
        UiJson *prepared=json_tokener_parse(wire);g_assert_nonnull(prepared);
        check(!strcmp(ui_text(prepared,"desktop_profile_id"),"mA")&&
              !strcmp(ui_text(prepared,"desktop_provider_id"),"pB")&&
              !strcmp(ui_text(prepared,"model"),"beta-revised"),"实际发送配置与保存结果不一致");
        check(lookup_widget(chat,"pB · renamed",NULL)&&!lookup_widget(chat,"pA · mA",NULL),
              "聊天按钮仍显示旧目标");
        check(!ui_get(m,"credentialID")&&!ui_get(m,"credentialRevision")&&!ui_get(m,"keyEnvironment")&&
              !strcmp(ui_text(m,"authentication"),"none"),"更换服务商后仍携带旧凭据");
        json_object_put(prepared);g_free(wire);g_free(secret);
        draft_is("A","pending");draft_is("B","private");
    }
    json_object_put(before);json_object_put(after);
}

/* 使用与配置命令一致的单一存储入口，不构造并发写者。 */
static void seed_models(UiJson *registry)
{
    UiJson *q=ui_op("config.save");
    const char *keys[]={"revision","models","providers"};
    for(unsigned i=0;i<3;i++)json_object_object_add(q,keys[i],json_object_get(ui_get(registry,keys[i])));
    UiJson *result=ui_call(&client,UI_WORKSPACE,q);
    g_assert_nonnull(result);json_object_put(result);json_object_put(registry);
    copilot_settings_refresh(&client);saves=0;
}
static void options(void)
{
    UiJson *reg=snapshot(),*model=json_object_array_get_idx(ui_get(reg,"models"),0);
    ui_string(model,"reasoningEffort","high");
    json_object_object_add(model,"inputModalities",json_tokener_parse("[\"text\"]"));
    seed_models(reg);
    remote=3;
    click(widget(page,"刷新模型列表"));wait_load();
    g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget(page,"mA"))));
    reg=snapshot();
    model=json_object_array_get_idx(ui_get(reg,"models"),0);
    g_assert_cmpstr(ui_text(model,"reasoningEffort"),==,"high");
    g_assert_cmpint(json_object_array_length(ui_get(model,"inputModalities")),==,1);
    click(widget(page,"保存选择"));
    UiJson *after=snapshot(),*updated=json_object_array_get_idx(ui_get(after,"models"),0);
    check(saves==1&&requests==1&&json_object_equal(model,updated),"保存选择重写现有档位或输入能力");
    check(json_object_equal(ui_get(reg,"models"),ui_get(after,"models")),"变更了原模型或其他服务商");
    json_object_put(after);json_object_put(reg);
}
static void auth_route(void)
{
    UiJson *reg=snapshot();
    UiJson *rows[]={json_object_array_get_idx(ui_get(reg,"providers"),0),
                    json_object_array_get_idx(ui_get(reg,"models"),0)};
    for(guint i=0;i<G_N_ELEMENTS(rows);i++){
        ui_string(rows[i],"endpoint","http://127.0.0.1:9/auth-before");
        ui_string(rows[i],"authentication","bearer");
        ui_string(rows[i],"credentialID","reference-A");
        json_object_object_add(rows[i],"credentialRevision",json_object_new_int64(2));
    }
    seed_models(reg);
    run_form("route-auth");
    UiJson *after=snapshot();
    check(!strcmp(ui_text(json_object_array_get_idx(ui_get(after,"providers"),0),"credentialID"),"reference-A"),
          "切模型误改原服务商引用");
    json_object_put(after);
}
static gboolean input_is(GtkTextBuffer *buf,const char *expected)
{
    GtkTextIter a,b;
    gtk_text_buffer_get_bounds(buf,&a,&b);
    g_autofree char *text=gtk_text_buffer_get_text(buf,&a,&b,FALSE);
    return !strcmp(text,expected);
}
static void session_probe(gboolean blocked)
{
    setup();
    UiJson *q=ui_op("chats.update");
    ui_string(q,"id","B");ui_string(q,"field","model");ui_string(q,"value","mB");
    UiJson *result=ui_call(&client,UI_WORKSPACE,q);
    g_assert_nonnull(result);json_object_put(result);
    copilot_chat_refresh(&client);
    GtkTextBuffer *buf=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(chat,"chat-input")));
    if(blocked)gtk_text_buffer_set_text(buf,"only-A",-1);
    hold_draft=blocked;
    Surface surface={.c=&client,.owner=json_object_new_object(),.identifier="local",.chat="A"};
    UiJson *args=json_tokener_parse("{\"id\":\"B\"}");
    char *err=NULL;
    UiJson *opened=invoke(&surface,"native.session.open",args,&err);
    hold_draft=fail_draft=FALSE;
    draft_is("A","pending");draft_is("B","private");
    if(blocked){
        check(hits>0&&!opened&&err,"未保存仍向插件报告成功");
        check(!g_strcmp0(client.chat_id,"A")&&lookup_widget(chat,"pA · mA",NULL)&&
              input_is(buf,"only-A")&&!gtk_widget_is_sensitive(widget(chat,"发送")),"草稿失败后改变了当前目标");
        click(widget(chat,"重新加载对话"));
        draft_is("A","only-A");draft_is("B","private");
        check(!g_strcmp0(client.chat_id,"A")&&input_is(buf,"only-A")&&gtk_widget_is_sensitive(widget(chat,"发送")),
              "未恢复到 A 的输入");
    }else{
        check(!err&&json_object_get_boolean(ui_get(opened,"value"))&&!g_strcmp0(client.chat_id,"B")&&
              lookup_widget(chat,"pB · mB",NULL)&&input_is(buf,"private"),"未展示目标聊天 B");
        check(!g_strcmp0(client.model_id,"mB"),"插件打开后客户端沿用 A");
        copilot_model_picker_open(NULL,&client);
        GtkWidget *d=dialog_named("选择聊天模型");g_assert_nonnull(d);
        check(!g_strcmp0(active(d,"模型"),"mB"),"模型选择器沿用上次聊天");
        gtk_dialog_response(GTK_DIALOG(d),GTK_RESPONSE_CANCEL);
    }
    g_free(err);json_object_put(opened);json_object_put(args);json_object_put(surface.owner);
    teardown();
}

static void rename_local(const char *dir)
{
    g_assert_true(g_str_has_prefix(dir,g_getenv("TMPDIR")));
    gchar *cmd[]={"./dunlin","--desktop-data",(gchar *)dir,"--identity","local","--revision","1",
        "--json","provider-rename","deepseek-account","via-command",NULL};
    gint status=0;
    gchar *out=NULL,*err=NULL;
    g_assert_true(g_spawn_sync(NULL,cmd,NULL,0,NULL,NULL,&out,&err,&status,NULL));
    g_assert_true(WIFEXITED(status));g_assert_cmpint(WEXITSTATUS(status),==,0);
    UiJson *r=json_tokener_parse(out);g_assert_nonnull(r);
    g_assert_cmpstr(ui_text(r,"identity"),==,"local");
    g_assert_cmpstr(ui_text(r,"id"),==,"deepseek-account");
    g_assert_cmpint(json_object_get_int(ui_get(r,"revision")),==,2);
    json_object_put(r);g_free(out);g_free(err);
    g_print("CLI provider-rename writer=released exit=0\n");
}

static void account_probe(void)
{
    LinuxClient *c=&client;
    c->data_dir=g_dir_make_tmp("gtk-local-XXXXXX",NULL);g_assert_nonnull(c->data_dir);
    dc_identity_catalog *catalog=dc_identity_open(c->data_dir);g_assert_nonnull(catalog);
    c->store=dc_open(c->data_dir);g_assert_nonnull(c->store);
    g_mutex_init(&c->lock);
    c->window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));
    c->status=g_object_ref_sink(gtk_label_new(""));
    /* 仅写合成引用。没有密钥、账号状态、密钥库或登录窗口。 */
    UiJson *q=json_tokener_parse("{\"op\":\"config.save\",\"revision\":0,\"providers\":[{"
        "\"id\":\"deepseek-account\",\"authentication\":\"deepseek-account\",\"name\":\"custom\","
        "\"endpoint\":\"https://api.deepseek.com/anthropic\",\"protocolName\":\"anthropic\","
        "\"credentialID\":\"local-reference\",\"credentialRevision\":3,\"testModel\":\"probe-local\","
        "\"routeID\":\"custom-route\",\"retryPolicy\":\"off\"}],\"models\":[]}");
    if(!strcmp(mode,"account-route"))
        ui_string(json_object_array_get_idx(ui_get(q,"providers"),0),"endpoint","https://api.deepseek.com/other");
    if(!strcmp(mode,"account-auth"))
        ui_string(json_object_array_get_idx(ui_get(q,"providers"),0),"authentication","bearer");
    UiJson *saved=ui_call(c,UI_WORKSPACE,q);g_assert_nonnull(saved);json_object_put(saved);
    dc_close(c->store);c->store=NULL;dc_identity_close(catalog);
    rename_local(c->data_dir);
    catalog=dc_identity_open(c->data_dir);g_assert_nonnull(catalog);
    c->store=dc_open(c->data_dir);g_assert_nonnull(c->store);
    UiJson *before=snapshot(),*row=json_object_array_get_idx(ui_get(before,"providers"),0);
    g_assert_cmpstr(ui_text(row,"name"),==,"via-command");
    g_assert_cmpstr(ui_text(row,"routeID"),==,"custom-route");
    g_assert_cmpstr(ui_text(row,"testModel"),==,"probe-local");
    g_assert_cmpstr(ui_text(row,"retryPolicy"),==,"off");
    g_assert_cmpint(json_object_get_int(ui_get(row,"credentialRevision")),==,3);
    AccountUI u={.client=c,.directory=c->data_dir,.credential="local-reference",.status=c->status,.signed_in=TRUE};
    saves=0;
    add_model(NULL,&u);
    UiJson *after=snapshot(),*p=json_object_array_get_idx(ui_get(after,"providers"),0);
    g_assert_nonnull(p);
    if(!strcmp(mode,"account-route")){
        check(!saves&&json_object_equal(before,after)&&strstr(status(),"地址"),"账号重存将旧引用带到不同地址");
        goto done;
    }
    if(!strcmp(mode,"account-auth")){
        check(!saves&&json_object_equal(before,after)&&strstr(status(),"同名"),"账号保存覆盖同名异认证配置");
        goto done;
    }
    check(saves==1&&json_object_equal(p,row),"同一账号重新保存覆盖名称、路由、测试模型或重试设置");
    u.credential="new-local-reference";
    add_model(NULL,&u);
    UiJson *changed=snapshot(),*next=json_object_array_get_idx(ui_get(changed,"providers"),0);
    ui_string(row,"credentialID",u.credential);
    json_object_object_add(row,"credentialRevision",json_object_new_int64(4));
    check(saves==2&&json_object_equal(next,row),"同路由更换合成引用时未仅更新引用和版本");
    json_object_put(changed);
done:
    json_object_put(before);json_object_put(after);
    dc_close(c->store);dc_identity_close(catalog);g_mutex_clear(&c->lock);
    gtk_widget_destroy(GTK_WIDGET(c->window));g_object_unref(c->status);g_free(c->data_dir);
}

static char *account_test_http(void *ctx,const char *method,const char *url,const char *body,
                               const char *token,long *status_code)
{
    (void)ctx;(void)method;(void)url;(void)body;(void)token;(void)status_code;
    g_error("合成账号引用不应发出登录或目录请求");
    return NULL;
}

typedef struct {AccountUI *ui;gint response;gboolean stale,seen;} RotationPrompt;
static gboolean answer_rotation(gpointer raw)
{
    RotationPrompt *probe=raw;
    GtkWidget *dialog=dialog_named("更换账号凭据");
    g_assert_nonnull(dialog);
    g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(dialog))==GTK_WINDOW(probe->ui->dialog));
    GtkWidget *cancel_button=gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);
    g_assert_true(gtk_window_get_default_widget(GTK_WINDOW(dialog))==cancel_button);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(dialog))==cancel_button);
    g_assert_true(has_label(dialog,"刷新模型列表"));
    g_assert_true(has_label(dialog,"参数…"));
    GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog,"account-rotation-details")));
    GtkTextIter start,end;gtk_text_buffer_get_bounds(buffer,&start,&end);
    g_autofree char *text=gtk_text_buffer_get_text(buffer,&start,&end,FALSE);
    g_assert_nonnull(strstr(text,"personal"));
    g_assert_nonnull(strstr(text,"上下文上限 8192（来源未确认）"));
    g_assert_nonnull(strstr(text,"输入上限 4096（目录声明，未核验）"));
    g_assert_nonnull(strstr(text,"输入类型"));
    g_assert_null(strstr(text,"7168"));g_assert_null(strstr(text,"6144"));
    g_assert_null(strstr(text,"local-reference"));g_assert_null(strstr(text,"mA"));
    g_assert_cmpint(saves,==,1);
    probe->seen=TRUE;
    if(probe->stale)probe->ui->generation++;
    click(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),probe->response));
    return G_SOURCE_REMOVE;
}

/* 覆盖有已关联模型的账号。独立只读连接核对落盘，避免仅比较保存前的内存副本。 */
static void linked_account_probe(void)
{
    gboolean kimi=!strcmp(mode,"kimi-rotate"),chatgpt=!strcmp(mode,"chatgpt-rotate");
    const char *kind=kimi?"kimi":chatgpt?"chatgpt":NULL;
    const char *id=kimi?"kimi-account":chatgpt?"chatgpt-account":"deepseek-account";
    const char *protocol=kimi?"chat":chatgpt?"responses":"anthropic";
    const char *endpoint=kimi?"https://api.kimi.com/coding/v1":
                         chatgpt?"https://api.openai.com/v1":"https://api.deepseek.com/anthropic";
    dc_plan_vault vault={NULL,__wrap_dc_linux_vault_load,__wrap_dc_linux_vault_save};
    dc_plan_http http={NULL,account_test_http};
    AccountUI u={.refs=1,.client=&client,.directory=client.data_dir,.kind=kind,.status=client.status,
                 .credential="local-reference",.signed_in=TRUE};
    u.dialog=gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(u.dialog),client.window);
    gtk_widget_show_all(u.dialog);
    if(kind){
        u.plan=dc_plan_account_open(client.data_dir,kind,&vault,&http);
        g_assert_nonnull(u.plan);
    }
    UiJson *reg=snapshot();
    UiJson *p=json_tokener_parse("{\"name\":\"custom-plan\",\"routeID\":\"user-route\","
        "\"testModel\":\"probe-local\",\"retryPolicy\":\"off\"}");
    UiJson *m=json_tokener_parse("{\"id\":\"plan-model\",\"name\":\"personal\",\"model\":\"synthetic\","
        "\"contextLimit\":8192,\"maxOutput\":256,\"chatVisible\":true}");
    UiJson *local=json_tokener_parse("{\"id\":\"limited\",\"name\":\"local\",\"model\":\"second\","
        "\"deploymentLimit\":7168,\"contextSource\":\"explicit-deployment\","
        "\"contextBudget\":6144,\"maxOutput\":256,\"chatVisible\":false}");
    UiJson *catalog=json_tokener_parse("{\"id\":\"catalog\",\"name\":\"catalog\",\"model\":\"third\","
        "\"contextSource\":\"服务模型目录声明\",\"inputLimit\":4096,\"inputModalities\":[\"text\",\"image\"],\"maxOutput\":256}");
    UiJson *rows[]={p,m,local,catalog};
    for(guint i=0;i<G_N_ELEMENTS(rows);i++){
        ui_string(rows[i],i?"providerID":"id",id);
        ui_string(rows[i],"endpoint",endpoint);ui_string(rows[i],"protocolName",protocol);
        ui_string(rows[i],"authentication",id);ui_string(rows[i],"credentialID",u.credential);
        json_object_object_add(rows[i],"credentialRevision",json_object_new_int64(3));
        json_object_array_add(ui_get(reg,i?"models":"providers"),rows[i]);
    }
    seed_models(reg);
    UiJson *before=snapshot();
    gint64 revision=json_object_get_int64(ui_get(before,"revision"));
    add_model(NULL,&u);
    UiJson *same=snapshot();
    g_assert_cmpint(saves,==,1);
    g_assert_true(json_object_equal(ui_get(before,"providers"),ui_get(same,"providers")));
    g_assert_true(json_object_equal(ui_get(before,"models"),ui_get(same,"models")));
    u.credential="new-local-reference";
    /* 取消和确认期间登录代数变化都不能写入，第二次确认不能复用上次响应。 */
    RotationPrompt prompt={.ui=&u};
    for(int i=0;i<2;i++){
        prompt.response=i?GTK_RESPONSE_ACCEPT:GTK_RESPONSE_CANCEL;
        prompt.stale=i;prompt.seen=FALSE;
        g_idle_add(answer_rotation,&prompt);
        add_model(NULL,&u);
        g_assert_true(prompt.seen);g_assert_cmpint(saves,==,1);
        UiJson *unchanged=ui_call(&client,UI_READ,ui_op("config.list"));
        g_assert_true(json_object_equal(unchanged,same));json_object_put(unchanged);
    }
    prompt.stale=FALSE;prompt.seen=FALSE;
    g_idle_add(answer_rotation,&prompt);
    add_model(NULL,&u);
    g_assert_true(prompt.seen);
    UiJson *after=snapshot(),*disk=ui_call(&client,UI_READ,ui_op("config.list"));
    g_assert_cmpint(saves,==,2);g_assert_cmpint(requests,==,0);
    g_assert_cmpint(json_object_get_int64(ui_get(after,"revision")),==,revision+2);
    g_assert_true(json_object_equal(after,disk));
    /* 仅下列明示的旧目录或无来源字段可因本次确认失效。手填的部署上限与预算逐字段等值。 */
    UiJson *expected_models=ui_get(before,"models");
    json_object_object_del(json_object_array_get_idx(expected_models,2),"contextLimit");
    UiJson *old_catalog=json_object_array_get_idx(expected_models,4);
    json_object_object_del(old_catalog,"contextSource");json_object_object_del(old_catalog,"inputLimit");
    json_object_object_del(old_catalog,"inputModalities");
    const char *groups[]={"providers","models"};
    for(guint i=0;i<G_N_ELEMENTS(groups);i++){
        UiJson *expected=ui_get(before,groups[i]);
        for(size_t n=0;n<json_object_array_length(expected);n++){
            UiJson *row=json_object_array_get_idx(expected,n);
            if(strcmp(ui_text(row,i?"providerID":"id"),id))continue;
            ui_string(row,"credentialID",u.credential);
            json_object_object_add(row,"credentialRevision",json_object_new_int64(4));
        }
        check(json_object_equal(expected,ui_get(after,groups[i])),
              i?"轮换引用丢失模型上限、预算或其他设置":"轮换引用改动其他服务商设置");
    }
    json_object_put(disk);json_object_put(after);json_object_put(same);json_object_put(before);
    g_assert_cmpint(u.refs,==,1);
    gtk_widget_destroy(u.dialog);
    g_print("ROTATION same=identical cancel=unchanged stale=unchanged accepted=once manual=7168/6144 unknown=removed catalog=removed disk=match\n");
    dc_plan_account_close(u.plan);
}

static void pages_probe(gboolean commit)
{
    UiJson *reg=snapshot(),*rows=ui_get(reg,"models");
    for(int i=1;i<=22;i++){
        UiJson *row=json_tokener_parse(json_object_to_json_string(json_object_array_get_idx(rows,0)));
        gchar *k=g_strdup_printf("m%02d",i);
        ui_string(row,"name",k);ui_string(row,"id",k);ui_string(row,"model",k);
        g_free(k);json_object_array_add(rows,row);
    }
    seed_models(reg);
    GtkWidget *stack=g_object_get_data(G_OBJECT(page),"presentation.settings.stack");
    GtkWidget *sub=gtk_stack_get_child_by_name(GTK_STACK(stack),"模型");
    click(widget(sub,"mA"));
    g_assert_false(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget(sub,"mA"))));
    click(widget(sub,"下一页"));click(widget(sub,"下一页"));
    g_assert_nonnull(widget(sub,"m22"));
    UiJson *before=snapshot();
    g_idle_add(edit_form,commit?"model-edit":"model-close");click(row_button("参数…","m22"));
    g_assert_cmpint(completed,==,1);
    gboolean focused=lookup_widget(sub,commit?"renamed":"m22",NULL)!=NULL;
    g_assert_true(focused);
    click(widget(sub,"上一页"));click(widget(sub,"上一页"));
    gboolean selected=gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget(sub,"mA")));
    UiJson *after=snapshot();
    check(!selected,"编辑后第一页未保存选择被重置");
    check(saves==(commit?1:0)&&json_object_equal(before,after)==!commit,"翻页或编辑写入次数异常");
    json_object_put(before);json_object_put(after);
}

static void ghost(void)
{
    remote=1;
    click(widget(page,"刷新模型列表"));wait_load();
    click(widget(page,"remote-x"));
    remote=2;
    click(widget(page,"刷新模型列表"));wait_load();
    click(widget(page,"remote-y"));
    click(widget(page,"保存选择"));
    check(!saves&&has_label(page,"部分已选模型不可用"),"不能在未确认时丢弃失效选择");
    GtkWidget *clear=lookup_widget(page,"移除失效选择",NULL);
    check(clear&&gtk_widget_get_visible(clear),"无法单独移除消失的候选项");
    if(!clear)return;
    click(clear);
    check(!saves&&gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget(page,"remote-y"))),"清理操作改变了其它选择");
    click(widget(page,"保存选择"));
    UiJson *saved=snapshot(),*rows=ui_get(saved,"models");
    check(saves==1&&requests==2&&json_object_array_length(rows)==3&&
          !strcmp(ui_text(json_object_array_get_idx(rows,2),"model"),"beta-revised"),
          "有效选项无法单独保存");
    json_object_put(saved);
}

static void renamed_choice(void)
{
    remote=1;
    click(widget(page,"刷新模型列表"));wait_load();
    click(widget(page,"remote-x"));
    click(widget(page,"mA"));
    g_idle_add(edit_form,"model-edit");click(row_button("参数…","mA"));
    GtkWidget *choice=lookup_widget(page,"remote-x",NULL);
    check(choice&&gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(choice)),"同组改名丢失未入库选择");
    check(!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget(page,"renamed"))),"改名撤销了原来未提交的取消勾选");
    check(requests==1&&saves==1,"改名重复连接或暗中保存");
    if(failures)return;
    click(widget(page,"保存选择"));
    UiJson *saved=snapshot(),*rows=ui_get(saved,"models");
    check(saves==2&&json_object_array_length(rows)==3&&
          !json_object_get_boolean(ui_get(json_object_array_get_idx(rows,0),"chatVisible"))&&
          !strcmp(ui_text(json_object_array_get_idx(rows,2),"model"),"x"),"改名后未保留整组选项");
    json_object_put(saved);
}
static void command_edit(const char *field,const char *val,int expected)
{
    gchar *cmd[]={"./dunlin","--desktop-data",client.data_dir,"--identity","local","--revision","1",
        "--json","model-edit","mB",(gchar *)field,(gchar *)val,NULL};
    gint status=0;
    gchar *out=NULL,*err=NULL;
    g_assert_true(g_str_has_prefix(client.data_dir,g_getenv("TMPDIR")));
    g_assert_true(g_spawn_sync(NULL,cmd,NULL,0,NULL,NULL,&out,&err,&status,NULL));
    g_assert_true(WIFEXITED(status));
    g_print("CLI %s writer=%s exit=%d\n",field,client.store?"held":"released",WEXITSTATUS(status));
    g_assert_cmpint(WEXITSTATUS(status),==,expected);
    if(!expected){
        UiJson *r=json_tokener_parse(out);g_assert_nonnull(r);
        g_assert_cmpstr(ui_text(r,"identity"),==,"local");
        g_assert_cmpstr(ui_text(r,"id"),==,"mB");
        g_assert_cmpint(json_object_get_int(ui_get(r,"revision")),==,2);
        json_object_put(r);
    }
    g_free(out);g_free(err);
}
static gboolean select_a(GtkTreeModel *source,GtkTreePath *path,GtkTreeIter *it,gpointer data)
{
    gchar *text=NULL;
    gtk_tree_model_get(source,it,1,&text,-1);
    gboolean match=!g_strcmp0(text,"A");g_free(text);
    if(match)gtk_tree_selection_select_path(gtk_tree_view_get_selection(GTK_TREE_VIEW(data)),path);
    return match;
}
static void visit_tree(GtkWidget *w,gpointer data)
{
    if(GTK_IS_TREE_VIEW(w)){
        GtkTreeModel *items=gtk_tree_view_get_model(GTK_TREE_VIEW(w));
        if(gtk_tree_model_get_n_columns(items)==3)gtk_tree_model_foreach(items,select_a,w);
    }else if(GTK_IS_CONTAINER(w))gtk_container_foreach(GTK_CONTAINER(w),visit_tree,data);
}
static void command_probe(gboolean hidden)
{
    setup();
    dc_identity_catalog *catalog=dc_identity_open(client.data_dir);
    g_assert_nonnull(catalog);
    g_assert_true(copilot_pref_save(&client,"default-model","mB"));
    const char *field=hidden?"chatVisible":"name",*val=hidden?"false":"command-beta";
    command_edit(field,val,69);
    UiJson *locked=snapshot();
    g_assert_cmpint(json_object_get_int(ui_get(locked,"revision")),==,1);
    json_object_put(locked);
    gchar *domain=g_strdup(client.data_dir);
    teardown();
    dc_identity_close(catalog);
    client=(LinuxClient){.data_dir=domain};
    command_edit(field,val,0);
    catalog=dc_identity_open(domain);g_assert_nonnull(catalog);
    client.store=dc_open(domain);g_assert_nonnull(client.store);
    g_mutex_init(&client.lock);
    client.index_cancel=g_cancellable_new();
    client.window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));
    client.status=g_object_ref_sink(gtk_label_new(""));
    chat=copilot_chat_new(&client);gtk_container_add(GTK_CONTAINER(client.window),chat);
    settings=gtk_window_new(GTK_WINDOW_TOPLEVEL);
    page=copilot_settings_new(&client);gtk_container_add(GTK_CONTAINER(settings),page);
    copilot_chat_refresh(&client);gtk_widget_show_all(GTK_WIDGET(client.window));
    gtk_widget_show_all(settings);copilot_settings_section(&client,"模型");
    UiJson *after=snapshot(),*b=json_object_array_get_idx(ui_get(after,"models"),1);
    g_assert_cmpint(json_object_get_int(ui_get(after,"revision")),==,2);
    if(hidden)g_assert_false(json_object_get_boolean(ui_get(b,"chatVisible")));
    else g_assert_cmpstr(ui_text(b,"name"),==,val);
    copilot_model_picker_open(NULL,&client);
    GtkWidget *d=dialog_named("选择聊天模型");g_assert_nonnull(d);
    gchar *pref=copilot_settings_default_model(&client);
    const char *wanted=hidden?"mA":"mB";
    check(!g_strcmp0(pref,wanted)&&!g_strcmp0(active(page,"选择聊天模型"),wanted),"默认值不正确");
    check(!g_strcmp0(active(d,"模型"),wanted),"无聊天时选择器偏离默认值");
    g_free(pref);gtk_dialog_response(GTK_DIALOG(d),GTK_RESPONSE_CANCEL);
    click(widget(chat,"新聊天"));
    check(!g_strcmp0(client.model_id,wanted)&&lookup_widget(chat,hidden?"pA · mA":"pB · command-beta",NULL),
          "Command 更新后新聊天未采用正确的配置");
    visit_tree(chat,NULL);
    g_assert_cmpstr(client.chat_id,==,"A");g_assert_cmpstr(client.model_id,==,"mA");
    draft_is("A","pending");draft_is("B","private");
    g_assert_cmpint(requests,==,0);g_assert_cmpint(models,==,0);
    json_object_put(after);
    teardown();dc_identity_close(catalog);
}


static void identity_buttons(void)
{
    client.identity_id="a";
    GtkWidget *view=g_object_ref_sink(identity_settings_page(&client));
    const char *ids[]={"b","c"};
    check(!lookup_widget(view,"切换…","a"),"当前身份不应有切换入口");
    for(guint i=0;i<G_N_ELEMENTS(ids);i++){
        GtkWidget *b=lookup_widget(view,"切换…",ids[i]);g_assert_nonnull(b);click(b);
        GtkWidget *d=dialog_named("身份与家庭");g_assert_nonnull(d);
        GtkComboBox *combo=GTK_COMBO_BOX(combo_in(d));
        check(!g_strcmp0(gtk_combo_box_get_active_id(combo),ids[i]),"真实身份按钮未选择对应行");
        gtk_dialog_response(GTK_DIALOG(d),GTK_RESPONSE_CANCEL);
        check(!client.transition&&!client.pending_identity,"取消选择错误地触发了身份切换");
    }
    gtk_widget_destroy(view);g_object_unref(view);
}
static void identities(void)
{
    client.identity_id="a";
    GtkWidget *button=g_object_ref_sink(gtk_button_new_with_label("切换…"));
    const char *targets[]={"b","c","absent",NULL};
    for(guint i=0;i<G_N_ELEMENTS(targets);i++){
        g_object_set_data(G_OBJECT(button),"row-id",(gpointer)targets[i]);
        choose_identity(GTK_BUTTON(button),&client);
        GtkWidget *d=dialog_named("身份与家庭");g_assert_nonnull(d);
        GtkComboBox *combo=GTK_COMBO_BOX(combo_in(d));
        check(!g_strcmp0(gtk_combo_box_get_active_id(combo),i<2?targets[i]:"a"),"身份行未预选正确目标");
        check(gtk_widget_get_sensitive(gtk_dialog_get_widget_for_response(GTK_DIALOG(d),GTK_RESPONSE_ACCEPT))==(i<2),
              "已失效或当前身份不应被直接切换");
        gtk_dialog_response(GTK_DIALOG(d),GTK_RESPONSE_CANCEL);
        check(!client.transition&&!client.pending_identity,"取消后仍切换身份");
    }
    g_object_unref(button);
}

static gboolean fail_theme;
gboolean __real_g_file_set_contents(const gchar *,const gchar *,gssize,GError **);
gboolean __wrap_g_file_set_contents(const gchar *path,const gchar *data,gssize length,GError **error)
{
    if(fail_theme&&g_str_has_suffix(path,"/linux-settings.ini")){
        g_assert_true(g_str_has_prefix(path,g_getenv("TMPDIR")));
        fail_theme=FALSE;hits++;
        return FALSE;
    }
    return __real_g_file_set_contents(path,data,length,error);
}
static void theme(gboolean busy)
{
    copilot_settings_section(&client,"外观");
    g_assert_true(copilot_settings_apply_theme(&client,"light"));
    GtkWidget *control=g_object_get_data(G_OBJECT(page),"presentation.appearance.controls");
    GtkComboBox *style=GTK_COMBO_BOX(combo_in(control));
    g_assert_cmpstr(gtk_combo_box_get_active_id(style),==,"light");
    if(busy){
        client.busy=TRUE;copilot_chat_refresh(&client);
        check(!gtk_widget_is_sensitive(GTK_WIDGET(style)),"忙时仍允许主题选择");
    }else fail_theme=TRUE;
    /* 模拟切入忙状态前已排队的变更，也必须恢复界面。 */
    g_assert_true(gtk_combo_box_set_active_id(style,"dark"));
    client.busy=FALSE;copilot_chat_refresh(&client);
    g_autofree gchar *saved=copilot_pref_read(&client,"theme");
    gboolean dark=FALSE;
    g_object_get(gtk_widget_get_settings(page),"gtk-application-prefer-dark-theme",&dark,NULL);
    check(gtk_widget_is_sensitive(GTK_WIDGET(style))&&!g_strcmp0(gtk_combo_box_get_active_id(style),"light")&&
          !g_strcmp0(saved,"light")&&!dark,"实际主题、已存值和显示的主题不一致");
    check(!fail_theme&&(busy?!*status():hits==1&&strstr(status(),"未能写入")),"失败后未正确显示或恢复状态");
    g_assert_true(gtk_combo_box_set_active_id(style,"dark"));
    g_autofree gchar *changed=copilot_pref_read(&client,"theme");
    check(!g_strcmp0(changed,"dark")&&!strstr(status(),"未能写入"),"忙时恢复后无法保存主题或仍残留错误");
}
static void popdown(gboolean direct)
{
    gtk_widget_hide(settings);gtk_window_present(client.window);settle();
    UiJson *before=snapshot();
    for(int i=0;i<6;i++){
        click(widget(chat,"pA · mA"));
        GtkWidget *search=gtk_window_get_focus(client.window);
        g_assert_true(GTK_IS_SEARCH_ENTRY(search));
        GtkWidget *pop=gtk_widget_get_ancestor(search,GTK_TYPE_POPOVER);
        g_assert_nonnull(pop);
        g_object_add_weak_pointer(G_OBJECT(pop),(gpointer *)&pop);
        if(direct)gtk_popover_popdown(GTK_POPOVER(pop));
        else g_signal_emit_by_name(search,"stop-search");
        gint64 end=g_get_monotonic_time()+3*G_TIME_SPAN_SECOND;
        while(pop&&g_get_monotonic_time()<end){g_main_context_iteration(NULL,FALSE);g_usleep(500);}
        g_assert_null(pop);
    }
    UiJson *after=snapshot();
    check(!requests&&!saves&&json_object_equal(before,after),"浮层关闭引发写入或请求");
    json_object_put(before);json_object_put(after);
    draft_is("A","pending");draft_is("B","private");
}

int main(int argc,char **argv)
{
    gtk_init(&argc,&argv);g_assert_cmpint(argc,==,2);mode=scenario=argv[1];
    if(!strcmp(mode,"account")||!strcmp(mode,"account-route")||!strcmp(mode,"account-auth"))account_probe();
    else if(!strcmp(mode,"command-name")||!strcmp(mode,"command-hide"))command_probe(!strcmp(mode,"command-hide"));
    else if(!strcmp(mode,"session")||!strcmp(mode,"draft"))session_probe(!strcmp(mode,"draft"));
    else{
        setup();settle();
        if(!strcmp(mode,"options"))options();
        else if(!strcmp(mode,"kimi-rotate")||!strcmp(mode,"chatgpt-rotate")||
                !strcmp(mode,"deepseek-rotate"))linked_account_probe();
        else if(!strcmp(mode,"route-auth"))auth_route();
        else if(!strcmp(mode,"identity-buttons"))identity_buttons();
        else if(!strcmp(mode,"identity-row"))identities();
        else if(!strcmp(mode,"theme-busy")||!strcmp(mode,"theme-error"))theme(!strcmp(mode,"theme-busy"));
        else if(!strcmp(mode,"popdown")||!strcmp(mode,"stop-search"))popdown(!strcmp(mode,"popdown"));
        else if(!strcmp(mode,"pages-close")||!strcmp(mode,"pages-edit"))pages_probe(!strcmp(mode,"pages-edit"));
        else if(!strcmp(mode,"ghost"))ghost();
        else if(!strcmp(mode,"renamed-choice"))renamed_choice();
        else if(!strcmp(mode,"route")||!strcmp(mode,"route-cancel")||
                !strcmp(mode,"provider-close")||!strcmp(mode,"model-close")||
                !strcmp(mode,"route-retry")||!strcmp(mode,"provider-retry")||
                !strcmp(mode,"provider-retry-stale"))run_form(mode);
        else g_error("未知场景 %s",mode);
        teardown();
    }
    check(!models,"发生模型调用");
    g_print("%s %s saves=%d reads=%d faults=%d model_calls=%d\n",
        failures?"FAIL":"PASS",mode,saves,requests,hits,models);
    return failures?1:0;
}
