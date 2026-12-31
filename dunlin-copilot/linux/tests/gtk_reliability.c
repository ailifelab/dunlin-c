/* 使用真实 GTK 控件、配置写者与窗口切换逻辑。只在链接边界注入指定错误和合成回合。 */
#define main gtk_product_entry
#include "../main.c"
#undef main

static LinuxClient client;
static GtkWidget *page,*chat,*settings;
static gboolean fail_get,fail_list,fail_draft;
static int failures,hits,lists,saves,defaults,models,identity_calls,stops;
static const char *scenario;

static void check(gboolean ok,const char *why)
{
    if(!ok){g_printerr("FAIL %s\n",why);failures++;}
}

char *__real_dc_workspace_request(dc_store *,const char *);
char *__wrap_dc_workspace_request(dc_store *store,const char *wire)
{
    UiJson *r=json_tokener_parse(wire);
    const char *op=ui_text(r,"op");
    gboolean fail=FALSE;
    if(!strcmp(op,"config.list")){lists++;if(fail_list){fail_list=FALSE;fail=TRUE;}}
    if(!strcmp(op,"config.save"))saves++;
    if(!strcmp(op,"permissions.default.get"))defaults++;
    if(fail_get&&!strcmp(op,"permissions.get")){fail_get=FALSE;fail=TRUE;}
    if(fail_draft&&!strcmp(op,"chats.update")&&!strcmp(ui_text(r,"field"),"draft")){
        fail_draft=FALSE;fail=TRUE;
    }
    json_object_put(r);
    if(fail){hits++;return strdup("{\"ok\":false,\"error\":\"storage_error\"}");}
    return __real_dc_workspace_request(store,wire);
}

char *__wrap_dc_identity_request(dc_identity_catalog *catalog,const char *wire)
{
    (void)catalog;(void)wire;identity_calls++;
    return strdup("{\"ok\":false,\"error\":\"fixture_stop\"}");
}
void __wrap_copilot_native_start(LinuxClient *c){(void)c;}
char *__real_dc_extensions_call(dc_store *,const char *,const dc_hooks *);
char *__wrap_dc_extensions_call(dc_store *s,const char *wire,const dc_hooks *hooks)
{
    if(strstr(wire,"extensions.quiesce")){
        stops++;
        return strdup("{\"ok\":true}");
    }
    return __real_dc_extensions_call(s,wire,hooks);
}
char *__wrap_copilot_run_message(LinuxClient *c,const char *id,const char *cfg,const char *input,
    const dc_hooks *hooks,const char *secret,const char *draft,int *committed,const char *knowledge)
{
    (void)c;(void)cfg;(void)hooks;(void)draft;(void)knowledge;
    g_assert_cmpstr(id,==,"A");g_assert_cmpstr(input,==,"pending");g_assert_true(!secret||!*secret);
    g_atomic_int_inc(&models);
    *committed=0;
    return strdup("{\"status\":\"completed\",\"text\":\"synthetic\"}");
}
char *__wrap_dc_list_models(const char *cfg,const char *key,const dc_hooks *hooks)
{
    (void)cfg;(void)key;(void)hooks;
    g_error("本组回归禁止目录网络请求");
    return NULL;
}

static GtkWidget *lookup_widget(GtkWidget *root,const char *name,const char *id)
{
    if(GTK_IS_BUTTON(root)&&!g_strcmp0(name,gtk_button_get_label(GTK_BUTTON(root)))&&
       (!id||!g_strcmp0(id,g_object_get_data(G_OBJECT(root),"row-id"))))return root;
    if(!id&&(!g_strcmp0(gtk_widget_get_name(root),name)||
       ((GTK_IS_ENTRY(root)||GTK_IS_COMBO_BOX(root))&&
       !g_strcmp0(atk_object_get_name(gtk_widget_get_accessible(root)),name))))return root;
    if(!GTK_IS_CONTAINER(root))return NULL;
    GList *list=gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *result=NULL;
    for(GList *p=list;p&&!result;p=p->next)result=lookup_widget(p->data,name,id);
    g_list_free(list);return result;
}

static gboolean has_label(GtkWidget *root,const char *needle)
{
    if(GTK_IS_LABEL(root)&&strstr(gtk_label_get_text(GTK_LABEL(root)),needle))return TRUE;
    if(!GTK_IS_CONTAINER(root))return FALSE;
    GList *list=gtk_container_get_children(GTK_CONTAINER(root));
    gboolean found=FALSE;
    for(GList *p=list;p&&!found;p=p->next)found=has_label(p->data,needle);
    g_list_free(list);return found;
}

