/* Actual settings/MCP controllers in owned GTK windows; no real credentials. */
#include "ui.h"
#include "settings.h"
#include "mcp.h"
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
void copilot_status(LinuxClient *c,const gchar *text){(void)c;(void)text;}
/* 独立设置宿主没有主窗口导航栏，直接进入相同的设置分区。 */
void copilot_show(LinuxClient *c,const gchar *page){
 g_assert_cmpstr(page,==,"model-settings");
 copilot_settings_section(c,"模型");
}
void copilot_chat_refresh(LinuxClient *c){(void)c;}
void copilot_chat_sync_model_caption(LinuxClient *c,UiJson *registry){(void)c;(void)registry;}
/* This dialog-only host has no chat/composer; the chat suite tests draft flush. */
void copilot_chat_flush(LinuxClient *c){(void)c;}
static GtkWidget *find(GtkWidget *w,const char *name){
 if(GTK_IS_BUTTON(w)&&!g_strcmp0(gtk_button_get_label(GTK_BUTTON(w)),name))return w;
 if(GTK_IS_COMBO_BOX(w)&&!g_strcmp0(atk_object_get_name(gtk_widget_get_accessible(w)),name))return w;
 if(!GTK_IS_CONTAINER(w)){return NULL;}
 GList *children=gtk_container_get_children(GTK_CONTAINER(w));GtkWidget *found=NULL;
 for(GList *p=children;p&&!found;p=p->next){found=find(p->data,name);}
 g_list_free(children);return found;
}
static GtkWindow *owner;static const char *expected;static int checked;
static GtkWidget *find_dialog(void){GList *windows=gtk_window_list_toplevels();GtkWidget *found=NULL;for(GList *p=windows;p;p=p->next)if(GTK_IS_DIALOG(p->data)&&!g_strcmp0(gtk_window_get_title(p->data),expected)){found=p->data;break;}g_list_free(windows);return found;}
static gboolean cancel_dialog(gpointer unused){
 (void)unused;GtkWidget *d=find_dialog();g_assert_nonnull(d);g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(d))==owner);checked++;
 gtk_dialog_response(GTK_DIALOG(d),GTK_RESPONSE_CANCEL);return G_SOURCE_REMOVE;
}
typedef struct {LinuxClient *client;gint response;gboolean change_revision;} RemoveFixture;
static gboolean answer_remove(gpointer raw){
 RemoveFixture *fixture=raw;GList *windows=gtk_window_list_toplevels();GtkWidget *dialog=NULL;
 for(GList *p=windows;p&&!dialog;p=p->next)if(GTK_IS_MESSAGE_DIALOG(p->data))dialog=p->data;
 g_list_free(windows);g_assert_nonnull(dialog);
 g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(dialog))==owner);
 gchar *detail=NULL;g_object_get(dialog,"secondary-text",&detail,NULL);
 g_assert_nonnull(strstr(detail,"1 个关联模型"));g_free(detail);
 if(fixture->change_revision){
  UiJson *registry=ui_call(fixture->client,UI_WORKSPACE,ui_op("config.list"));g_assert_nonnull(registry);
  ui_string(registry,"op","config.save");
  UiJson *result=ui_call(fixture->client,UI_WORKSPACE,registry);g_assert_nonnull(result);json_object_put(result);
 }
 gtk_dialog_response(GTK_DIALOG(dialog),fixture->response);return G_SOURCE_REMOVE;
}
static void check_removal(LinuxClient *c,GtkWidget *page){
 GtkWidget *remove=find(page,"删除服务商…");g_assert_nonnull(remove);
 g_assert_true(dc_add_chat(c->store,"owned-chat","Owned history",c->data_dir));
 char *chats=dc_chats(c->store);g_assert_nonnull(chats);
 UiJson *before=ui_call(c,UI_WORKSPACE,ui_op("config.list"));g_assert_nonnull(before);
 RemoveFixture fixture={c,GTK_RESPONSE_CANCEL,FALSE};
 g_idle_add(answer_remove,&fixture);gtk_button_clicked(GTK_BUTTON(remove));
 UiJson *current=ui_call(c,UI_WORKSPACE,ui_op("config.list"));
 g_assert_true(json_object_equal(before,current));json_object_put(current);
 fixture.response=GTK_RESPONSE_ACCEPT;fixture.change_revision=TRUE;
 g_idle_add(answer_remove,&fixture);gtk_button_clicked(GTK_BUTTON(remove));
 current=ui_call(c,UI_WORKSPACE,ui_op("config.list"));
 g_assert_true(json_object_equal(ui_get(before,"providers"),ui_get(current,"providers")));
 g_assert_true(json_object_equal(ui_get(before,"models"),ui_get(current,"models")));
 g_assert_cmpint(json_object_get_int(ui_get(current,"revision")),==,json_object_get_int(ui_get(before,"revision"))+1);
 json_object_put(current);
 fixture.change_revision=FALSE;
 remove=find(page,"删除服务商…");g_assert_nonnull(remove);
 g_idle_add(answer_remove,&fixture);gtk_button_clicked(GTK_BUTTON(remove));
 current=ui_call(c,UI_WORKSPACE,ui_op("config.list"));
 UiJson *providers=ui_get(current,"providers"),*models=ui_get(current,"models");
 g_assert_cmpuint(json_object_array_length(providers),==,1);
 g_assert_cmpuint(json_object_array_length(models),==,1);
 g_assert_true(json_object_equal(json_object_array_get_idx(providers,0),json_object_array_get_idx(ui_get(before,"providers"),1)));
 g_assert_true(json_object_equal(json_object_array_get_idx(models,0),json_object_array_get_idx(ui_get(before,"models"),1)));
 char *after=dc_chats(c->store);g_assert_cmpstr(after,==,chats);dc_free(after);dc_free(chats);
 json_object_put(current);json_object_put(before);
}
typedef struct {
 const char *path;
 gint64 deadline;
 gboolean selected;
} OfmFixture;

