/* 直接检查账号保存入口的无窗和失效边界。复用产品翻译单元以及原夹具的禁止联网和密钥读写守卫。 */
#include "account_guard_support.inc"

static void refused(AccountUI *u,GtkButton *button,UiJson *expected,const char *notice)
{
    add_model(button,u);
    g_assert_cmpint(saves,==,0);
    g_assert_nonnull(strstr(status(),notice));
    UiJson *disk=ui_call(&client,UI_READ,ui_op("config.list"));
    g_assert_true(json_object_equal(expected,disk));json_object_put(disk);
}

static gboolean checked;
static GtkWidget *guard_parent(void)
{
    GtkWidget *dialog=gtk_dialog_new();
    gtk_window_set_transient_for(GTK_WINDOW(dialog),client.window);
    gtk_widget_show_all(dialog);
    return dialog;
}

static gboolean answer_empty(gpointer data)
{
    AccountUI *u=data;
    GtkWidget *dialog=dialog_named("更换账号凭据");
    g_assert_nonnull(dialog);
    g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(dialog))==GTK_WINDOW(u->dialog));
    GtkWidget *cancel=gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);
    g_assert_true(gtk_window_get_default_widget(GTK_WINDOW(dialog))==cancel);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(dialog))==cancel);
    g_assert_null(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY));
    g_assert_true(has_label(dialog,"无法恢复旧登录"));
    g_assert_cmpint(saves,==,0);
    /* 最后确认时重新检查登录，不只在进入保存时检查一次。 */
    u->waiting_browser=TRUE;
    checked=TRUE;
    click(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT));
    return G_SOURCE_REMOVE;
}

static gboolean answer_environment(gpointer unused)
{
    (void)unused;
    GtkWidget *dialog=dialog_named("更换账号凭据");
    g_assert_nonnull(dialog);
    g_assert_null(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY));
    GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog,"account-rotation-details")));
    GtkTextIter start,end;gtk_text_buffer_get_bounds(buffer,&start,&end);
    g_autofree gchar *details=gtk_text_buffer_get_text(buffer,&start,&end,FALSE);
    g_assert_nonnull(strstr(details,"原服务商的密钥环境变量引用"));
    g_assert_nonnull(strstr(details,"原密钥环境变量引用"));
    g_assert_nonnull(strstr(details,"上下文上限 8192"));
    g_assert_null(strstr(details,"OLD_FIXTURE_ONLY"));
    g_assert_null(strstr(details,"guard-old"));
    g_assert_cmpint(saves,==,0);checked=TRUE;
    click(gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT));
    return G_SOURCE_REMOVE;
}