static GtkWidget *widget(GtkWidget *root,const char *name)
{
    GtkWidget *w=lookup_widget(root,name,NULL);
    if(!w)g_error("控件缺失 %s",name);
    return w;
}

static GtkWidget *row_button(const char *name,const char *id)
{
    GtkWidget *button=lookup_widget(page,name,id);
    g_assert_nonnull(button);
    return button;
}
static void click(GtkWidget *button){gtk_button_clicked(GTK_BUTTON(button));}

static GtkWidget *dialog_named(const char *title)
{
    GList *list=gtk_window_list_toplevels();
    GtkWidget *found=NULL;
    for(GList *p=list;p;p=p->next){
        if(!GTK_IS_DIALOG(p->data)||!gtk_widget_get_visible(p->data))continue;
        if(title?!g_strcmp0(gtk_window_get_title(p->data),title):GTK_IS_MESSAGE_DIALOG(p->data)){
            found=p->data;break;
        }
    }
    g_list_free(list);return found;
}

static UiJson *snapshot(void)
{
    UiJson *value=ui_call(&client,UI_WORKSPACE,ui_op("config.list"));
    g_assert_nonnull(value);return value;
}

static void draft_is(const char *id,const char *expected)
{
    UiJson *q=ui_op("chats.metadata");ui_string(q,"id",id);
    UiJson *value=ui_call(&client,UI_WORKSPACE,q);
    g_assert_nonnull(value);
    check(!strcmp(ui_text(value,"draft"),expected),"聊天草稿未按原目标保存");
    json_object_put(value);
}

static void setup(void)
{
    LinuxClient *c=&client;
    c->data_dir=g_dir_make_tmp("gtk-round-XXXXXX",NULL);
    g_assert_nonnull(c->data_dir);
    c->store=dc_open(c->data_dir);g_assert_nonnull(c->store);
    g_mutex_init(&c->lock);
    c->index_cancel=g_cancellable_new();
    UiJson *seed=json_tokener_parse("{\"op\":\"config.save\",\"revision\":0,\"providers\":[],\"models\":[]}");
    for(int i=0;i<2;i++){
        const char *p=i?"pB":"pA",*m=i?"mB":"mA",*id=i?"B":"A";
        UiJson *provider=json_tokener_parse("{\"endpoint\":\"http://127.0.0.1:9/v1\",\"protocolName\":\"chat\",\"authentication\":\"none\"}");
        ui_string(provider,"id",p);ui_string(provider,"name",p);
        json_object_array_add(ui_get(seed,"providers"),provider);
        UiJson *model=json_tokener_parse("{\"endpoint\":\"http://127.0.0.1:9/v1\",\"protocolName\":\"chat\",\"authentication\":\"none\","
            "\"contextLimit\":8192,\"maxOutput\":256,\"reasoningCapabilities\":[\"levels\"],\"chatVisible\":true}");
        ui_string(model,"id",m);ui_string(model,"providerID",p);ui_string(model,"name",m);ui_string(model,"model",m);
        json_object_array_add(ui_get(seed,"models"),model);
        g_assert_true(dc_add_chat(c->store,id,id,""));
    }
    UiJson *saved=ui_call(c,UI_WORKSPACE,seed);
    g_assert_nonnull(saved);json_object_put(saved);
    for(int i=0;i<4;i++){
        UiJson *q=ui_op("chats.update");
        ui_string(q,"id",i%2?"B":"A");ui_string(q,"field",i<2?"model":"draft");
        ui_string(q,"value",i<2?"mA":i==2?"pending":"private");
        UiJson *result=ui_call(c,UI_WORKSPACE,q);g_assert_nonnull(result);json_object_put(result);
    }
    c->chat_id=g_strdup("A");c->model_id=g_strdup("mA");
    c->window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));
    c->status=g_object_ref_sink(gtk_label_new(""));
    chat=copilot_chat_new(c);
    gtk_container_add(GTK_CONTAINER(c->window),chat);gtk_widget_show_all(GTK_WIDGET(c->window));
    copilot_chat_refresh(c);
    settings=gtk_window_new(GTK_WINDOW_TOPLEVEL);
    page=copilot_settings_new(c);
    gtk_container_add(GTK_CONTAINER(settings),page);
    gtk_widget_show_all(settings);
    copilot_settings_section(c,"模型");
    g_assert_true(gtk_widget_is_sensitive(widget(chat,"发送")));
    g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget(page,"mA"))));
    lists=saves=defaults=0;
}