static gboolean choose_ofm_file(gpointer raw){
 OfmFixture *fixture=raw;
 expected="选择 Our Free Model 的 settings.json";
 GtkWidget *dialog=find_dialog();
 g_assert_nonnull(dialog);
 if(!fixture->selected){
  fixture->selected=TRUE;
  g_assert_true(gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(dialog),fixture->path));
 }
 gchar *candidate=gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
 gboolean ready=!g_strcmp0(candidate,fixture->path);
 g_free(candidate);
 if(!ready){
  g_assert_true(g_get_monotonic_time()<fixture->deadline);
  return G_SOURCE_CONTINUE;
 }
 gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);
 return G_SOURCE_REMOVE;
}

static gboolean has_ofm_fields(GtkWidget *widget,gboolean *key,gboolean *address){
 if(GTK_IS_ENTRY(widget)){
  const char *value=gtk_entry_get_text(GTK_ENTRY(widget));
  if(!strcmp(value,"ofm-0123456789abcdefghijklmnopqrstuv")&&!gtk_entry_get_visibility(GTK_ENTRY(widget)))*key=TRUE;
  if(!strcmp(value,"http://127.0.0.1:18900/v1"))*address=TRUE;
 }
 if(GTK_IS_CONTAINER(widget)){
  GList *children=gtk_container_get_children(GTK_CONTAINER(widget));
  for(GList *item=children;item;item=item->next)has_ofm_fields(item->data,key,address);
  g_list_free(children);
 }
 return *key&&*address;
}

static gboolean import_ofm_dialog(gpointer raw){
 OfmFixture *fixture=raw;
 expected="添加服务商";
 GtkWidget *provider=find_dialog();
 g_assert_nonnull(provider);
 g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(provider))==owner);
 GtkWidget *button=find(provider,"从 Our Free Model 导入…");
 g_assert_nonnull(button);
 fixture->deadline=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND;
 g_timeout_add(30,choose_ofm_file,fixture);
 gtk_button_clicked(GTK_BUTTON(button));
 gboolean key=FALSE,address=FALSE;
 g_assert_true(has_ofm_fields(provider,&key,&address));
 GtkWidget *retry=find(provider,"模型请求重试");
 g_assert_nonnull(retry);
 g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(retry)),==,"normal");
 g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(retry),"off"));
 fixture->selected=FALSE;
 fixture->deadline=g_get_monotonic_time()+5*G_TIME_SPAN_SECOND;
 g_timeout_add(30,choose_ofm_file,fixture);
 gtk_button_clicked(GTK_BUTTON(button));
 g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(retry)),==,"off");
 gtk_dialog_response(GTK_DIALOG(provider),GTK_RESPONSE_CANCEL);
 return G_SOURCE_REMOVE;
}

