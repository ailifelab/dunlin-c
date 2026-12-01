#include "dunlin/native_vault_linux.h"
#include "deepseek.h"
#include "ui.h"
#include "settings.h"
#include <libsecret/secret.h>
#include <stdlib.h>
#include <string.h>

static int vault_load(void *directory,const char *key,char **value){dc_linux_vault vault={"org.dunlin.Copilot.Provider",directory,0};return dc_linux_vault_load(&vault,key,value);}
static int vault_save(void *directory,const char *key,const char *value){dc_linux_vault vault={"org.dunlin.Copilot.Provider",directory,0};return dc_linux_vault_save(&vault,key,value);}
static dc_plan_account *plan_open(char *directory,const char *kind){dc_plan_vault vault={directory,vault_load,vault_save};return dc_plan_account_open(directory,kind,&vault,NULL);}
char *copilot_plan_resolve(LinuxClient *c,const char *kind,const char *id){char *directory=realpath(c->data_dir,NULL);if(!directory)return NULL;dc_plan_account *a=plan_open(directory,kind);char *secret=a?dc_plan_account_resolve(a,id):NULL;dc_plan_account_close(a);free(directory);return secret;}
static dc_deepseek_account *account_open(char *directory){dc_deepseek_vault vault={directory,vault_load,vault_save};return dc_deepseek_account_open(directory,&vault,NULL);}
char *copilot_deepseek_resolve(LinuxClient *c,const char *id){char *directory=realpath(c->data_dir,NULL);if(!directory)return NULL;dc_deepseek_account *a=account_open(directory);char *secret=a?dc_deepseek_account_resolve(a,id):NULL;dc_deepseek_account_close(a);free(directory);return secret;}
void copilot_deepseek_reject(LinuxClient *c,const char *secret){if(!secret)return;char *directory=realpath(c->data_dir,NULL);if(!directory)return;dc_deepseek_account *a=account_open(directory);if(a)dc_deepseek_account_reject(a,secret);dc_deepseek_account_close(a);free(directory);}

/* Use the native account modules for entitlement/model mapping. Refreshing an
 * already configured account is not a request to open its login manager. */
char *copilot_account_models(const char *directory,const char *auth,const char *reference){
 char *resolved=realpath(directory,NULL),*secret=NULL,*raw=NULL;
 if(!resolved||!reference||!*reference){free(resolved);return NULL;}
 gboolean deepseek=!strcmp(auth,"deepseek-account");
 dc_deepseek_account *a=deepseek?account_open(resolved):NULL;
 dc_plan_account *p=!deepseek&&(!strcmp(auth,"kimi-account")||!strcmp(auth,"chatgpt-account"))?plan_open(resolved,!strcmp(auth,"kimi-account")?"kimi":"chatgpt"):NULL;
 if(a)secret=dc_deepseek_account_resolve(a,reference);
 if(p)secret=dc_plan_account_resolve(p,reference);
 if(secret){if(a)raw=dc_deepseek_account_request(a,"{\"op\":\"models\"}");else raw=dc_plan_account_request(p,"{\"op\":\"models\"}");for(volatile char *v=secret;*v;v++)*v=0;dc_free(secret);}
 UiJson *reply=raw?json_tokener_parse(raw):NULL;
 if(deepseek&&json_object_get_boolean(ui_get(reply,"ok"))){UiJson *models=ui_get(reply,"data");if(json_object_is_type(models,json_type_array))json_object_object_add(reply,"models",json_object_get(models));else json_object_object_add(reply,"ok",json_object_new_boolean(0));}
 char *result=reply?strdup(json_object_to_json_string_ext(reply,JSON_C_TO_STRING_PLAIN)):NULL;json_object_put(reply);
 dc_free(raw);dc_deepseek_account_close(a);dc_plan_account_close(p);free(resolved);return result;
}