static void teardown(void)
{
    if(settings)gtk_widget_destroy(settings);
    if(client.window)gtk_widget_destroy(GTK_WIDGET(client.window));
    g_clear_object(&client.status);
    g_object_unref(client.index_cancel);
    dc_close(client.store);
    g_mutex_clear(&client.lock);
    g_free(client.pending_identity);
    g_free(client.chat_id);g_free(client.model_id);g_free(client.project_id);g_free(client.data_dir);
}

#ifndef DUNLIN_GTK_FIXTURE_ONLY
/* 工作线程持锁等待界面交回控制权。超时只用于让故障版本退出，不能用耗时阈值代替断言。 */
static GAsyncQueue *locked,*released;
static gpointer hold_writer(gpointer data)
{
    (void)data;
    g_mutex_lock(&client.lock);
    g_async_queue_push(locked,GINT_TO_POINTER(1));
    gpointer done=g_async_queue_timeout_pop(released,2*G_TIME_SPAN_SECOND);
    g_mutex_unlock(&client.lock);
    return done;
}

static gboolean cancel_edit(gpointer data)
{
    GtkWidget *editor=dialog_named("编辑服务商");g_assert_nonnull(editor);
    *(gboolean *)data=TRUE;
    gtk_dialog_response(GTK_DIALOG(editor),GTK_RESPONSE_CANCEL);
    return G_SOURCE_REMOVE;
}

static void editor_lock(void)
{
    copilot_settings_section(&client,"服务商");
    GtkWidget *button=row_button("编辑","pA");
    client.busy=TRUE;
    locked=g_async_queue_new();released=g_async_queue_new();
    GThread *worker=g_thread_new("test-writer",hold_writer,NULL);
    g_async_queue_pop(locked);lists=0;
    click(button);
    g_async_queue_push(released,GINT_TO_POINTER(1));
    check(g_thread_join(worker)!=NULL,"编辑等待模型持有的锁");
    g_async_queue_unref(locked);g_async_queue_unref(released);
    check(lists==0,"忙时不读取配置");
    check(has_label(page,"运行"),"忙时编辑缺少说明");
    g_print("busy_lists=%d ",lists);
    client.busy=FALSE;lists=0;
    gboolean shown=FALSE;
    g_idle_add(cancel_edit,&shown);
    click(button);
    check(shown&&lists==1&&!saves,"普通服务商编辑只读取一次配置，取消不保存");
    g_print("idle_lists=%d\n",lists);
}

static void group_change(gboolean busy)
{
    GtkComboBox *group=GTK_COMBO_BOX(widget(page,"Configuration provider"));
    g_assert_cmpstr(gtk_combo_box_get_active_id(group),==,"pA");
    client.busy=busy;fail_list=!busy;
    g_assert_true(gtk_combo_box_set_active_id(group,"pB"));
    check(!g_strcmp0(gtk_combo_box_get_active_id(group),"pA"),"切换失败未还原原服务商");
    check(hits==(busy?0:1),"读取失败注入次数不正确");
    client.busy=FALSE;
    check(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(widget(page,"mA"))),"原勾选丢失");
    click(widget(page,"保存选择"));
    UiJson *after=snapshot(),*rows=ui_get(after,"models");
    for(int i=0;i<2;i++){
        UiJson *m=json_object_array_get_idx(rows,i);
        gboolean active=json_object_get_boolean(ui_get(m,"chatVisible"));
        g_print("%s visible=%d\n",ui_text(m,"id"),active);
        check(active,"误隐藏其它服务商的模型");
    }
    json_object_put(after);
    check(saves==1,"应仅提交确认保存的一次选择");
    g_assert_true(gtk_combo_box_set_active_id(group,"pB"));
    check(lookup_widget(page,"mB",NULL)!=NULL&&!lookup_widget(page,"mA",NULL),"恢复后服务商与列表不一致");
}