static void check_ofm(GtkWidget *page,const char *state){
 gchar *path=g_build_filename(state,"our-free-model-fixture.json",NULL);
 const char settings[]="{\"standalonePort\":18900,\"forwardKey\":\"ofm-0123456789abcdefghijklmnopqrstuv\"}";
 g_assert_true(g_file_set_contents(path,settings,-1,NULL));
 g_assert_cmpint(chmod(path,0600),==,0);
 OfmFixture fixture={.path=path};
 GtkWidget *button=find(page,"添加服务商");
 g_assert_nonnull(button);
 g_idle_add(import_ofm_dialog,&fixture);
 gtk_button_clicked(GTK_BUTTON(button));
 g_assert_true(fixture.selected);
 g_assert_cmpint(unlink(path),==,0);
 g_free(path);
 g_print("PASS actual GTK file chooser suggests bounded retry and preserves explicit off on reimport; cancel preserves settings\n");
}

/* 复用真实 GTK 控件和工作区接口，核对同一服务端 ID 的多个本地配置。 */
static GtkWidget *named_widget(GtkWidget *root,const char *name,const char *id)
{
    if(GTK_IS_BUTTON(root)&&!g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)),name)&&
       (!id||!g_strcmp0(g_object_get_data(G_OBJECT(root),"row-id"),id)))return root;
    if(GTK_IS_ENTRY(root)&&!g_strcmp0(atk_object_get_name(gtk_widget_get_accessible(root)),name))return root;
    if(!GTK_IS_CONTAINER(root))return NULL;
    GList *children=gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *found=NULL;
    for(GList *item=children;item&&!found;item=item->next)found=named_widget(item->data,name,id);
    g_list_free(children);
    return found;
}

/* 只在未提交的表单内写入测试字符串，不连接服务商或写入钥匙串。 */
static gboolean check_auth_fields(gpointer unused)
{
    (void)unused;
    GtkWidget *dialog=find_dialog();
    g_assert_nonnull(dialog);
    GtkWidget *auth=find(dialog,"认证方式"),*protocol=find(dialog,"协议");
    GtkWidget *name=named_widget(dialog,"名称",NULL),*url=named_widget(dialog,"连接地址",NULL);
    GtkWidget *key=named_widget(dialog,"API 密钥",NULL);
    g_assert_nonnull(name);g_assert_nonnull(url);g_assert_nonnull(key);
    g_assert_nonnull(auth);g_assert_nonnull(protocol);
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(dialog))==name);
    g_assert_nonnull(gtk_widget_get_ancestor(name,GTK_TYPE_SCROLLED_WINDOW));
    g_assert_null(gtk_widget_get_ancestor(find(dialog,"保存"),GTK_TYPE_SCROLLED_WINDOW));
    /* 从窗口走完整的 GTK 导航链，避免只检查首焦而漏掉滚动区首次 Tab 回到原字段。 */
    gtk_entry_set_text(GTK_ENTRY(name),"qa20");
    g_assert_true(gtk_widget_child_focus(dialog,GTK_DIR_TAB_FORWARD));
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(dialog))==url);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(url)),==,"http://127.0.0.1:8080/v1");
    g_assert_true(gtk_widget_child_focus(dialog,GTK_DIR_TAB_BACKWARD));
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(dialog))==name);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(name)),==,"qa20");
    g_print("PASS GTK 一次 Tab 到地址、反向返回名称，字段内容未变\n");
    g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(auth)),==,"none");
    g_assert_false(gtk_widget_get_child_visible(key));
    g_assert_false(gtk_widget_get_sensitive(key));
    g_assert_false(gtk_editable_get_editable(GTK_EDITABLE(key)));
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(auth),"bearer"));
    g_assert_true(gtk_widget_get_child_visible(key));
    g_assert_true(gtk_widget_get_sensitive(key));
    g_assert_true(gtk_editable_get_editable(GTK_EDITABLE(key)));
    g_assert_false(gtk_entry_get_visibility(GTK_ENTRY(key)));
    gtk_entry_set_text(GTK_ENTRY(key),"draft-only");
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(auth),"none"));
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(key)),==,"");
    g_assert_false(gtk_widget_get_child_visible(key));
    g_assert_false(gtk_widget_get_sensitive(key));
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(auth),"auto"));
    g_assert_true(gtk_editable_get_editable(GTK_EDITABLE(key)));
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(key)),==,"");
    gtk_entry_set_text(GTK_ENTRY(key),"address-draft");
    gtk_entry_set_text(GTK_ENTRY(url),"http://127.0.0.1:9/v1");
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(key)),==,"");
    gtk_entry_set_text(GTK_ENTRY(key),"protocol-draft");
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(protocol),"responses"));
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(key)),==,"");
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);
    g_print("PASS GTK 名称首焦、免密禁用输入、密钥遮蔽及切换连接时清空草稿\n");
    return G_SOURCE_REMOVE;
}