typedef struct {
    gint refs;LinuxClient *client;char *directory;dc_deepseek_account *account;dc_plan_account *plan;const char *kind;
    GtkWidget *dialog,*status,*spinner,*signin,*logout,*cancel,*combo,*refresh,*apply;
    UiJson *models;GHashTable *selected;char *credential;gboolean closed,working,signed_in,connected;guint timer,generation;GCancellable *browser;gboolean waiting_browser,browser_failed,browser_cancelled;GMutex lock;
} AccountUI;
typedef struct {AccountUI *ui;char *operation,*body;UiJson *reply;} AccountJob;
static void submit(AccountUI *,const char *);
static const char *account_mode(AccountUI *u){return u->plan?(!strcmp(u->kind,"kimi")?"kimi-account":"chatgpt-account"):"deepseek-account";}
static const char *account_endpoint(AccountUI *u){return u->plan?(!strcmp(u->kind,"kimi")?"https://api.kimi.com/coding/v1":"https://api.openai.com/v1"):"https://api.deepseek.com/anthropic";}
static const char *account_protocol(AccountUI *u){return u->plan?(!strcmp(u->kind,"kimi")?"chat":"responses"):"anthropic";}
static const char *account_label(AccountUI *u){return u->plan?(!strcmp(u->kind,"kimi")?"Kimi Code":"ChatGPT / Codex"):"DeepSeek";}
static void cancel_native(AccountUI *u){if(u->plan)dc_plan_account_cancel(u->plan);else dc_deepseek_account_cancel(u->account);}
static void retain(AccountUI *u){g_atomic_int_inc(&u->refs);}
static void release(AccountUI *u){if(!g_atomic_int_dec_and_test(&u->refs))return;dc_deepseek_account_close(u->account);dc_plan_account_close(u->plan);free(u->directory);g_free(u->credential);json_object_put(u->models);g_clear_object(&u->browser);if(u->selected)g_hash_table_destroy(u->selected);g_mutex_clear(&u->lock);g_free(u);}
static const char *message(const char *code){
    if(!strcmp(code,"plan_storage_unavailable"))return "无法访问系统钥匙串，请解锁后重试。";
    if(!strcmp(code,"plan_sign_in_required")||!strcmp(code,"plan_refresh_failed"))return "请重新登录套餐账号；不会自动切换为 API 计费。";
    if(!strcmp(code,"plan_login_expired"))return "本次官方网页登录已过期，请重新发起。";
    if(!strcmp(code,"plan_authorization_failed"))return "官方账号授权未完成，请检查网络后重新登录；若官方页面拒绝授权，请核对账号套餐资格。原连接保留。";
    if(!strcmp(code,"plan_token_validation_failed"))return "官方授权结果未通过校验，未保存本次登录。请重新授权，原连接保留。";
    if(!strcmp(code,"plan_callback_unavailable"))return "无法创建本机登录回调，请检查本机网络或稍后重试。";
    if(!strcmp(code,"plan_models_unavailable"))return "未能加载账号模型列表，请检查网络与套餐权限后刷新；不需要重新配置连接。";
    if(!strcmp(code,"plan_account_busy"))return "此账号正在处理其他操作，请稍后重试。";
    if(!strcmp(code,"plan_authorization_denied"))return "官方未授予本次登录权限，原连接保留。";
    if(!strcmp(code,"plan_login_cancelled"))return "已取消本次授权，原连接保留。";
    if(!strcmp(code,"account_storage_unavailable"))return "无法访问系统钥匙串，请解锁登录会话的 Secret Service 后重试。";
    if(!strcmp(code,"account_sign_in_required"))return "请先登录 DeepSeek 账号。";
    if(!strcmp(code,"account_token_expired")||!strcmp(code,"account_listing_unauthorized"))return "账号授权可能已失效，请重新登录。";
    if(!strcmp(code,"account_login_expired"))return "本次登录已过期，请重新发起。";
    if(!strcmp(code,"account_remote_logout_unconfirmed"))return "本机已退出；远端退出尚未确认。";
    return "账号操作未完成，请检查连接后重试。";
}
typedef struct {AccountUI *ui;guint generation;GCancellable *cancel;GAppLaunchContext *context;char *uri;} BrowserJob;
static void stop_browser(AccountUI *u){if(u->browser){g_cancellable_cancel(u->browser);g_clear_object(&u->browser);}}
static void browser_opened(GObject *source,GAsyncResult *result,gpointer raw){
 (void)source;BrowserJob *job=raw;AccountUI *u=job->ui;GError *error=NULL;gboolean opened=g_app_info_launch_default_for_uri_finish(result,&error);
 if(!u->closed&&job->generation==u->generation){
  if(u->browser==job->cancel)g_clear_object(&u->browser);
  if(!opened&&u->waiting_browser){
   u->browser_cancelled=g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);u->browser_failed=!u->browser_cancelled;cancel_native(u);if(!u->working)submit(u,"cancel");gtk_label_set_text(GTK_LABEL(u->status),u->browser_cancelled?"已取消打开浏览器，原账号连接保留。":"系统浏览器未能打开，请检查默认浏览器后重试。原账号连接保留。");
  }
 }
 g_clear_error(&error);g_object_unref(job->cancel);g_object_unref(job->context);g_free(job->uri);release(u);g_free(job);
}
static void open_browser(AccountUI *u,const char *uri){
 stop_browser(u);u->browser=g_cancellable_new();BrowserJob *job=g_new0(BrowserJob,1);job->ui=u;job->generation=u->generation;job->cancel=g_object_ref(u->browser);retain(u);
 GdkAppLaunchContext *context=gdk_display_get_app_launch_context(gtk_widget_get_display(u->dialog));gdk_app_launch_context_set_timestamp(context,GDK_CURRENT_TIME);
 job->uri=g_strdup(uri);job->context=G_APP_LAUNCH_CONTEXT(context);g_app_info_launch_default_for_uri_async(job->uri,job->context,u->browser,browser_opened,job);
}
static gboolean poll_login(gpointer raw){AccountUI *u=raw;if(u->closed)return G_SOURCE_REMOVE;if(!u->working)submit(u,"poll");return G_SOURCE_CONTINUE;}
static void model_selected(GtkToggleButton *b,AccountUI *u){const char *id=g_object_get_data(G_OBJECT(b),"model-id");if(gtk_toggle_button_get_active(b))g_hash_table_add(u->selected,g_strdup(id));else g_hash_table_remove(u->selected,id);}
static void render_models(AccountUI *u){
    ui_clear(u->combo);for(gsize i=0;i<(gsize)json_object_array_length(u->models);i++){
        UiJson *v=json_object_array_get_idx(u->models,i);const char *id=ui_text(v,"id");gboolean compatible=!ui_get(v,"compatible")||json_object_get_boolean(ui_get(v,"compatible"));
        gchar *name=g_strdup_printf("%s%s",ui_text(v,"name"),compatible?"":" · 当前客户端尚不兼容");GtkWidget *b=gtk_check_button_new_with_label(name);g_free(name);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b),g_hash_table_contains(u->selected,id));gtk_widget_set_sensitive(b,compatible||g_hash_table_contains(u->selected,id));g_object_set_data_full(G_OBJECT(b),"model-id",g_strdup(id),g_free);g_signal_connect(b,"toggled",G_CALLBACK(model_selected),u);gtk_box_pack_start(GTK_BOX(u->combo),b,FALSE,FALSE,2);
    }gtk_widget_show_all(u->combo);
}
static gboolean finish_job(gpointer raw){
    AccountJob *job=raw;AccountUI *u=job->ui;
    UiJson *finished=ui_get(job->reply,"data");
    gboolean account_changed=!strcmp(job->operation,"logout") ||
        (!strcmp(job->operation,"poll") && !strcmp(ui_text(finished,"phase"),"succeeded"));
    if(account_changed && !u->client->closing && !u->client->pending_identity &&
       !g_strcmp0(u->client->data_dir,u->directory))copilot_settings_refresh(u->client);
    if(!u->closed){
        if(!strcmp(job->operation,"begin")){
            gtk_spinner_stop(GTK_SPINNER(u->spinner));
            gtk_widget_hide(u->spinner);
        }
        u->working=FALSE;UiJson *reply=job->reply,*data=ui_get(reply,"data");if(u->plan&&!strcmp(job->operation,"models"))data=ui_get(reply,"models");
        if(!json_object_get_boolean(ui_get(reply,"ok")))gtk_label_set_text(GTK_LABEL(u->status),message(ui_text(reply,"error")));
        else if(!strcmp(job->operation,"models")){
            json_object_put(u->models);u->models=json_object_get(data);render_models(u);
            gtk_label_set_text(GTK_LABEL(u->status),json_object_array_length(data)?"已登录，勾选要在聊天中显示的模型。":"未获取到当前兼容的账号模型，可刷新或重新登录。");
        }else{
            u->connected=json_object_get_boolean(ui_get(data,"signedIn"));u->signed_in=u->connected&&(!u->plan||json_object_get_boolean(ui_get(data,"planEnabled")));g_free(u->credential);u->credential=g_strdup(ui_text(data,"credentialID"));
            const char *phase=ui_text(data,"phase"),*error=ui_text(data,"error");gboolean waiting=!strcmp(phase,"waiting-browser");
            const char *status=*error?message(error):waiting?"等待官方网页授权，完成后请返回 Dunlin。":u->signed_in?(u->plan?"已连接账号套餐额度，不使用 API 密钥。":"DeepSeek 账号已登录。"):u->connected?"账号已登录，但尚未授权使用套餐额度。":"账号未登录。";
            UiJson *poll_status=ui_get(data,"pollHTTPStatus");
            if(!waiting&&*error&&poll_status)g_message("Account authorization result: provider=%s HTTP=%"G_GINT64_FORMAT" category=%.64s",account_label(u),json_object_get_int64(poll_status),ui_text(data,"pollError"));
            if(waiting&&!*error&&poll_status){
                gint64 code=json_object_get_int64(poll_status);
                if(code==0)status="连接暂时中断，正在自动重试。网页登录仍然有效，可继续在官方页面完成授权。";
                else if(!*ui_text(data,"pollError")&&(code==408||code==429||(code>=500&&code<=599)))status="官方服务暂时不可用，正在降低频率重试。网页登录仍然有效。";
            }
            const char *usercode=ui_text(data,"userCode");gchar *notice=*usercode?g_strdup_printf("%s\n设备验证码：%s",status,usercode):g_strdup(status);gtk_label_set_text(GTK_LABEL(u->status),notice);g_free(notice);
            u->waiting_browser=waiting;
            if(waiting){
                /* Polling is independent of browser/portal completion. An app
                 * chooser or delayed default browser must not stop OAuth. */
                if(!u->timer)u->timer=g_timeout_add(500,poll_login,u);
                if(!strcmp(job->operation,"begin"))open_browser(u,ui_text(data,"browserURL"));
            }else{
                if(u->timer){g_source_remove(u->timer);u->timer=0;}
                stop_browser(u);
                if(!strcmp(phase,"succeeded")&&u->signed_in&&!strcmp(job->operation,"poll")){
                    u->browser_failed=u->browser_cancelled=FALSE;gtk_window_present(GTK_WINDOW(u->dialog));
                    gtk_label_set_text(GTK_LABEL(u->status),"网页登录已完成。点击“保存账号连接”完成配置。");
                }else if(u->browser_failed)gtk_label_set_text(GTK_LABEL(u->status),"系统浏览器未能打开，请检查默认浏览器后重试。原账号连接保留。");
                else if(u->browser_cancelled)gtk_label_set_text(GTK_LABEL(u->status),"已取消打开浏览器，原账号连接保留。");
            }
            gtk_widget_set_sensitive(u->cancel,waiting);
            if(!u->signed_in){json_object_put(u->models);u->models=NULL;ui_clear(u->combo);}

        }
        gtk_widget_set_sensitive(u->signin,!u->working&&!u->timer&&!u->client->busy);
        gtk_widget_set_sensitive(u->logout,!u->working&&u->connected&&!u->client->busy);
        gtk_widget_set_sensitive(u->refresh,!u->working&&u->signed_in);
        gtk_widget_set_sensitive(u->apply,!u->working&&u->signed_in&&!u->client->busy);
    }
    json_object_put(job->reply);g_free(job->body);g_free(job->operation);release(u);g_free(job);return G_SOURCE_REMOVE;
}
static gpointer work_job(gpointer raw){AccountJob *j=raw;g_mutex_lock(&j->ui->lock);char *reply=j->ui->plan?dc_plan_account_request(j->ui->plan,j->body):dc_deepseek_account_request(j->ui->account,j->body);j->reply=reply?json_tokener_parse(reply):NULL;dc_free(reply);g_mutex_unlock(&j->ui->lock);g_idle_add(finish_job,j);return NULL;}
static void submit(AccountUI *u,const char *op){
    if(u->closed||u->working)return;
    if(!strcmp(op,"begin")){
        gtk_label_set_text(GTK_LABEL(u->status),"正在获取授权链接…");
        gtk_widget_show(u->spinner);
        gtk_spinner_start(GTK_SPINNER(u->spinner));
    }
    u->working=TRUE;gtk_widget_set_sensitive(u->signin,FALSE);gtk_widget_set_sensitive(u->refresh,FALSE);gtk_widget_set_sensitive(u->apply,FALSE);retain(u);AccountJob *j=g_new0(AccountJob,1);j->ui=u;j->operation=g_strdup(op);
    UiJson *r=ui_op(u->plan&&!strcmp(op,"status")?"state":op);if(!u->plan&&!strcmp(op,"begin"))ui_string(r,"browserCompletion","local");ui_string(r,"locale",g_get_language_names()[0]);gboolean dark=FALSE;g_object_get(gtk_settings_get_default(),"gtk-application-prefer-dark-theme",&dark,NULL);ui_string(r,"theme",dark?"dark":"light");j->body=g_strdup(json_object_to_json_string_ext(r,JSON_C_TO_STRING_PLAIN));json_object_put(r);g_thread_unref(g_thread_new("deepseek-account",work_job,j));
}
static void signin(GtkButton *b,AccountUI *u){(void)b;if(u->working||u->closed)return;u->generation++;u->browser_failed=u->browser_cancelled=FALSE;stop_browser(u);submit(u,"begin");}
static void signout(GtkButton *b,AccountUI *u){(void)b;submit(u,"logout");}
static void refresh(GtkButton *b,AccountUI *u){(void)b;submit(u,"status");}
static void cancel(GtkButton *b,AccountUI *u){(void)b;u->generation++;u->waiting_browser=FALSE;u->browser_failed=u->browser_cancelled=FALSE;stop_browser(u);cancel_native(u);if(!u->working)submit(u,"cancel");}
static void add_model(GtkButton *button,AccountUI *u){
    (void)button;LinuxClient *c=u->client;if(c->busy||g_strcmp0(c->data_dir,u->directory)){gtk_label_set_text(GTK_LABEL(u->status),"身份已变化或任务正在运行，请稍后重试。");return;}
    UiJson *registry=ui_call(c,UI_WORKSPACE,ui_op("config.list"));if(!registry)return;
    UiJson *providers=ui_get(registry,"providers"),*profiles=ui_get(registry,"models"),*old=NULL;gint64 revision=1;
    for(gsize i=0;i<(gsize)json_object_array_length(providers);i++){UiJson *p=json_object_array_get_idx(providers,i);if(!strcmp(ui_text(p,"id"),account_mode(u))){old=p;revision=json_object_get_int64(ui_get(p,"credentialRevision"));if(g_strcmp0(ui_text(p,"credentialID"),u->credential)){if(revision==G_MAXINT64){gtk_label_set_text(GTK_LABEL(u->status),"凭据版本已达上限，无法安全替换。");json_object_put(registry);return;}revision++;}}}
    if(old&&strcmp(ui_text(old,"authentication"),account_mode(u))){gtk_label_set_text(GTK_LABEL(u->status),"已有同名服务商，请先在设置中核对名称。");json_object_put(registry);return;}
    UiJson *p=json_object_new_object();ui_string(p,"id",account_mode(u));ui_string(p,"name",account_label(u));ui_string(p,"routeID",account_mode(u));ui_string(p,"endpoint",account_endpoint(u));ui_string(p,"protocolName",account_protocol(u));ui_string(p,"authentication",account_mode(u));ui_string(p,"credentialID",u->credential);json_object_object_add(p,"credentialRevision",json_object_new_int64(revision));
    UiJson *next_providers=json_object_new_array();for(gsize i=0;i<(gsize)json_object_array_length(providers);i++){UiJson *row=json_object_array_get_idx(providers,i);if(strcmp(ui_text(row,"id"),account_mode(u)))json_object_array_add(next_providers,json_object_get(row));}json_object_array_add(next_providers,p);
    UiJson *next_models=json_object_new_array();
    for(gsize i=0;i<(gsize)json_object_array_length(profiles);i++){
        UiJson *row=json_object_array_get_idx(profiles,i);UiJson *copy=json_tokener_parse(json_object_to_json_string_ext(row,JSON_C_TO_STRING_PLAIN));
        if(!strcmp(ui_text(row,"providerID"),account_mode(u))){
            ui_string(copy,"credentialID",u->credential);json_object_object_add(copy,"credentialRevision",json_object_new_int64(revision));
        }json_object_array_add(next_models,copy);
    }
    UiJson *save=ui_op("config.save");json_object_object_add(save,"revision",json_object_get(ui_get(registry,"revision")));json_object_object_add(save,"models",next_models);json_object_object_add(save,"providers",next_providers);UiJson *result=ui_call(c,UI_WORKSPACE,save);
    gtk_label_set_text(GTK_LABEL(u->status),result?"账号连接已保存。请在模型区加载列表并勾选模型。":"配置保存失败，请先处理未完成回合。");if(result)copilot_settings_refresh(c);json_object_put(result);json_object_put(registry);
}
static void account_responded(GtkDialog *dialog,gint response,gpointer unused){
    (void)response;(void)unused;gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void account_destroyed(GtkWidget *dialog,AccountUI *u){
    (void)dialog;if(u->timer){g_source_remove(u->timer);u->timer=0;}
    u->closed=TRUE;u->generation++;stop_browser(u);cancel_native(u);
    /* Serialize cleanup after any in-flight operation. Each job retains the
     * account until its completion callback, including after parent closure. */
    retain(u);AccountJob *cleanup=g_new0(AccountJob,1);cleanup->ui=u;
    cleanup->operation=g_strdup("cancel");cleanup->body=g_strdup("{\"op\":\"cancel\"}");
    g_thread_unref(g_thread_new("deepseek-cancel",work_job,cleanup));release(u);
}
static void account_ui_open(GtkButton *button,LinuxClient *c,const char *kind){
    if(c->busy){copilot_status(c,"当前任务仍在运行，请先停止后管理账号。");return;}
    GtkWindow *owner=ui_window_owner(button?GTK_WIDGET(button):NULL,c->window);
    AccountUI *u=g_new0(AccountUI,1);u->refs=1;u->selected=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);u->client=c;u->kind=kind;u->directory=realpath(c->data_dir,NULL);g_mutex_init(&u->lock);if(u->directory){if(kind)u->plan=plan_open(u->directory,kind);else u->account=account_open(u->directory);}
    if(!u->account&&!u->plan){copilot_status(c,"无法打开当前身份的账号服务。");release(u);return;}
    UiJson *registry=ui_call(c,UI_WORKSPACE,ui_op("config.list")),*profiles=ui_get(registry,"models");
    for(gsize i=0;i<(gsize)json_object_array_length(profiles);i++){UiJson *m=json_object_array_get_idx(profiles,i);if(!strcmp(ui_text(m,"providerID"),account_mode(u))&&(!ui_get(m,"chatVisible")||json_object_get_boolean(ui_get(m,"chatVisible"))))g_hash_table_add(u->selected,g_strdup(ui_text(m,"model")));}json_object_put(registry);
    u->dialog=gtk_dialog_new_with_buttons(u->plan?account_label(u):"DeepSeek 账号",owner,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"关闭",GTK_RESPONSE_CLOSE,NULL);gtk_window_set_default_size(GTK_WINDOW(u->dialog),560,300);GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(u->dialog));gtk_container_set_border_width(GTK_CONTAINER(box),20);
    gtk_box_pack_start(GTK_BOX(box),ui_label("通过系统浏览器授权，使用账号当前可用的模型与额度。令牌只保存在此身份的系统钥匙串，不需要复制 API 密钥。"),FALSE,FALSE,8);
    GtkWidget *status_row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    gtk_box_pack_start(GTK_BOX(box),status_row,FALSE,FALSE,10);
    u->spinner=gtk_spinner_new();gtk_widget_set_no_show_all(u->spinner,TRUE);
    gtk_box_pack_start(GTK_BOX(status_row),u->spinner,FALSE,FALSE,0);
    u->status=ui_label("正在检查账号…");gtk_label_set_selectable(GTK_LABEL(u->status),TRUE);
    gtk_box_pack_start(GTK_BOX(status_row),u->status,TRUE,TRUE,0);
    GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);gtk_box_pack_start(GTK_BOX(box),row,FALSE,FALSE,4);u->signin=ui_button(row,u->plan?(!strcmp(u->kind,"kimi")?"网页登录 Kimi Code…":"Continue with ChatGPT"):"网页登录 DeepSeek…",G_CALLBACK(signin),u);u->cancel=ui_button(row,"取消登录",G_CALLBACK(cancel),u);u->logout=ui_button(row,"退出账号",G_CALLBACK(signout),u);
    row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);gtk_box_pack_start(GTK_BOX(box),row,FALSE,FALSE,8);u->combo=gtk_box_new(GTK_ORIENTATION_VERTICAL,4);atk_object_set_name(gtk_widget_get_accessible(u->combo),"DeepSeek 账号模型");gtk_box_pack_start(GTK_BOX(row),u->combo,TRUE,TRUE,0);u->refresh=ui_button(row,"检查账号连接",G_CALLBACK(refresh),u);u->apply=ui_button(row,"保存账号连接",G_CALLBACK(add_model),u);
    gtk_widget_set_sensitive(u->cancel,FALSE);gtk_widget_set_sensitive(u->logout,FALSE);gtk_widget_set_sensitive(u->refresh,FALSE);gtk_widget_set_sensitive(u->apply,FALSE);
    g_signal_connect(u->dialog,"response",G_CALLBACK(account_responded),NULL);
    g_signal_connect(u->dialog,"destroy",G_CALLBACK(account_destroyed),u);
    gtk_widget_show_all(u->dialog);submit(u,"status");
}

void copilot_deepseek_open(GtkButton *b,LinuxClient *c){account_ui_open(b,c,NULL);}
void copilot_kimi_open(GtkButton *b,LinuxClient *c){account_ui_open(b,c,"kimi");}
void copilot_chatgpt_open(GtkButton *b,LinuxClient *c){account_ui_open(b,c,"chatgpt");}
