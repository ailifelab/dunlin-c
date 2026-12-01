/* Owned GTK login integration. Native account engines and real loopback socket;
 * trusted HTTP/browser/vault peers replace only external host boundaries. */
#include "ui.h"
#include "dunlin/native_vault_linux.h"
#include <gio/gio.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
static GMutex peer_lock;
static GHashTable *vault;
static UiJson *initial;
static gint saved,authorized,stalled,launches,presented;
static gboolean kimi,reject_authorization,poll_failure_once,poll_denied;
static gint poll_errors_seen,storage_failure_after_poll;
static char *owned_root;
static gint behavior,release_old; /* 0 success, 1 launch failure, 2 pending, 3 stale failure */
static char *copy_json(UiJson *j){char *s=strdup(json_object_to_json_string_ext(j,JSON_C_TO_STRING_PLAIN));json_object_put(j);return s;}
static int peer_load(void *raw,const char *key,char **out){if(g_atomic_int_get(&storage_failure_after_poll)&&g_atomic_int_get(&poll_errors_seen)){*out=NULL;return 0;}if(g_getenv("DUNLIN_ACCOUNT_TEST_REAL_VAULT"))return dc_linux_vault_load(raw,key,out);g_mutex_lock(&peer_lock);const char *value=g_hash_table_lookup(vault,key);*out=value?strdup(value):NULL;g_mutex_unlock(&peer_lock);return 1;}
static int peer_save(void *raw,const char *key,const char *value){if(g_getenv("DUNLIN_ACCOUNT_TEST_REAL_VAULT")){int ok=dc_linux_vault_save(raw,key,value);if(ok&&value&&!g_str_has_suffix(key,"-device")&&!g_str_has_suffix(key,"-host")&&!g_str_has_suffix(key,"-client"))g_atomic_int_set(&saved,1);return ok;}g_mutex_lock(&peer_lock);if(value)g_hash_table_replace(vault,g_strdup(key),g_strdup(value));else g_hash_table_remove(vault,key);g_mutex_unlock(&peer_lock);if(value&&!g_str_has_suffix(key,"-device")&&!g_str_has_suffix(key,"-host")&&!g_str_has_suffix(key,"-client"))g_atomic_int_set(&saved,1);return 1;}
static char *peer_http(void *raw,const char *method,const char *url,const char *token,const char *body,long *status){
 (void)raw;(void)method;(void)token;*status=200;UiJson *answer=json_object_new_object();
 if(g_str_has_suffix(url,"/models")){json_object_put(answer);return g_strdup(kimi?"{\"data\":[{\"id\":\"kimi-for-coding\"}]}":"{\"data\":[{\"id\":\"deepseek-flash\"}]}");}
 if(g_str_has_suffix(url,"/auth_init")){
  if(reject_authorization){*status=503;json_object_put(answer);return NULL;}
  UiJson *init=json_tokener_parse(body);if(g_getenv("DUNLIN_ACCOUNT_TEST_REAL_BROWSER")){char *path=g_build_filename(owned_root,"browser-fixture.json",NULL);UiJson *data=json_object_new_object();ui_string(data,"kind","deepseek");ui_string(data,"redirect",ui_text(init,"redirect_uri"));ui_string(data,"state",ui_text(init,"state"));char *encoded=copy_json(data);g_assert_true(g_file_set_contents(path,encoded,-1,NULL));g_free(encoded);g_free(path);}g_mutex_lock(&peer_lock);json_object_put(initial);initial=init;g_mutex_unlock(&peer_lock);
  ui_string(answer,"authorize_url","https://platform.deepseek.com/dsh/authorize?authorize_id=owned");ui_string(answer,"authorize_id","owned");json_object_object_add(answer,"expires_in",json_object_new_int(600));
 }else if(g_str_has_suffix(url,"/auth_exchange")){
  UiJson *q=json_tokener_parse(body);g_assert_cmpstr(ui_text(q,"code"),==,"owned-code");json_object_put(q);ui_string(answer,"token","OWNED_LOGIN_TOKEN");ui_string(answer,"authorized_url","https://platform.deepseek.com/dsh/authorized");
 }else if(g_str_has_suffix(url,"/auth_cancel")){
 }else if(g_str_has_suffix(url,"/device_authorization")){
  if(reject_authorization){*status=503;return copy_json(answer);}
  if(g_getenv("DUNLIN_ACCOUNT_TEST_REAL_BROWSER")){char *path=g_build_filename(owned_root,"browser-fixture.json",NULL);g_assert_true(g_file_set_contents(path,"{\"kind\":\"kimi\"}",-1,NULL));g_free(path);}
  ui_string(answer,"device_code","owned-device");ui_string(answer,"user_code","OWNED-CODE");ui_string(answer,"verification_uri_complete","https://www.kimi.com/code/login?user_code=OWNED-CODE");json_object_object_add(answer,"expires_in",json_object_new_int(600));json_object_object_add(answer,"interval",json_object_new_int(1));
 }else if(g_str_has_suffix(url,"/token")){
  if(poll_denied){*status=403;ui_string(answer,"error","access_denied");return copy_json(answer);}
  if(poll_failure_once&&g_atomic_int_compare_and_exchange(&poll_errors_seen,0,1)){*status=0;json_object_put(answer);return NULL;}
  if(g_getenv("DUNLIN_ACCOUNT_TEST_REAL_BROWSER")){char *path=g_build_filename(owned_root,"browser-authorized",NULL);if(g_file_test(path,G_FILE_TEST_EXISTS))g_atomic_int_set(&authorized,1);g_free(path);}
  if(!g_atomic_int_get(&authorized)){*status=400;ui_string(answer,"error","authorization_pending");}
  else{ui_string(answer,"access_token","OWNED_KIMI_TOKEN");ui_string(answer,"refresh_token","OWNED_REFRESH_TOKEN");ui_string(answer,"token_type","Bearer");json_object_object_add(answer,"expires_in",json_object_new_int(3600));}
 }else g_error("Unexpected owned peer path");
 if(!kimi){UiJson *wrap=json_object_new_object(),*data=json_object_new_object();json_object_object_add(wrap,"code",json_object_new_int(0));json_object_object_add(data,"biz_code",json_object_new_int(0));json_object_object_add(data,"biz_data",answer);json_object_object_add(wrap,"data",data);answer=wrap;}
 return copy_json(answer);
}
static dc_deepseek_account *peer_deepseek_open(const char *d,const dc_deepseek_vault *v,const dc_deepseek_http *h){(void)h;dc_deepseek_http t={NULL,peer_http};return dc_deepseek_account_open(d,v,&t);}
static dc_plan_account *peer_plan_open(const char *d,const char *kind,const dc_plan_vault *v,const dc_plan_http *h){(void)h;dc_plan_http t={NULL,peer_http};return dc_plan_account_open(d,kind,v,&t);}
static gboolean browser_wait(GCancellable *cancel){
 g_atomic_int_inc(&launches);g_atomic_int_set(&authorized,1);
 if(!kimi){
  g_mutex_lock(&peer_lock);char *uri=g_strdup(ui_text(initial,"redirect_uri")),*state=g_strdup(ui_text(initial,"state"));g_mutex_unlock(&peer_lock);int port=0;g_assert_cmpint(sscanf(uri,"http://127.0.0.1:%d/oauth/callback",&port),==,1);g_free(uri);
  int fd=socket(AF_INET,SOCK_STREAM,0);struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(port),.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};g_assert_cmpint(connect(fd,(struct sockaddr*)&addr,sizeof addr),==,0);char *request=g_strdup_printf("GET /oauth/callback?state=%s&code=owned-code HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n\r\n",state,port);g_free(state);g_assert_cmpint(send(fd,request,strlen(request),0),==,(int)strlen(request));g_free(request);
  /* Wait for the native engine to service the callback, without blocking the
   * browser's host caller forever if the old GTK implementation deadlocks. */
  gint64 end=g_get_monotonic_time()+5000000;while(!g_atomic_int_get(&saved)&&g_get_monotonic_time()<end&&!(cancel&&g_cancellable_is_cancelled(cancel)))g_usleep(1000);
  if(g_atomic_int_get(&saved)){struct timeval timeout={.tv_sec=2};setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout);char response[4096]={0};size_t used=0;while(used<sizeof response-1&&!strstr(response,"\r\n\r\n")){ssize_t n=recv(fd,response+used,sizeof response-1-used,0);if(n<=0)break;used+=(size_t)n;response[used]=0;}g_assert_cmpuint(used,>,0);g_assert_true(g_str_has_prefix(response,"HTTP/1.1 200 OK"));g_assert_null(strstr(response,"Location:"));g_assert_null(strstr(response,"OWNED_LOGIN_TOKEN"));}
  close(fd);
 }else{
  gint64 end=g_get_monotonic_time()+5000000;while(!g_atomic_int_get(&saved)&&g_get_monotonic_time()<end&&!(cancel&&g_cancellable_is_cancelled(cancel)))g_usleep(1000);
 }
 if(!g_atomic_int_get(&saved)&&!(cancel&&g_cancellable_is_cancelled(cancel)))g_atomic_int_set(&stalled,1);
 return g_atomic_int_get(&saved);
}
static gboolean peer_sync_launch(GtkWindow *w,const char *uri,guint32 time,GError **error){(void)w;(void)uri;(void)time;(void)error;return browser_wait(NULL);}
static void browser_worker(GTask *task,gpointer source,gpointer data,GCancellable *cancel){
 (void)source;gint mode=GPOINTER_TO_INT(data);
 if(mode){g_atomic_int_inc(&launches);if(mode==2||mode==3){gint64 until=g_get_monotonic_time()+10000000;while(!g_cancellable_is_cancelled(cancel)&&g_get_monotonic_time()<until)g_usleep(1000);if(mode==3)while(!g_atomic_int_get(&release_old)&&g_get_monotonic_time()<until)g_usleep(1000);}
  g_task_return_new_error(task,G_IO_ERROR,(mode==2||mode==4)?G_IO_ERROR_CANCELLED:G_IO_ERROR_NOT_SUPPORTED,"Owned launcher outcome");
 }else g_task_return_boolean(task,browser_wait(cancel));
}
static void peer_async_launch(const char *uri,GAppLaunchContext *context,GCancellable *cancel,GAsyncReadyCallback callback,gpointer data){if(g_getenv("DUNLIN_ACCOUNT_TEST_REAL_BROWSER")){g_atomic_int_inc(&launches);g_app_info_launch_default_for_uri_async(uri,context,cancel,callback,data);return;}GTask *task=g_task_new(NULL,cancel,callback,data);g_task_set_task_data(task,GINT_TO_POINTER(behavior),NULL);if(behavior==3)g_task_set_check_cancellable(task,FALSE);g_task_run_in_thread(task,browser_worker);g_object_unref(task);}
static gboolean peer_launch_finish(GAsyncResult *result,GError **error){if(g_getenv("DUNLIN_ACCOUNT_TEST_REAL_BROWSER"))return g_app_info_launch_default_for_uri_finish(result,error);return g_task_propagate_boolean(G_TASK(result),error);}
static void peer_present(GtkWindow *window){g_atomic_int_inc(&presented);gtk_window_present(window);}
#define dc_linux_vault_load peer_load
#define dc_linux_vault_save peer_save
#define dc_deepseek_account_open peer_deepseek_open
#define dc_plan_account_open peer_plan_open
#define gtk_show_uri_on_window peer_sync_launch
#define g_app_info_launch_default_for_uri_async peer_async_launch
#define g_app_info_launch_default_for_uri_finish peer_launch_finish
#define gtk_window_present peer_present
#include "../deepseek.c"
#undef gtk_window_present
void copilot_status(LinuxClient *c,const gchar *message){(void)c;(void)message;}
void copilot_settings_refresh(LinuxClient *c){(void)c;}
static GtkWidget *find(GtkWidget *w,const char *name){if(GTK_IS_BUTTON(w)&&!g_strcmp0(gtk_button_get_label(GTK_BUTTON(w)),name))return w;if(!GTK_IS_CONTAINER(w))return NULL;GList *children=gtk_container_get_children(GTK_CONTAINER(w));GtkWidget *result=NULL;for(GList *p=children;p&&!result;p=p->next)result=find(p->data,name);g_list_free(children);return result;}
static GtkWidget *dialog(void){GList *windows=gtk_window_list_toplevels();GtkWidget *result=NULL;for(GList *p=windows;p;p=p->next)if(GTK_IS_DIALOG(p->data)&&gtk_widget_get_visible(p->data)){result=p->data;break;}g_list_free(windows);return result;}
static void labels(GtkWidget *w,gpointer unused){(void)unused;if(GTK_IS_LABEL(w))g_print("owned-status: %s\n",gtk_label_get_text(GTK_LABEL(w)));if(GTK_IS_CONTAINER(w))gtk_container_foreach(GTK_CONTAINER(w),labels,NULL);}
static gboolean has_status(GtkWidget *w,const char *text){if(GTK_IS_LABEL(w)&&!g_strcmp0(gtk_label_get_text(GTK_LABEL(w)),text))return TRUE;if(!GTK_IS_CONTAINER(w))return FALSE;GList *children=gtk_container_get_children(GTK_CONTAINER(w));gboolean found=FALSE;for(GList *p=children;p&&!found;p=p->next)found=has_status(p->data,text);g_list_free(children);return found;}
static GtkWidget *find_spinner(GtkWidget *w){
 if(GTK_IS_SPINNER(w))return w;
 if(!GTK_IS_CONTAINER(w))return NULL;
 GList *children=gtk_container_get_children(GTK_CONTAINER(w));GtkWidget *found=NULL;
 for(GList *p=children;p&&!found;p=p->next)found=find_spinner(p->data);
 g_list_free(children);return found;
}
static gboolean ready(GtkWidget *d){GtkWidget *save=find(d,"保存账号连接");return save&&gtk_widget_get_sensitive(save);}
static void pump(void){g_main_context_iteration(NULL,FALSE);g_usleep(1000);}
static void wait_launch(gint number){gint64 end=g_get_monotonic_time()+5000000;while(g_atomic_int_get(&launches)<number&&g_get_monotonic_time()<end)pump();g_assert_cmpint(g_atomic_int_get(&launches),==,number);}
static void wait_signin(GtkWidget *d,GtkWidget *sign){gint64 end=g_get_monotonic_time()+5000000;while((!has_status(d,"账号未登录。")||!gtk_widget_get_sensitive(sign))&&g_get_monotonic_time()<end)pump();g_assert_true(gtk_widget_get_sensitive(sign));}
int main(int argc,char **argv){
 gtk_init(&argc,&argv);g_mutex_init(&peer_lock);vault=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);kimi=argc>1&&!strcmp(argv[1],"kimi");const char *scenario=argc>2?argv[2]:"success";
 char *directory=g_dir_make_tmp("dunlin-login-host-XXXXXX",NULL);g_assert_nonnull(directory);owned_root=directory;
 if(g_getenv("DUNLIN_ACCOUNT_TEST_REAL_BROWSER")){char *quoted=g_shell_quote(directory);char *command=g_strdup_printf("python3 /src/dunlin-copilot/linux/tests/account_browser.py %s",quoted);g_free(quoted);GError *error=NULL;GAppInfo *app=g_app_info_create_from_commandline(command,"Owned authorization browser",G_APP_INFO_CREATE_SUPPORTS_URIS,&error);g_assert_no_error(error);g_assert_nonnull(app);g_assert_true(g_app_info_set_as_default_for_type(app,"x-scheme-handler/https",&error));g_assert_no_error(error);g_object_unref(app);g_free(command);}
 LinuxClient c={0};c.data_dir=directory;c.window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));g_mutex_init(&c.lock);c.store=dc_open(directory);g_assert_nonnull(c.store);
 UiJson *seed=json_tokener_parse("{\"op\":\"config.save\",\"revision\":0,\"providers\":[{\"id\":\"kept\",\"name\":\"Kept provider\",\"endpoint\":\"http://127.0.0.1:9/v1\",\"protocolName\":\"chat\",\"authentication\":\"none\"}],\"models\":[{\"id\":\"kept-model\",\"name\":\"Kept model\",\"providerID\":\"kept\",\"model\":\"owned\",\"endpoint\":\"http://127.0.0.1:9/v1\",\"protocolName\":\"chat\",\"authentication\":\"none\",\"maxOutput\":256}]}");UiJson *base=ui_call(&c,UI_WORKSPACE,seed);g_assert_nonnull(base);char *kept=copy_json(json_object_get(json_object_array_get_idx(ui_get(base,"models"),0)));json_object_put(base);
 GtkWidget *settings=gtk_window_new(GTK_WINDOW_TOPLEVEL),*opener=gtk_button_new_with_label("Owned account opener");
 gtk_window_set_transient_for(GTK_WINDOW(settings),c.window);gtk_container_add(GTK_CONTAINER(settings),opener);
 gtk_widget_show(GTK_WIDGET(c.window));gtk_widget_show_all(settings);
 gboolean fallback=!strcmp(scenario,"fallback"),auth_failure=!strcmp(scenario,"authorization-failure");
 account_ui_open(fallback?NULL:GTK_BUTTON(opener),&c,kimi?"kimi":NULL);GtkWidget *d=dialog();g_assert_nonnull(d);
 g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(d))==(fallback?c.window:GTK_WINDOW(settings)));g_assert_true(gtk_window_get_modal(GTK_WINDOW(d)));
 GtkWidget *sign=find(d,kimi?"网页登录 Kimi Code…":"网页登录 DeepSeek…");wait_signin(d,sign);
 GtkWidget *spinner=find_spinner(d);g_assert_nonnull(spinner);g_assert_false(gtk_widget_get_visible(spinner));
 poll_denied=!strcmp(scenario,"poll-denied");poll_failure_once=!strcmp(scenario,"poll-retry")||!strcmp(scenario,"poll-storage");g_atomic_int_set(&storage_failure_after_poll,!strcmp(scenario,"poll-storage"));reject_authorization=auth_failure;behavior=!strcmp(scenario,"chooser-cancel")?4:!strcmp(scenario,"failure")?1:!strcmp(scenario,"retry")?3:(!strcmp(scenario,"cancel")||!strcmp(scenario,"close"))?2:0;gtk_button_clicked(GTK_BUTTON(sign));
 gboolean animating=FALSE;g_object_get(spinner,"active",&animating,NULL);
 g_assert_true(animating);g_assert_true(gtk_widget_get_visible(spinner));
 g_assert_true(has_status(d,"正在获取授权链接…"));g_assert_false(gtk_widget_get_sensitive(sign));
 if(auth_failure){const char *notice=kimi?"官方账号授权未完成，请检查网络后重新登录；若官方页面拒绝授权，请核对账号套餐资格。原连接保留。":"账号操作未完成，请检查连接后重试。";gint64 until=g_get_monotonic_time()+5000000;while(!has_status(d,notice)&&g_get_monotonic_time()<until)pump();g_assert_true(has_status(d,notice));g_assert_cmpint(g_atomic_int_get(&launches),==,0);g_assert_true(gtk_widget_get_sensitive(sign));g_assert_false(ready(d));}
 else wait_launch(1);
 g_assert_false(gtk_widget_get_visible(spinner));
 g_object_get(spinner,"active",&animating,NULL);g_assert_false(animating);
 if(!strcmp(scenario,"close")){gpointer weak_dialog=d;g_object_add_weak_pointer(G_OBJECT(d),&weak_dialog);gtk_widget_destroy(settings);settings=NULL;g_assert_null(weak_dialog);d=NULL;}
 else if(!strcmp(scenario,"cancel")||!strcmp(scenario,"retry")){
  gtk_button_clicked(GTK_BUTTON(find(d,"取消登录")));wait_signin(d,sign);
  if(!strcmp(scenario,"retry")){behavior=0;gtk_button_clicked(GTK_BUTTON(sign));wait_launch(2);g_atomic_int_set(&release_old,1);}
 }
 if(poll_failure_once){
  const char *notice=g_atomic_int_get(&storage_failure_after_poll)?"无法访问系统钥匙串，请解锁后重试。\n设备验证码：OWNED-CODE":"连接暂时中断，正在自动重试。网页登录仍然有效，可继续在官方页面完成授权。\n设备验证码：OWNED-CODE";
  gint64 until=g_get_monotonic_time()+5000000;
  while(!has_status(d,notice)&&g_get_monotonic_time()<until)pump();
  g_assert_true(has_status(d,notice));  g_assert_cmpint(g_atomic_int_get(&poll_errors_seen),==,1);g_assert_true(gtk_widget_get_sensitive(find(d,"取消登录")));g_assert_false(gtk_widget_get_sensitive(sign));g_assert_cmpint(g_atomic_int_get(&launches),==,1);g_assert_false(ready(d));g_atomic_int_set(&storage_failure_after_poll,0);
 }
 if(poll_denied){gint64 until=g_get_monotonic_time()+5000000;while(!has_status(d,"官方未授予本次登录权限，原连接保留。")&&g_get_monotonic_time()<until)pump();g_assert_true(has_status(d,"官方未授予本次登录权限，原连接保留。"));g_assert_true(gtk_widget_get_sensitive(sign));g_assert_false(ready(d));g_assert_false(gtk_widget_get_sensitive(find(d,"取消登录")));g_assert_cmpint(g_atomic_int_get(&launches),==,1);}
 gboolean expect_success=!strcmp(scenario,"success")||!strcmp(scenario,"retry")||fallback||poll_failure_once;
 if(expect_success){gint64 end=g_get_monotonic_time()+10000000;while(!ready(d)&&g_get_monotonic_time()<end)pump();if(!ready(d))labels(d,NULL);g_assert_true(ready(d));g_assert_cmpint(g_atomic_int_get(&stalled),==,0);g_assert_cmpint(g_atomic_int_get(&presented),>,0);g_assert_false(has_status(d,"系统浏览器未能打开，请检查默认浏览器后重试。原账号连接保留。"));gtk_button_clicked(GTK_BUTTON(find(d,"保存账号连接")));}
 else if(!strcmp(scenario,"chooser-cancel")){gint64 end=g_get_monotonic_time()+5000000;while(!has_status(d,"已取消打开浏览器，原账号连接保留。")&&g_get_monotonic_time()<end)pump();g_assert_true(has_status(d,"已取消打开浏览器，原账号连接保留。"));}
 else if(!strcmp(scenario,"failure")){gint64 end=g_get_monotonic_time()+5000000;while(!has_status(d,"系统浏览器未能打开，请检查默认浏览器后重试。原账号连接保留。")&&g_get_monotonic_time()<end)pump();g_assert_true(has_status(d,"系统浏览器未能打开，请检查默认浏览器后重试。原账号连接保留。"));}
 if(expect_success&&g_getenv("DUNLIN_ACCOUNT_TEST_REAL_BROWSER")){char *path=g_build_filename(directory,"browser-done",NULL);gint64 until=g_get_monotonic_time()+5000000;while(!g_file_test(path,G_FILE_TEST_EXISTS)&&g_get_monotonic_time()<until)pump();g_assert_true(g_file_test(path,G_FILE_TEST_EXISTS));g_free(path);}
 if(d){gtk_widget_destroy(d);}
 for(int n=0;n<1000;n++){pump();}
 g_assert_cmpint(g_atomic_int_get(&saved),==,expect_success?1:0);
 UiJson *r=ui_call(&c,UI_WORKSPACE,ui_op("config.list"));g_assert_cmpuint(json_object_array_length(ui_get(r,"providers")),==,expect_success?2:1);char *after=copy_json(json_object_get(json_object_array_get_idx(ui_get(r,"models"),0)));g_assert_cmpstr(after,==,kept);g_free(kept);g_free(after);
 if(expect_success){UiJson *providers=ui_get(r,"providers"),*provider=json_object_array_get_idx(providers,1);gint before_launch=g_atomic_int_get(&launches);char *listed=copilot_account_models(directory,ui_text(provider,"authentication"),ui_text(provider,"credentialID"));UiJson *inventory=listed?json_tokener_parse(listed):NULL;g_assert_true(json_object_get_boolean(ui_get(inventory,"ok")));g_assert_cmpuint(json_object_array_length(ui_get(inventory,"models")),==,1);json_object_put(inventory);dc_free(listed);g_assert_cmpint(g_atomic_int_get(&launches),==,before_launch);g_assert_null(copilot_account_models(directory,ui_text(provider,"authentication"),"stale-reference"));}
 json_object_put(r);
 if(settings){gtk_widget_destroy(settings);}
 gtk_widget_destroy(GTK_WIDGET(c.window));dc_close(c.store);g_mutex_clear(&c.lock);g_print("PASS %s %s: actual GTK/native account engine, settings-owned modal lifecycle, browser outcome isolation, existing model retention, vault=%s\n",kimi?"Kimi":"DeepSeek",scenario,g_getenv("DUNLIN_ACCOUNT_TEST_REAL_VAULT")?"Secret Service":"owned memory peer");g_hash_table_destroy(vault);json_object_put(initial);g_mutex_clear(&peer_lock);g_free(directory);return 0;
}