typedef struct {
    const char *field,*before,*after;
    int response;
} Rename;

static gboolean rename_dialog(gpointer data)
{
    Rename *edit=data;
    GtkWidget *dialog=find_dialog();
    g_assert_nonnull(dialog);
    g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(dialog))==owner);
    GtkWidget *input=named_widget(dialog,edit->field,NULL);
    g_assert_nonnull(input);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(input)),==,edit->before);
    g_assert_true(gtk_widget_get_has_tooltip(input));
    gtk_entry_set_text(GTK_ENTRY(input),edit->after);
    gtk_dialog_response(GTK_DIALOG(dialog),edit->response);
    return G_SOURCE_REMOVE;
}

static void edit_named(GtkWidget *root,const char *button,const char *id,const char *title,Rename edit)
{
    GtkWidget *widget=named_widget(root,button,id);
    g_assert_nonnull(widget);
    expected=title;
    g_idle_add(rename_dialog,&edit);
    gtk_button_clicked(GTK_BUTTON(widget));
}

static UiJson *snapshot(LinuxClient *c)
{
    UiJson *result=ui_call(c,UI_WORKSPACE,ui_op("config.list"));
    g_assert_nonnull(result);
    return result;
}

static gboolean try_dormant_reference(gpointer data)
{
    guint *step=data;
    GtkWidget *dialog=find_dialog();
    g_assert_nonnull(dialog);
    GtkWidget *key=named_widget(dialog,"API 密钥",NULL);
    g_assert_nonnull(key);
    g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(key)),==,"");
    if(++*step==1){
        GtkWidget *auth=find(dialog,"认证方式");
        g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(auth)),==,"none");
        g_assert_false(gtk_widget_get_sensitive(key));
        g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(auth),"auto"));
        gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);
        return G_SOURCE_CONTINUE;
    }
    g_assert_true(gtk_window_get_focus(GTK_WINDOW(dialog))==key);
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);
    return G_SOURCE_REMOVE;
}

static void check_dormant_reference(LinuxClient *c,GtkWidget *page)
{
    /* 只使用未关联模型的第十一个测试服务商，保留原来的假引用。 */
    UiJson *seed=snapshot(c);
    UiJson *provider=json_object_array_get_idx(ui_get(seed,"providers"),10);
    g_assert_cmpstr(ui_text(provider,"id"),==,"provider-10");
    ui_string(provider,"authentication","none");
    ui_string(seed,"op","config.save");
    UiJson *before=ui_call(c,UI_WORKSPACE,seed);
    g_assert_nonnull(before);
    provider=json_object_array_get_idx(ui_get(before,"providers"),10);
    g_assert_cmpstr(ui_text(provider,"credentialID"),==,"fixture-reference");
    gchar *secret=copilot_provider_credential(c,provider);
    g_assert_true(secret&&!*secret);
    g_free(secret);
    copilot_settings_section(c,"服务商");
    GtkStack *stack=g_object_get_data(G_OBJECT(page),"presentation.settings.stack");
    GtkWidget *providers=gtk_stack_get_visible_child(stack);
    if(!named_widget(providers,"编辑","provider-10"))gtk_button_clicked(GTK_BUTTON(find(providers,"下一页")));
    GtkWidget *edit=named_widget(providers,"编辑","provider-10");
    g_assert_nonnull(edit);
    expected="编辑服务商";
    guint step=0;
    g_idle_add(try_dormant_reference,&step);
    gtk_button_clicked(GTK_BUTTON(edit));
    g_assert_cmpuint(step,==,2);
    UiJson *after=snapshot(c);
    g_assert_true(json_object_equal(before,after));
    json_object_put(before);
    json_object_put(after);
    g_print("PASS GTK 免密服务商不取旧密钥，切换自动认证不会静默激活旧引用\n");
}