int main(int argc,char **argv)
{
    gtk_init(&argc,&argv);g_assert_cmpint(argc,==,2);
    scenario=mode=argv[1];setup();settle();
    g_assert_nonnull(strstr(account_status_message("plan_authorization_transport_failed"),"无法连接 Kimi"));
    g_assert_nonnull(strstr(account_status_message("plan_authorization_response_invalid"),"未打开登录链接"));
    g_assert_nonnull(strstr(account_status_message("plan_authorization_rejected"),"原连接保留"));
    g_assert_nonnull(strstr(account_status_message("plan_callback_invalid"),"回调未通过校验"));
    dc_plan_vault vault={NULL,__wrap_dc_linux_vault_load,__wrap_dc_linux_vault_save};
    dc_plan_http http={NULL,account_test_http};
    AccountUI u={.refs=1,.client=&client,.directory=client.data_dir,.kind=mode,.status=client.status,
                 .credential="guard-old",.signed_in=TRUE};
    u.plan=dc_plan_account_open(client.data_dir,mode,&vault,&http);
    g_assert_nonnull(u.plan);
    add_model(NULL,&u);
    g_assert_cmpint(saves,==,1);
    u.credential="guard-new";saves=0;
    UiJson *before=snapshot();
    u.dialog=guard_parent();
    g_idle_add(answer_empty,&u);
    refused(&u,NULL,before,"状态已变化");
    g_assert_true(checked);
    gtk_widget_destroy(u.dialog);u.dialog=NULL;u.waiting_browser=FALSE;
    UiJson *p=json_object_array_get_idx(ui_get(before,"providers"),2);
    UiJson *m=json_tokener_parse("{\"id\":\"linked\",\"name\":\"profile\",\"model\":\"local\","
                                "\"contextLimit\":8192,\"maxOutput\":256}");
    ui_string(m,"providerID",account_mode(&u));
    const char *keys[]={"credentialID","credentialRevision","authentication","endpoint","protocolName"};
    for(guint i=0;i<G_N_ELEMENTS(keys);i++)json_object_object_add(m,keys[i],json_object_get(ui_get(p,keys[i])));
    json_object_array_add(ui_get(before,"models"),m);seed_models(before);
    before=snapshot();
    GtkWidget *button=g_object_ref_sink(gtk_button_new());
    refused(&u,GTK_BUTTON(button),before,"账号窗口确认");
    u.waiting_browser=TRUE;refused(&u,NULL,before,"完成或取消网页登录");u.waiting_browser=FALSE;
    u.signed_in=FALSE;refused(&u,NULL,before,"请先检查账号");u.signed_in=TRUE;
    client.busy=TRUE;refused(&u,NULL,before,"任务正在运行");client.busy=FALSE;
    /* 缺少窗口时，任何实际清除都必须拒绝，即使混合了可保留的无来源行。 */
    UiJson *linked=json_object_array_get_idx(ui_get(before,"models"),2),*catalog=NULL;
    g_assert_cmpint(json_object_deep_copy(linked,&catalog,NULL),==,0);
    ui_string(catalog,"id","catalog");ui_string(catalog,"model","catalog");
    ui_string(catalog,"contextSource","服务模型目录声明");
    json_object_array_add(ui_get(before,"models"),catalog);seed_models(before);
    before=snapshot();refused(&u,NULL,before,"账号窗口确认");
    json_object_array_del_idx(ui_get(before,"models"),3,1);
    p=json_object_array_get_idx(ui_get(before,"providers"),2);
    ui_string(p,"keyEnvironment","OLD_FIXTURE_ONLY");
    linked=json_object_array_get_idx(ui_get(before,"models"),2);
    ui_string(linked,"id","environment-linked");ui_string(linked,"keyEnvironment","OLD_FIXTURE_ONLY");
    seed_models(before);before=snapshot();refused(&u,NULL,before,"账号窗口确认");
    g_assert_null(strstr(status(),"OLD_FIXTURE_ONLY"));
    /* 只有用户明确确认清除后，才允许移除旧环境变量并轮换。 */
    u.dialog=guard_parent();checked=FALSE;
    g_idle_add(answer_environment,NULL);add_model(GTK_BUTTON(button),&u);
    g_assert_true(checked);g_assert_cmpint(saves,==,1);
    UiJson *disk=ui_call(&client,UI_READ,ui_op("config.list"));
    g_assert_nonnull(disk);
    g_assert_cmpint(json_object_get_int64(ui_get(disk,"revision")),==,json_object_get_int64(ui_get(before,"revision"))+1);
    const char *groups[]={"providers","models"};
    for(guint i=0;i<G_N_ELEMENTS(groups);i++){
        UiJson *row=json_object_array_get_idx(ui_get(disk,groups[i]),2);
        g_assert_null(ui_get(row,"keyEnvironment"));g_assert_null(ui_get(row,"contextLimit"));
        g_assert_cmpstr(ui_text(row,"credentialID"),==,u.credential);
        g_assert_cmpint(json_object_get_int64(ui_get(row,"credentialRevision")),==,2);
    }
    gtk_widget_destroy(u.dialog);json_object_put(disk);json_object_put(before);
    g_object_unref(button);dc_plan_account_close(u.plan);teardown();
    g_assert_cmpint(saves,==,1);g_assert_cmpint(requests,==,0);
    g_assert_cmpint(models,==,0);g_assert_cmpint(failures,==,0);
    g_print("PASS guards %s empty=confirmed owner=required pending=blocked signed_out=blocked busy=blocked "
            "catalog=blocked environment=blocked cleared_after_confirmation=yes disk=match reads=0 model_calls=0\n",mode);
    return 0;
}