typedef struct {UiJson *before;gint response;gboolean shown;} Preview;
static gboolean answer_preview(gpointer data)
{
    Preview *p=data;GtkWidget *dialog=dialog_named(NULL);
    g_assert_nonnull(dialog);
    g_assert_true(has_label(dialog,"确认下一轮模型"));
    UiJson *current=snapshot();
    check(json_object_equal(current,p->before),"确认前已写入全局模型参数");
    check(has_label(dialog,"思考强度"),"预览未说明默认思考强度变化");
    json_object_put(current);p->shown=TRUE;
    gtk_dialog_response(GTK_DIALOG(dialog),p->response);
    return G_SOURCE_REMOVE;
}

static void same_model(void)
{
    Preview p={snapshot(),GTK_RESPONSE_CANCEL,FALSE};
    gint64 revision=json_object_get_int64(ui_get(p.before,"revision"));
    g_idle_add(answer_preview,&p);
    copilot_settings_choose_model(&client,"mA","high",revision);
    g_assert_true(p.shown);
    UiJson *after=snapshot();
    check(json_object_equal(after,p.before)&&!saves,"取消后配置或版本已变");
    json_object_put(after);
    draft_is("A","pending");draft_is("B","private");
    if(!failures){
        p.response=GTK_RESPONSE_ACCEPT;p.shown=FALSE;
        g_idle_add(answer_preview,&p);
        copilot_settings_choose_model(&client,"mA","high",revision);
        g_assert_true(p.shown);
        after=snapshot();
        ui_string(json_object_array_get_idx(ui_get(p.before,"models"),0),"reasoningEffort","high");
        json_object_object_add(p.before,"revision",json_object_new_int64(revision+1));
        check(json_object_equal(after,p.before)&&!saves,"确认应走共享事务且只更新一次目标参数");
        draft_is("A","pending");draft_is("B","private");
        json_object_put(after);
    }
    json_object_put(p.before);
}

static void choose_full(void)
{
    GtkComboBox *mode=GTK_COMBO_BOX(widget(chat,"permissions.mode"));
    g_assert_true(gtk_combo_box_set_active_id(mode,"full-access"));
    g_assert_cmpstr(gtk_combo_box_get_active_id(mode),==,"full-access");
}

static void protection(void)
{
    choose_full();
    fail_get=TRUE;
    copilot_chat_refresh(&client);
    GtkComboBox *mode=GTK_COMBO_BOX(widget(chat,"permissions.mode"));
    GtkWidget *send=widget(chat,"发送"),*retry=widget(chat,"重新加载对话");
    check(hits==1,"未触发权限读取错误");
    check(!gtk_combo_box_get_active_id(mode),"权限读取失败时显示了未经确认的权限");
    check(!gtk_widget_is_sensitive(GTK_WIDGET(mode))&&!gtk_widget_is_sensitive(send),"未知权限下允许发送");
    check(!gtk_widget_is_sensitive(widget(chat,"计划模式")),"权限未读回时仍能更改计划模式");
    check(gtk_widget_get_visible(gtk_widget_get_parent(retry))&&has_label(chat,"权限"),"权限失败时没有重读入口");
    click(retry);
    check(!g_strcmp0(gtk_combo_box_get_active_id(mode),"full-access")&&gtk_widget_is_sensitive(send),"重读未恢复原权限和发送能力");
    check(gtk_widget_is_sensitive(widget(chat,"计划模式")),"重读未恢复可用的聊天选项");
    draft_is("A","pending");draft_is("B","private");
}

static void reopen_settings(void)
{
    /* 部分 GTK 独立宿主销毁设置页而保留聊天窗口，不能让状态回调继续借用已销毁控件。 */
    gtk_widget_destroy(settings);
    settings=NULL;
    check(!g_object_get_data(G_OBJECT(client.window),"dunlin-settings"),"设置页销毁后仍注册了旧控制器");
    if(failures)return;
    choose_full();
    check(!defaults,"没有设置页时不应读取默认权限");
    settings=gtk_window_new(GTK_WINDOW_TOPLEVEL);
    page=copilot_settings_new(&client);
    gtk_container_add(GTK_CONTAINER(settings),page);
    gtk_widget_show_all(settings);
    copilot_settings_section(&client,"通用");
    GtkWidget *reset=widget(page,"settings.permission.reset");
    check(has_label(gtk_widget_get_parent(reset),"完全访问")&&gtk_widget_is_sensitive(reset),"重建设置页未显示真实默认权限");
    click(reset);
    check(!gtk_widget_is_sensitive(reset),"重建后的恢复按钮无效");
}