static void check_model_pages(LinuxClient *c,GtkWidget *page)
{
    UiJson *seed=snapshot(c);
    UiJson *providers=json_object_new_array(),*models=json_object_new_array();
    ui_string(seed,"op","config.save");
    json_object_object_add(seed,"providers",providers);
    json_object_object_add(seed,"models",models);
    for(guint i=0;i<11;i++){
        UiJson *provider=json_tokener_parse("{\"endpoint\":\"http://127.0.0.1:9/v1\",\"protocolName\":\"chat\","
            "\"authentication\":\"bearer\",\"credentialRevision\":3,\"credentialID\":\"fixture-reference\"}");
        gchar *id=g_strdup_printf("provider-%02u",i);
        ui_string(provider,"id",i==9?"legacy":id);
        ui_string(provider,"name",id);
        g_free(id);
        json_object_array_add(providers,provider);
    }
    for(guint i=0;i<24;i++){
        UiJson *model=json_tokener_parse("{\"endpoint\":\"http://127.0.0.1:9/v1\",\"protocolName\":\"chat\","
            "\"authentication\":\"bearer\",\"credentialRevision\":3,\"credentialID\":\"fixture-reference\","
            "\"contextLimit\":8192,\"inputLimit\":6000,\"maxOutput\":256,\"reasoningCapabilities\":[\"levels\"]}");
        gchar *id=g_strdup_printf("profile-%02u",i);
        ui_string(model,"id",id);
        ui_string(model,"name",id);
        ui_string(model,"model",i%10==0?"Shared-Wire":id);
        if(i==20)json_object_object_add(model,"deploymentLimit",json_object_new_int(7168));
        if(i!=23)ui_string(model,"providerID","provider-00");
        g_free(id);
        json_object_array_add(models,model);
    }
    UiJson *before=ui_call(c,UI_WORKSPACE,seed);
    g_assert_nonnull(before);
    copilot_settings_section(c,"服务商");
    GtkStack *stack=g_object_get_data(G_OBJECT(page),"presentation.settings.stack");
    GtkWidget *providers_page=gtk_stack_get_visible_child(stack);
    g_assert_null(named_widget(providers_page,"编辑","provider-10"));
    edit_named(providers_page,"编辑","provider-00","编辑服务商",
        (Rename){"名称","provider-00","Renamed group",GTK_RESPONSE_ACCEPT});
    UiJson *after=snapshot(c);
    ui_string(json_object_array_get_idx(ui_get(before,"providers"),0),"name","Renamed group");
    g_assert_true(json_object_equal(ui_get(before,"providers"),ui_get(after,"providers")));
    g_assert_true(json_object_equal(ui_get(before,"models"),ui_get(after,"models")));
    json_object_put(before);
    before=after;
    gtk_button_clicked(GTK_BUTTON(find(providers_page,"下一页")));
    edit_named(providers_page,"编辑","provider-10","编辑服务商",
        (Rename){"名称","provider-10","New provider name",GTK_RESPONSE_ACCEPT});
    after=snapshot(c);
    ui_string(json_object_array_get_idx(ui_get(before,"providers"),10),"name","New provider name");
    g_assert_true(json_object_equal(ui_get(before,"providers"),ui_get(after,"providers")));
    g_assert_true(json_object_equal(ui_get(before,"models"),ui_get(after,"models")));
    json_object_put(before);
    before=after;

    copilot_settings_section(c,"模型");
    GtkWidget *models_page=gtk_stack_get_visible_child(stack);
    GtkWidget *group=find(models_page,"Configuration provider");
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(group),"provider-00"));
    g_assert_nonnull(find(models_page,"profile-00"));
    GtkWidget *first=gtk_widget_get_parent(find(models_page,"profile-00"));
    GtkWidget *grid=gtk_widget_get_parent(first);
    g_assert_true(GTK_IS_GRID(grid));
    for(guint i=0;i<10;i++){
        gchar *name=g_strdup_printf("profile-%02u",i);
        GtkWidget *row=gtk_grid_get_child_at(GTK_GRID(grid),i%2,i/2);
        g_assert_nonnull(row);
        g_assert_nonnull(find(row,name));
        g_assert_nonnull(named_widget(row,"参数…",name));
        g_free(name);
    }
    g_assert_true(gtk_widget_get_ancestor(grid,GTK_TYPE_SCROLLED_WINDOW)==models_page);
    g_assert_null(find(models_page,"profile-10"));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(find(models_page,"profile-00")),FALSE);
    gtk_button_clicked(GTK_BUTTON(find(models_page,"下一页")));
    g_assert_nonnull(find(models_page,"profile-10"));
    g_assert_null(find(models_page,"profile-00"));
    gtk_button_clicked(GTK_BUTTON(find(models_page,"下一页")));
    g_assert_nonnull(find(models_page,"profile-20"));
    g_assert_false(gtk_widget_get_sensitive(find(models_page,"下一页")));
    GtkWidget *search=named_widget(models_page,"搜索模型",NULL);
    g_assert_nonnull(search);
    gtk_entry_set_text(GTK_ENTRY(search),"shared-wire");
    g_assert_false(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(find(models_page,"profile-00"))));
    g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(find(models_page,"profile-10"))));
    g_assert_true(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(find(models_page,"profile-20"))));
    g_assert_null(find(models_page,"profile-01"));
    gtk_button_clicked(GTK_BUTTON(find(models_page,"保存选择")));
    after=snapshot(c);
    models=ui_get(after,"models");
    g_assert_cmpuint(json_object_array_length(models),==,24);
    for(guint i=0;i<23;i++){
        UiJson *row=json_object_array_get_idx(models,i);
        g_assert_nonnull(ui_get(row,"chatVisible"));
        g_assert_cmpint(json_object_get_boolean(ui_get(row,"chatVisible")),==,i!=0);
    }
    g_assert_true(json_object_equal(json_object_array_get_idx(models,23),json_object_array_get_idx(ui_get(before,"models"),23)));
    json_object_put(before);
    before=after;
    gtk_button_clicked(GTK_BUTTON(find(models_page,"下一页")));
    gtk_button_clicked(GTK_BUTTON(find(models_page,"下一页")));
    edit_named(models_page,"参数…","profile-20","编辑模型",
        (Rename){"显示名称","profile-20","Discard",GTK_RESPONSE_CANCEL});
    after=snapshot(c);
    g_assert_true(json_object_equal(before,after));
    json_object_put(after);
    edit_named(models_page,"参数…","profile-20","编辑模型",
        (Rename){"显示名称","profile-20","Renamed fixture",GTK_RESPONSE_ACCEPT});
    g_assert_nonnull(find(models_page,"Renamed fixture"));
    after=snapshot(c);
    ui_string(json_object_array_get_idx(ui_get(before,"models"),20),"name","Renamed fixture");
    g_assert_true(json_object_equal(ui_get(before,"models"),ui_get(after,"models")));
    g_assert_true(json_object_equal(ui_get(before,"providers"),ui_get(after,"providers")));
    json_object_put(before);
    before=after;

    GtkWidget *standalone=g_object_get_data(G_OBJECT(page),"models.legacy");
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(group),"legacy"));
    g_assert_false(gtk_widget_get_visible(standalone));
    gtk_combo_box_set_active(GTK_COMBO_BOX(group),1);
    g_assert_true(gtk_widget_get_visible(standalone));
    edit_named(models_page,"编辑","profile-23","编辑模型",
        (Rename){"显示名称","profile-23","Renamed standalone",GTK_RESPONSE_ACCEPT});
    after=snapshot(c);
    ui_string(json_object_array_get_idx(ui_get(before,"models"),23),"name","Renamed standalone");
    g_assert_true(json_object_equal(ui_get(before,"models"),ui_get(after,"models")));
    g_assert_true(json_object_equal(ui_get(before,"providers"),ui_get(after,"providers")));
    json_object_put(before);
    json_object_put(after);
    g_print("PASS GTK 11 providers, 23 profiles + independent route, page bounds, aliases, casefold, cancel, exact metadata and credential references preserved\n");
}

