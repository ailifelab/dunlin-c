/* 复用隔离控制器，工具和网络均禁止。只通过真实 GTK 选项、按钮和公共读接口核对持久化。 */
#define main chat_recovery_main
#include "chat_recovery.c"
#undef main

static void start_client(LinuxClient *c,const char *dir){
    c->data_dir=g_strdup(dir);
    c->store=dc_open(dir);g_assert_nonnull(c->store);
    g_mutex_init(&c->lock);
    c->window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));
    c->status=g_object_ref_sink(gtk_label_new(""));
    gtk_container_add(GTK_CONTAINER(c->window),copilot_chat_new(c));
    gtk_widget_show_all(GTK_WIDGET(c->window));
    ChatUI *ui=state(c);
    g_source_remove(ui->schedule_timer);ui->schedule_timer=0;
    copilot_chat_refresh(c);
}
static void end_client(LinuxClient *c){
    copilot_chat_flush(c);
    gtk_widget_destroy(GTK_WIDGET(c->window));
    dc_close(c->store);
    g_mutex_clear(&c->lock);
    g_object_unref(c->status);
    g_free(c->chat_id);g_free(c->project_id);g_free(c->model_id);g_free(c->data_dir);
    *c=(LinuxClient){0};
}
static void expect_mode(LinuxClient *c,const char *id,const char *value){
    UiJson *r=ui_op("permissions.get");
    ui_string(r,"chat",id);
    UiJson *result=ui_call(c,UI_WORKSPACE,r);
    g_assert_nonnull(result);
    g_print("expected %s, read %s\n",value,ui_text(result,"mode"));
    g_assert_cmpstr(ui_text(result,"mode"),==,value);
    if(!g_strcmp0(id,c->chat_id))
        g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(state(c)->permission_mode)),==,value);
    json_object_put(result);
}
static void choose_mode(LinuxClient *c,const char *value){
    GtkWidget *picker=state(c)->permission_mode;
    g_assert_true(gtk_widget_is_sensitive(picker));
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(picker),value));
    expect_mode(c,c->chat_id,value);
}
static GtkWidget *named_widget(GtkWidget *root,const char *name){
    if(!g_strcmp0(gtk_widget_get_name(root),name))return root;
    if(!GTK_IS_CONTAINER(root))return NULL;
    GList *rows=gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *found=NULL;
    for(GList *p=rows;p&&!found;p=p->next)found=named_widget(p->data,name);
    g_list_free(rows);
    return found;
}

int main(int argc,char **argv){
    gtk_init(&argc,&argv);
    g_autofree char *a=g_dir_make_tmp("permission-aaa-XXXXXX",NULL);
    g_autofree char *b=g_dir_make_tmp("permission-bbb-XXXXXX",NULL);
    g_autofree char *work=g_dir_make_tmp("permission-project-XXXXXX",NULL);
    LinuxClient c={0};
    start_client(&c,a);
    UiJson *r=ui_op("projects.create");
    ui_string(r,"id","p");ui_string(r,"name","测试项目");ui_string(r,"path",work);
    ui_string(r,"instructions","");ui_string(r,"policy","ask");ui_string(r,"model","");
    json_object_object_add(r,"context",json_object_new_array());
    UiJson *p=ui_call(&c,UI_WORKSPACE,r);g_assert_nonnull(p);json_object_put(p);
    copilot_chat_refresh(&c);
    create_chat(state(&c),"p");
    g_assert_nonnull(c.chat_id);g_autofree char *first=g_strdup(c.chat_id);
    expect_mode(&c,first,"request");
    choose_mode(&c,"agent");
    create_chat(state(&c),"p");
    g_assert_cmpstr(c.chat_id,!=,first);
    g_autofree char *second=g_strdup(c.chat_id);
    expect_mode(&c,second,"agent");
    choose_mode(&c,"full-access");
    expect_mode(&c,first,"agent");
    end_client(&c);
    start_client(&c,b);
    create_chat(state(&c),NULL);g_assert_nonnull(c.chat_id);
    expect_mode(&c,c.chat_id,"request");
    end_client(&c);
    start_client(&c,a);
    create_chat(state(&c),NULL);
    g_autofree char *third=g_strdup(c.chat_id);
    expect_mode(&c,third,"full-access");
    expect_mode(&c,first,"agent");expect_mode(&c,second,"full-access");
    g_assert_true(dc_add_chat(c.store,"outside","其它宿主",""));
    expect_mode(&c,"outside","request");
    GtkWidget *settings=g_object_ref_sink(copilot_settings_new(&c));
    GtkWidget *reset=named_widget(settings,"settings.permission.reset");
    g_assert_nonnull(reset);g_assert_true(gtk_widget_is_sensitive(reset));
    gtk_button_clicked(GTK_BUTTON(reset));
    g_assert_false(gtk_widget_is_sensitive(reset));
    create_chat(state(&c),"p");g_assert_cmpstr(c.chat_id,!=,third);
    expect_mode(&c,c.chat_id,"request");
    expect_mode(&c,third,"full-access");expect_mode(&c,first,"agent");
    gtk_widget_destroy(settings);g_object_unref(settings);
    end_client(&c);
    g_assert_cmpint(hits,==,0);g_assert_cmpint(runs,==,0);
    g_print("PASS GTK default, new project, restart, other identity, external host, reset, old chats unaffected\n");
    return 0;
}
