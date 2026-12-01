/* Actual settings/MCP controllers in owned GTK windows; no real credentials. */
#include "ui.h"
#include "settings.h"
#include "mcp.h"
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
void copilot_status(LinuxClient *c,const gchar *text){(void)c;(void)text;}
void copilot_chat_refresh(LinuxClient *c){(void)c;}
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
 check_ofm(page,c.data_dir);
 saved=ui_call(&c,UI_WORKSPACE,ui_op("config.list"));g_assert_cmpstr(json_object_to_json_string_ext(saved,JSON_C_TO_STRING_PLAIN),==,before);json_object_put(saved);g_free(before);
 check_removal(&c,page);
 saved=ui_call(&c,UI_WORKSPACE,ui_op("config.list"));g_assert_nonnull(saved);before=g_strdup(json_object_to_json_string_ext(saved,JSON_C_TO_STRING_PLAIN));json_object_put(saved);
 GtkWidget *b=find(page,"配置 MCP 工具服务器…");g_assert_nonnull(b);copilot_mcp_open(GTK_BUTTON(b),&c);expected="MCP 工具";GtkWidget *d=find_dialog();g_assert_nonnull(d);g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(d))==owner);
 gpointer weak=d;g_object_add_weak_pointer(G_OBJECT(d),&weak);gtk_widget_destroy(settings);g_assert_null(weak);
 for(int i=0;i<20;i++)g_main_context_iteration(NULL,FALSE);
 saved=ui_call(&c,UI_WORKSPACE,ui_op("config.list"));g_assert_cmpstr(json_object_to_json_string_ext(saved,JSON_C_TO_STRING_PLAIN),==,before);json_object_put(saved);g_free(before);
 gtk_widget_destroy(GTK_WIDGET(c.window));dc_close(c.store);g_mutex_clear(&c.lock);g_free(c.data_dir);g_print("PASS GTK settings dialog ownership and provider removal: cancel, revision conflict, linked-only deletion, and chat preservation\n");return 0;
}