typedef struct {
    LinuxClient *client;
    UiJson *before;
    int response;
    gboolean shown;
} SwitchFixture;

static void check_chat_binding(LinuxClient *client,const char *profile)
{
    UiJson *query=ui_op("chats.metadata");
    ui_string(query,"id",client->chat_id);
    UiJson *meta=ui_call(client,UI_WORKSPACE,query);
    g_assert_nonnull(meta);
    g_assert_cmpstr(ui_text(meta,"draft"),==,"Keep my draft");
    g_assert_cmpstr(ui_text(meta,"model"),==,profile);
    g_assert_cmpstr(client->model_id,==,profile);
    json_object_put(meta);
}

static gboolean answer_switch(gpointer data)
{
    SwitchFixture *fixture=data;
    GList *windows=gtk_window_list_toplevels();
    GtkWidget *dialog=NULL;
    for(GList *w=windows;w&&!dialog;w=w->next)
        if(GTK_IS_MESSAGE_DIALOG(w->data)&&gtk_widget_get_visible(w->data))dialog=w->data;
    g_list_free(windows);
    g_assert_nonnull(dialog);
    g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(dialog))==fixture->client->window);
    g_assert_nonnull(find(dialog,"确认切换"));
    gchar *detail=NULL;
    g_object_get(dialog,"secondary-text",&detail,NULL);
    g_assert_nonnull(strstr(detail,"profile-02"));
    g_assert_nonnull(strstr(detail,"「高」"));
    g_free(detail);
    /* 预览打开期间必须仍能读到原配置和草稿，不能在点击确认之前写入。 */
    UiJson *current=snapshot(fixture->client);
    g_assert_true(json_object_equal(current,fixture->before));
    json_object_put(current);
    check_chat_binding(fixture->client,"profile-01");
    fixture->shown=TRUE;
    gtk_dialog_response(GTK_DIALOG(dialog),fixture->response);
    return G_SOURCE_REMOVE;
}