static void close_failure(gboolean closing)
{
    GtkTextBuffer *buf=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(chat,"chat-input")));
    gtk_text_buffer_set_text(buf,"last input",-1);
    fail_draft=TRUE;
    GtkWindow *window=client.window;
    GtkWidget *status=client.status;
    client.closing=closing;
    if(!closing)client.pending_identity=g_strdup("other");
    transition(&client);
    gint64 deadline=g_get_monotonic_time()+3*G_TIME_SPAN_SECOND;
    while(client.transition&&g_get_monotonic_time()<deadline){
        g_main_context_iteration(NULL,FALSE);g_usleep(1000);
    }
    check(hits==1&&!client.transition,"最后保存失败时应退出切换流程");
    check(!client.closing&&!client.pending_identity&&!g_atomic_int_get(&client.service_cancel),"界面仍停留在关闭或取消状态");
    check(!stops&&!identity_calls&&client.window==window,"草稿失败后仍关闭窗口、停止扩展或尝试切换身份");
    if(!client.window){g_object_unref(status);return;}
    GtkTextIter a,z;
    gtk_text_buffer_get_bounds(buf,&a,&z);
    g_autofree char *text=gtk_text_buffer_get_text(buf,&a,&z,FALSE);
    check(!strcmp(text,"last input")&&gtk_widget_is_sensitive(widget(chat,"chat-input")),"最后输入丢失或不能编辑");
    click(widget(chat,"重新加载对话"));
    draft_is("A","last input");draft_is("B","private");
    if(!failures&&closing){
        client.closing=TRUE;
        g_assert_false(finish_transition(&client));
        check(!client.window&&stops==1,"保存成功后无法正常关闭");
        g_object_unref(status);
    }
}

static void permission_settings(void)
{
    copilot_settings_section(&client,"通用");
    GtkWidget *reset=widget(page,"settings.permission.reset"),*line=gtk_widget_get_parent(reset);
    choose_full();
    check(has_label(line,"完全访问")&&gtk_widget_is_sensitive(reset),"选中权限后通用页仍为旧默认值");
    copilot_settings_section(&client,"通用");
    g_assert_true(gtk_widget_is_sensitive(reset));
    int queries=defaults;
    click(widget(chat,"发送"));
    g_assert_true(client.busy);
    check(!gtk_widget_is_sensitive(reset)&&has_label(line,"回合结束"),"开始运行后仍显示可恢复的旧值");
    check(!gtk_widget_is_sensitive(widget(page,"Configuration provider"))&&!gtk_widget_is_sensitive(widget(page,"保存选择")),"忙时模型页仍可切换或保存");
    gtk_widget_hide(settings);
    copilot_settings_section(&client,"通用");gtk_widget_show(settings);
    check(!gtk_widget_is_sensitive(reset)&&has_label(line,"回合结束")&&queries==defaults,"忙时重开未正确禁用或读取了写者");
    /* 刷新忙时偏好会将页面切到等待状态。完成后不切页，检查能否自动恢复。 */
    copilot_settings_refresh(&client);
    check(!gtk_widget_is_sensitive(reset)&&has_label(line,"回合结束")&&queries==defaults,"等待状态不正确");
    gint64 until=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND;
    while(client.busy&&g_get_monotonic_time()<until){g_main_context_iteration(NULL,FALSE);g_usleep(1000);}
    g_assert_false(client.busy);
    check(gtk_widget_is_sensitive(reset)&&has_label(line,"完全访问"),"回合结束后仍停留在等待状态");
    check(gtk_widget_is_sensitive(widget(page,"Configuration provider"))&&gtk_widget_is_sensitive(widget(page,"保存选择")),"回合结束后模型页不可用");
    click(reset);
    check(!gtk_widget_is_sensitive(reset)&&has_label(line,"请求批准"),"重置后的默认权限错误");
    copilot_settings_section(&client,"通用");
    check(!gtk_widget_is_sensitive(reset)&&has_label(line,"请求批准"),"重开通用后恢复失效");
    check(!g_strcmp0(gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget(chat,"permissions.mode"))),"full-access"),"恢复默认改动了当前聊天");
    for(int i=0;i<2;i++){
        UiJson *r=ui_op("permissions.get");ui_string(r,"chat",i?"B":"A");
        UiJson *current=ui_call(&client,UI_WORKSPACE,r);
        check(!strcmp(ui_text(current,"mode"),i?"request":"full-access"),"已有聊天的持久化权限被改写");
        json_object_put(current);
    }
}

