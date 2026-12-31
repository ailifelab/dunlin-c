/* 使用产品账号窗口和模型参数窗口。仅替换受控身份下的钥匙串读操作，禁止写密钥和联机。 */
#define DUNLIN_GTK_FIXTURE_ONLY
#include "gtk_reliability.c"
#include "../deepseek.h"
#include "dunlin/native_vault_linux.h"
#include <time.h>

static const char *kind,*provider,*title;
static gint epoch,loads;
static gboolean mixed,seen;

int __wrap_dc_linux_vault_load(void *raw,const char *id,char **secret)
{
    dc_linux_vault *vault=raw;
    g_assert_cmpstr(vault->directory,==,client.data_dir);
    g_assert_cmpstr(vault->service,==,"org.dunlin.Copilot.Provider");
    g_autofree char *hash=g_compute_checksum_for_string(G_CHECKSUM_SHA256,client.data_dir,-1);
    g_autofree char *key=g_strdup_printf("plan-%s-%.28s",kind,hash);
    g_assert_cmpstr(id,==,key);
    int version=g_atomic_int_get(&epoch);
    *secret=g_strdup_printf("{\"generation\":\"v%d-rotation-fixture\",\"scope\":\"chatgpt.tokens.use.direct\","
                            "\"access_token\":\"offline-%d\",\"expires_at\":%lld}",version,version,(long long)time(NULL)+3600);
    g_atomic_int_inc(&loads);
    return 1;
}

int __wrap_dc_linux_vault_save(void *raw,const char *id,const char *secret)
{
    (void)raw;(void)id;(void)secret;
    g_error("换代夹具禁止写入或删除密钥");
}

char *__wrap_copilot_account_models(const char *directory,const char *auth,const char *reference)
{
    (void)directory;(void)auth;(void)reference;
    g_error("换代夹具禁止发起目录请求");
}

static void wait_enabled(GtkWidget *button)
{
    gint64 deadline=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND;
    while(!gtk_widget_is_sensitive(button)&&g_get_monotonic_time()<deadline){
        g_main_context_iteration(NULL,FALSE);g_usleep(500);
    }
    g_assert_true(gtk_widget_is_sensitive(button));
}

static void wait_closed(int initial)
{
    /* 关闭后仍有异步取消回调读取合成账号。等它释放原身份再继续。 */
    gint64 deadline=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND;
    while(g_atomic_int_get(&loads)==initial&&g_get_monotonic_time()<deadline){
        g_main_context_iteration(NULL,FALSE);g_usleep(500);
    }
    g_assert_cmpint(g_atomic_int_get(&loads),>,initial);
    g_assert_null(dialog_named(title));g_assert_null(dialog_named("更换账号凭据"));
}

static GtkWidget *open_account(void)
{
    if(!strcmp(kind,"kimi"))copilot_kimi_open(NULL,&client);else copilot_chatgpt_open(NULL,&client);
    GtkWidget *dialog=dialog_named(title);g_assert_nonnull(dialog);
    wait_enabled(widget(dialog,"保存账号连接"));
    return dialog;
}

static UiJson *read_disk(void)
{
    UiJson *disk=ui_call(&client,UI_READ,ui_op("config.list")),*actual=snapshot();
    g_assert_nonnull(disk);
    g_assert_true(json_object_equal(actual,disk));json_object_put(actual);
    return disk;
}

static void unchanged(UiJson *expected)
{
    UiJson *disk=read_disk();
    g_assert_true(json_object_equal(expected,disk));json_object_put(disk);
}

static UiJson *add_profile(UiJson *reg,UiJson *route,const char *id)
{
    UiJson *m=NULL;g_assert_cmpint(json_object_deep_copy(route,&m,NULL),==,0);
    ui_string(m,"id",id);ui_string(m,"name",id);ui_string(m,"model",id);ui_string(m,"providerID",provider);
    json_object_object_add(m,"maxOutput",json_object_new_int(256));
    json_object_object_add(m,"chatVisible",json_object_new_boolean(TRUE));
    json_object_array_add(ui_get(reg,"models"),m);
    return m;
}