static void check_chat_switch(LinuxClient *c,GtkWidget *page)
{
    g_clear_pointer(&c->model_id,g_free);
    c->chat_id=g_strdup("owned-chat");
    copilot_settings_section(c,"模型");
    GtkWidget *selector=find(page,"选择聊天模型");
    g_assert_nonnull(selector);
    g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(selector)),==,"profile-01");
    c->model_id=g_strdup("profile-01");
    const char *fields[]={"model","draft"},*values[]={c->model_id,"Keep my draft"};
    for(guint i=0;i<G_N_ELEMENTS(fields);i++){
        UiJson *update=ui_op("chats.update");
        ui_string(update,"id",c->chat_id);
        ui_string(update,"field",fields[i]);
        ui_string(update,"value",values[i]);
        UiJson *saved=ui_call(c,UI_WORKSPACE,update);
        g_assert_nonnull(saved);
        json_object_put(saved);
    }
    SwitchFixture fixture={c,snapshot(c),GTK_RESPONSE_CANCEL,FALSE};
    gint64 revision=json_object_get_int64(ui_get(fixture.before,"revision"));
    g_idle_add(answer_switch,&fixture);
    copilot_settings_choose_model(c,"profile-02","high",revision);
    g_assert_true(fixture.shown);
    check_chat_binding(c,"profile-01");
    UiJson *after=snapshot(c);
    g_assert_true(json_object_equal(fixture.before,after));
    json_object_put(after);
    fixture.response=GTK_RESPONSE_ACCEPT;
    fixture.shown=FALSE;
    g_idle_add(answer_switch,&fixture);
    copilot_settings_choose_model(c,"profile-02","high",revision);
    g_assert_true(fixture.shown);
    check_chat_binding(c,"profile-02");
    g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(selector)),==,"profile-01");
    after=snapshot(c);
    g_assert_cmpint(json_object_get_int64(ui_get(after,"revision")),==,revision+1);
    ui_string(json_object_array_get_idx(ui_get(fixture.before,"models"),2),"reasoningEffort","high");
    g_assert_true(json_object_equal(ui_get(fixture.before,"models"),ui_get(after,"models")));
    g_assert_true(json_object_equal(ui_get(fixture.before,"providers"),ui_get(after,"providers")));
    json_object_put(fixture.before);
    json_object_put(after);
    g_clear_pointer(&c->model_id,g_free);
    g_clear_pointer(&c->chat_id,g_free);
    g_print("PASS GTK chat preview, cancel and confirm preserve draft and commit effort with model only after confirmation\n");
}