typedef struct {
    const char *title,*field,*value;
    gboolean busy;
    guint step,source;
    GtkWidget *dialog;
} Form;
static gboolean drive_form(gpointer data)
{
    Form *f=data;
    GtkWidget *d=dialog_named(f->title);
    g_assert_nonnull(d);
    GtkWidget *field=widget(d,f->field);
    if(!f->step){
        f->dialog=d;f->step++;
        gtk_entry_set_text(GTK_ENTRY(field),f->busy?f->value:"");
        client.busy=f->busy;
        gtk_dialog_response(GTK_DIALOG(d),GTK_RESPONSE_ACCEPT);
        return G_SOURCE_CONTINUE;
    }
    g_assert_true(d==f->dialog);
    if(f->busy){
        check(!strcmp(gtk_entry_get_text(GTK_ENTRY(field)),f->value)&&saves==0,"忙时丢失输入或写入了配置");
        check(has_label(d,"回合结束"),"编辑窗缺少忙时提示");
        client.busy=FALSE;
        gtk_dialog_response(GTK_DIALOG(d),GTK_RESPONSE_ACCEPT);
    }else{
        check(has_label(d,"请填写"),"空字段没有提示");
        gtk_entry_set_text(GTK_ENTRY(field),f->value);
        check(!has_label(d,"请填写"),"补齐输入后错误仍显示");
        gtk_dialog_response(GTK_DIALOG(d),GTK_RESPONSE_CANCEL);
    }
    f->step++;return G_SOURCE_REMOVE;
}

static void editor_state(gboolean provider,gboolean busy)
{
    Form f={.title=provider?"编辑服务商":"编辑模型",.field=provider?"名称":busy?"显示名称":"模型 ID",
            .value=provider?"renamed provider":busy?"renamed model":"mA",.busy=busy};
    copilot_settings_section(&client,provider?"服务商":"模型");
    UiJson *before=snapshot();
    f.source=g_idle_add(drive_form,&f);
    click(row_button(provider?"编辑":"参数…",provider?"pA":"mA"));
    if(f.step<2)g_source_remove(f.source);
    client.busy=FALSE;
    check(f.step==2,"保存时进入忙状态直接销毁了编辑窗");
    UiJson *after=snapshot();
    if(busy){
        UiJson *row=json_object_array_get_idx(ui_get(before,provider?"providers":"models"),0);
        ui_string(row,"name",f.value);
        gint64 revision=json_object_get_int64(ui_get(before,"revision"));
        json_object_object_add(before,"revision",json_object_new_int64(revision+1));
    }
    check(saves==(busy?1:0)&&json_object_equal(before,after),"取消或重试后持久化内容不正确");
    json_object_put(before);json_object_put(after);
}

int main(int argc,char **argv)
{
    gtk_init(&argc,&argv);g_assert_cmpint(argc,==,2);
    scenario=argv[1];setup();
    if(!strcmp(scenario,"editor-lock"))editor_lock();
    else if(!strcmp(scenario,"group-busy"))group_change(TRUE);
    else if(!strcmp(scenario,"group-read"))group_change(FALSE);
    else if(!strcmp(scenario,"same-model"))same_model();
    else if(!strcmp(scenario,"permission-read"))protection();
    else if(!strcmp(scenario,"close"))close_failure(TRUE);
    else if(!strcmp(scenario,"identity"))close_failure(FALSE);
    else if(!strcmp(scenario,"permission-busy"))permission_settings();
    else if(!strcmp(scenario,"settings-reopen"))reopen_settings();
    else if(!strcmp(scenario,"provider-busy"))editor_state(TRUE,TRUE);
    else if(!strcmp(scenario,"model-busy"))editor_state(FALSE,TRUE);
    else if(!strcmp(scenario,"provider-error"))editor_state(TRUE,FALSE);
    else if(!strcmp(scenario,"model-error"))editor_state(FALSE,FALSE);
    else g_error("未知场景 %s",scenario);
    check(models==(!strcmp(scenario,"permission-busy")?1:0),"发生非预期模型请求");
    g_print("%s %s hits=%d lists=%d saves=%d defaults=%d models=%d stops=%d identities=%d\n",
            failures?"FAIL":"PASS",scenario,hits,lists,saves,defaults,models,stops,identity_calls);
    teardown();
    return failures?1:0;
}
#endif