static void commit(UiJson *reg)
{
    ui_string(reg,"op","config.save");
    UiJson *result=ui_call(&client,UI_WORKSPACE,reg);g_assert_nonnull(result);json_object_put(result);
}

static UiJson *expected_conflict;
static gboolean respond(gpointer arg)
{
    int response=GPOINTER_TO_INT(arg);
    GtkWidget *dialog=dialog_named("更换账号凭据");
    g_assert_nonnull(dialog);
    g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(dialog))==GTK_WINDOW(dialog_named(title)));
    GtkWidget *cancel=gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);
    g_assert_true(gtk_window_get_default_widget(GTK_WINDOW(dialog))==cancel);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(dialog))==cancel);
    g_assert_true(has_label(dialog,"来源未确认"));
    g_assert_true(has_label(dialog,"核对账号和套餐"));
    g_assert_true(has_label(dialog,"无法恢复旧登录"));
    GtkTextBuffer *buf=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog,"account-rotation-details")));
    GtkTextIter start,end;gtk_text_buffer_get_bounds(buf,&start,&end);
    g_autofree char *details=gtk_text_buffer_get_text(buf,&start,&end,FALSE);
    g_assert_nonnull(strstr(details,"仅本地"));
    g_assert_nonnull(strstr(details,"上下文上限 8192（来源未确认）"));
    g_assert_null(strstr(details,"offline-"));g_assert_null(strstr(details,"plan-"));
    g_assert_true((strstr(details,"目录声明")!=NULL)==mixed);
    g_assert_null(strstr(details,"7168"));g_assert_null(strstr(details,"6144"));
    g_assert_cmpint(saves,==,0);
    seen=TRUE;
    if(response==GTK_RESPONSE_CLOSE){
        gtk_dialog_response(GTK_DIALOG(dialog_named(title)),GTK_RESPONSE_CLOSE);
        return G_SOURCE_REMOVE;
    }
    if(response==1){
        /* 通过同一个配置写者在确认期间执行另一项真实编辑，故意使旧窗口过期。 */
        UiJson *reg=snapshot();
        ui_string(json_object_array_get_idx(ui_get(reg,"providers"),0),"name","edited-elsewhere");
        commit(reg);expected_conflict=read_disk();response=GTK_RESPONSE_APPLY;
    }else if(response==2){
        client.pending_identity=g_strdup("other");response=GTK_RESPONSE_APPLY;
    }
    click(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),response));
    return G_SOURCE_REMOVE;
}

static void press(GtkWidget *apply,int response)
{
    saves=0;seen=FALSE;
    g_idle_add(respond,GINT_TO_POINTER(response));
    click(apply);g_assert_true(seen);
}

static gboolean inspect_editor(gpointer unused)
{
    (void)unused;
    GtkWidget *editor=dialog_named("编辑模型");g_assert_nonnull(editor);
    g_assert_true(has_label(editor,"本地预算上限 8192（来源未确认）"));
    g_assert_cmpint(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(widget(editor,"已确认的上下文上限"))),==,0);
    gtk_dialog_response(GTK_DIALOG(editor),GTK_RESPONSE_CANCEL);
    seen=TRUE;return G_SOURCE_REMOVE;
}

static void check_wire(const char *reference,int version,int window,int output)
{
    gchar *secret=NULL;
    g_autofree gchar *wire=copilot_model_config_for_id(&client,"local",&secret);
    g_assert_nonnull(wire);
    g_autofree gchar *expected=g_strdup_printf("offline-%d",version);
    g_assert_cmpstr(secret,==,expected);g_free(secret);
    g_assert_null(strstr(wire,"offline-"));
    UiJson *cfg=json_tokener_parse(wire),*policy=ui_get(cfg,"desktop_context");
    g_assert_cmpstr(ui_text(cfg,"desktop_auth"),==,provider);
    g_assert_cmpstr(ui_text(cfg,"desktop_credential_id"),==,reference);
    g_assert_cmpint(json_object_get_int(ui_get(cfg,"desktop_credential_revision")),==,version);
    g_assert_cmpint(json_object_get_int(ui_get(cfg,"max_tokens")),==,output);
    g_assert_nonnull(policy);
    g_assert_cmpint(json_object_get_int(ui_get(policy,"selectedLimit")),==,window);
    g_assert_cmpint(json_object_get_int(ui_get(policy,"deploymentLimit")),==,0);
    g_assert_null(ui_get(cfg,"desktop_context_advice"));
    json_object_put(cfg);
}