int main(int argc,char **argv){
 gtk_init(&argc,&argv);LinuxClient c={0};c.data_dir=g_dir_make_tmp("dunlin-dialog-owner-XXXXXX",NULL);g_assert_nonnull(c.data_dir);g_mutex_init(&c.lock);c.store=dc_open(c.data_dir);g_assert_nonnull(c.store);
 c.window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));GtkWidget *settings=gtk_window_new(GTK_WINDOW_TOPLEVEL);gtk_window_set_transient_for(GTK_WINDOW(settings),c.window);owner=GTK_WINDOW(settings);
 UiJson *seed=json_tokener_parse("{\"op\":\"config.save\",\"revision\":0,\"providers\":["
  "{\"id\":\"owned\",\"name\":\"Owned\",\"endpoint\":\"http://127.0.0.1:9/v1\",\"protocolName\":\"chat\",\"authentication\":\"none\"},"
  "{\"id\":\"kept\",\"name\":\"Kept\",\"endpoint\":\"http://127.0.0.1:9/v1\",\"protocolName\":\"chat\",\"authentication\":\"none\"}],\"models\":["
  "{\"id\":\"owned-model\",\"name\":\"Owned model\",\"model\":\"owned-model\",\"providerID\":\"owned\",\"endpoint\":\"http://127.0.0.1:9/v1\",\"protocolName\":\"chat\",\"authentication\":\"none\",\"maxOutput\":256},"
  "{\"id\":\"kept-model\",\"name\":\"Kept model\",\"model\":\"kept-model\",\"providerID\":\"kept\",\"endpoint\":\"http://127.0.0.1:9/v1\",\"protocolName\":\"chat\",\"authentication\":\"none\",\"maxOutput\":256}]}");
 UiJson *saved=ui_call(&c,UI_WORKSPACE,seed);g_assert_nonnull(saved);char *before=g_strdup(json_object_to_json_string_ext(saved,JSON_C_TO_STRING_PLAIN));json_object_put(saved);
 GtkWidget *page=copilot_settings_new(&c);gtk_container_add(GTK_CONTAINER(settings),page);gtk_widget_show(GTK_WIDGET(c.window));gtk_widget_show_all(settings);
 const char *buttons[]={"添加服务商","在此服务商下手动添加模型…","导入本地配置…"};const char *titles[]={"添加服务商","添加模型","导入本地模型配置"};
 for(int i=0;i<3;i++){GtkWidget *b=find(page,buttons[i]);g_assert_nonnull(b);expected=titles[i];g_idle_add(cancel_dialog,NULL);gtk_button_clicked(GTK_BUTTON(b));g_assert_cmpint(checked,==,i+1);}
 expected="添加服务商";g_idle_add(check_auth_fields,NULL);gtk_button_clicked(GTK_BUTTON(find(page,"添加服务商")));
 check_ofm(page,c.data_dir);
 saved=ui_call(&c,UI_WORKSPACE,ui_op("config.list"));g_assert_cmpstr(json_object_to_json_string_ext(saved,JSON_C_TO_STRING_PLAIN),==,before);json_object_put(saved);g_free(before);
 check_removal(&c,page);
 check_model_pages(&c,page);
 check_chat_switch(&c,page);
 check_dormant_reference(&c,page);
 saved=ui_call(&c,UI_WORKSPACE,ui_op("config.list"));g_assert_nonnull(saved);before=g_strdup(json_object_to_json_string_ext(saved,JSON_C_TO_STRING_PLAIN));json_object_put(saved);
 GtkWidget *b=find(page,"配置 MCP 工具服务器…");g_assert_nonnull(b);copilot_mcp_open(GTK_BUTTON(b),&c);expected="MCP 工具";GtkWidget *d=find_dialog();g_assert_nonnull(d);g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(d))==owner);
 gpointer weak=d;g_object_add_weak_pointer(G_OBJECT(d),&weak);gtk_widget_destroy(settings);g_assert_null(weak);
 for(int i=0;i<20;i++)g_main_context_iteration(NULL,FALSE);
 saved=ui_call(&c,UI_WORKSPACE,ui_op("config.list"));g_assert_cmpstr(json_object_to_json_string_ext(saved,JSON_C_TO_STRING_PLAIN),==,before);json_object_put(saved);g_free(before);
 gtk_widget_destroy(GTK_WIDGET(c.window));dc_close(c.store);g_mutex_clear(&c.lock);g_free(c.data_dir);g_print("PASS GTK settings dialog ownership and provider removal: cancel, revision conflict, linked-only deletion, and chat preservation\n");return 0;
}