int main(int argc,char **argv)
{
    gtk_init(&argc,&argv);g_assert_cmpint(argc,==,3);
    scenario=kind=argv[1];mixed=!strcmp(argv[2],"mixed");
    gboolean kimi=!strcmp(kind,"kimi");
    provider=kimi?"kimi-account":"chatgpt-account";
    title=kimi?"Kimi Code":"ChatGPT / Codex";
    g_atomic_int_set(&epoch,1);
    setup();
    GtkWidget *dialog=open_account();
    GtkWidget *apply=widget(dialog,"保存账号连接"),*refresh=widget(dialog,"检查账号连接");
    click(apply);g_assert_cmpint(saves,==,1);
    UiJson *reg=read_disk(),*p=json_object_array_get_idx(ui_get(reg,"providers"),2);
    g_assert_cmpstr(ui_text(p,"id"),==,provider);
    g_autofree char *old=g_strdup(ui_text(p,"credentialID"));
    /* 早期配置允许没有别名，不能在重存时自动补上而改变路由。 */
    json_object_object_del(p,"routeID");
    UiJson *m=add_profile(reg,p,"local");
    json_object_object_add(m,"contextLimit",json_object_new_int(8192));
    if(mixed){
        UiJson *manual=add_profile(reg,p,"manual"),*catalog=add_profile(reg,p,"catalog");
        ui_string(manual,"contextSource","explicit-deployment");
        json_object_object_add(manual,"deploymentLimit",json_object_new_int(7168));
        json_object_object_add(manual,"contextBudget",json_object_new_int(6144));
        ui_string(catalog,"contextSource","服务模型目录声明");
        json_object_object_add(catalog,"contextLimit",json_object_new_int(16384));
    }
    commit(reg);
    UiJson *before=read_disk();
    saves=0;click(apply);g_assert_cmpint(saves,==,1);
    UiJson *same=read_disk();
    g_assert_true(json_object_equal(ui_get(before,"providers"),ui_get(same,"providers")));
    g_assert_true(json_object_equal(ui_get(before,"models"),ui_get(same,"models")));
    json_object_put(before);
    check_wire(old,1,8192,256);
    g_atomic_int_set(&epoch,2);click(refresh);wait_enabled(apply);
    press(apply,GTK_RESPONSE_CANCEL);g_assert_cmpint(saves,==,0);unchanged(same);
    g_assert_true(has_label(dialog,"已取消更换"));
    /* 已更换登录且取消配置修改时，旧引用不能解析成新凭据。 */
    gchar *secret=NULL;
    g_assert_null(copilot_model_config_for_id(&client,"local",&secret));g_assert_null(secret);
    press(apply,2);g_assert_cmpint(saves,==,0);g_clear_pointer(&client.pending_identity,g_free);unchanged(same);
    g_assert_true(has_label(dialog,"状态已变化"));
    int initial=g_atomic_int_get(&loads);
    press(apply,GTK_RESPONSE_CLOSE);wait_closed(initial);
    g_assert_cmpint(saves,==,0);unchanged(same);
    dialog=open_account();apply=widget(dialog,"保存账号连接");
    press(apply,1);g_assert_cmpint(saves,==,2);unchanged(expected_conflict);
    g_assert_true(has_label(dialog,"配置保存失败"));
    press(apply,GTK_RESPONSE_APPLY);g_assert_cmpint(saves,==,1);
    g_assert_true(has_label(dialog,"尚未核验"));
    UiJson *after=read_disk();
    p=json_object_array_get_idx(ui_get(after,"providers"),2);
    const char *ref=ui_text(p,"credentialID");
    g_assert_cmpstr(ref,!=,old);g_assert_null(ui_get(p,"routeID"));
    g_assert_cmpstr(ui_text(json_object_array_get_idx(ui_get(after,"providers"),0),"name"),==,"edited-elsewhere");
    g_assert_cmpint(json_object_get_int64(ui_get(after,"revision")),==,json_object_get_int64(ui_get(expected_conflict,"revision"))+1);
    m=json_object_array_get_idx(ui_get(after,"models"),2);
    g_assert_cmpint(json_object_get_int(ui_get(m,"contextLimit")),==,8192);
    const char *absent[]={"contextSource","capabilitiesRecord","deploymentCapabilitiesRecord","contextAdviceReceipt","retainLocalContextLimit"};
    for(guint i=0;i<G_N_ELEMENTS(absent);i++)g_assert_null(ui_get(m,absent[i]));
    if(mixed){
        UiJson *manual=json_object_array_get_idx(ui_get(after,"models"),3);
        g_assert_cmpint(json_object_get_int(ui_get(manual,"deploymentLimit")),==,7168);
        g_assert_cmpint(json_object_get_int(ui_get(manual,"contextBudget")),==,6144);
        g_assert_null(ui_get(json_object_array_get_idx(ui_get(after,"models"),4),"contextLimit"));
    }
    check_wire(ref,2,8192,256);
    initial=g_atomic_int_get(&loads);
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);
    wait_closed(initial);
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(widget(page,"Configuration provider")),provider));
    seen=FALSE;g_idle_add(inspect_editor,NULL);click(row_button("参数…","local"));g_assert_true(seen);
    unchanged(after);
    UiJson *caps=json_tokener_parse("{\"op\":\"config.capabilities\",\"id\":\"local\",\"contextLimit\":3072,"
                                  "\"inputLimit\":2048,\"outputLimit\":128,\"source\":\"provider-model-inventory\"}");
    json_object_object_add(caps,"revision",json_object_get(ui_get(after,"revision")));
    UiJson *updated=ui_call(&client,UI_WORKSPACE,caps);g_assert_nonnull(updated);
    check_wire(ref,2,3072,128);
    unchanged(updated);
    /* 达到代次上限时，拒绝换号，不回绕或重复使用最末代引用。 */
    UiJson *maximum=read_disk();
    const char *groups[]={"providers","models"};
    for(guint i=0;i<G_N_ELEMENTS(groups);i++){
        UiJson *rows=ui_get(maximum,groups[i]);
        for(size_t n=0;n<json_object_array_length(rows);n++){
            UiJson *row=json_object_array_get_idx(rows,n);
            if(!strcmp(ui_text(row,i?"providerID":"id"),provider))
                json_object_object_add(row,"credentialRevision",json_object_new_int64(G_MAXINT64));
        }
    }
    commit(maximum);maximum=read_disk();
    g_atomic_int_set(&epoch,3);
    dialog=open_account();saves=0;
    click(widget(dialog,"保存账号连接"));
    g_assert_cmpint(saves,==,0);g_assert_true(has_label(dialog,"凭据版本已达上限"));unchanged(maximum);
    initial=g_atomic_int_get(&loads);
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);
    wait_closed(initial);json_object_put(maximum);
    json_object_put(updated);json_object_put(after);json_object_put(expected_conflict);json_object_put(same);
    g_assert_cmpint(failures,==,0);g_assert_cmpint(models,==,0);
    g_print("PASS GTK %s %s same=identical cancel=no-write stale_ref=denied identity=blocked conflict=preserved "
            "close=no-write overflow=blocked kept=8192 editor=unconfirmed next=3072/128 disk=match model_calls=0\n",kind,argv[2]);
    teardown();
    return 0;
}
