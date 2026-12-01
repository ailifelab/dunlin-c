#include "chat.h"
#include "pages.h"
#include "ui.h"
#include "surface.h"
#include "settings.h"
#include <stdlib.h>
#include <string.h>

typedef struct {LinuxClient *c;GtkWidget *body,*section;gchar *assets;gboolean ready;guint timer;gint64 last_fault;} Extensions;
typedef struct {Extensions *ui;gboolean catalog;UiJson *req,*reply;} Work;
static void render(Extensions *ui);
static gboolean watch(gpointer data){
    Extensions *ui=data;LinuxClient *c=ui->c;
    if(c->busy||c->closing||c->pending_identity)return G_SOURCE_CONTINUE;
    UiJson *active=ui_call(c,UI_EXTENSIONS,ui_op("extensions.list"));
    if(!active)return G_SOURCE_CONTINUE;
    copilot_surface_check(c,active);json_object_put(active);
    UiJson *faults=ui_call(c,UI_EXTENSIONS,ui_op("extensions.faults"));
    if(faults && json_object_array_length(faults)){
        UiJson *v=json_object_array_get_idx(faults,0);gint64 latest=json_object_get_int64(ui_get(v,"id"));
        if(ui->last_fault>=0 && latest>ui->last_fault){
            gchar *msg=g_strdup_printf("插件 %s 已因异常停用。可在报错日志查看详情。",ui_text(v,"package"));copilot_status(c,msg);g_free(msg);
            copilot_settings_refresh_themes(c);if(!g_strcmp0(gtk_stack_get_visible_child_name(c->pages),"extensions"))render(ui);
        }
        ui->last_fault=latest;
    }else if(faults)ui->last_fault=0;
    json_object_put(faults);return G_SOURCE_CONTINUE;
}
static UiJson *param(GtkButton *b){return g_object_get_data(G_OBJECT(b),"args");}
static GtkWidget *action(GtkWidget *row,const char *title,GCallback cb,Extensions *ui,UiJson *r){
    GtkWidget *b=ui_button(row,title,cb,ui);g_object_set_data_full(G_OBJECT(b),"args",r,ui_json_release);return b;
}
static UiJson *reference(const char *op,UiJson *v){
    UiJson *r=ui_op(op);const char *keys[]={"package","source","version","instance"};
    for(guint i=0;i<G_N_ELEMENTS(keys);i++)if(ui_get(v,keys[i]))ui_string(r,keys[i],ui_text(v,keys[i]));
    return r;
}
static gboolean sandboxed_version(UiJson *version){
    return !strcmp(ui_text(ui_get(version,"manifest"),"permissionModel"),"sandboxed");
}
static const char *sandbox_summary(void){
    return "插件在独立的系统沙箱中读取自身安装包，并写入专用数据目录。系统限制它读取其他文件、联网或启动子进程。";
}
static void release(gpointer data){Extensions *ui=data;if(ui->timer)g_source_remove(ui->timer);g_free(ui->assets);g_free(ui);}
static void job(Extensions *,gboolean,UiJson *);
static void compatibility_review_dialog(Extensions *,UiJson *);

static const char *compatibility_error(const char *code){
    if(!strcmp(code,"cancelled"))return "已取消兼容环境操作。";
    if(!strcmp(code,"compatibility_switch_plan_changed"))return "引擎或插件状态已变化，请重新审核。";
    if(!strcmp(code,"compatibility_storage_checkpoint_failed")||!strcmp(code,"compatibility_storage_review_unavailable"))
        return "无法保存切换前的插件资料，当前环境仍可使用。";
    if(!strcmp(code,"compatibility_storage_recovery_unavailable"))return "无法验证此前的插件客户端资料。";
    if(!strcmp(code,"compatibility_profile_unsupported"))return "兼容环境包含无法迁移的资料，请保留原环境。";
    if(!strcmp(code,"compatibility_profile_stage_failed")||!strcmp(code,"compatibility_profile_changed"))
        return "无法确认候选资料与审核一致，当前环境仍可使用。";
    if(!strcmp(code,"compatibility_profile_recovery_unavailable")||!strcmp(code,"compatibility_profile_unavailable"))
        return "无法验证已保留的兼容环境资料。";
    if(!strcmp(code,"compatibility_current_engine_changed")||!strcmp(code,"compatibility_saved_identity_changed"))
        return "已选引擎或兼容资产的内容发生变化。";
    if(!strcmp(code,"compatibility_candidate_identity_unavailable")||!strcmp(code,"compatibility_candidate_identity_changed"))
        return "无法验证所选引擎的路径与内容。";
    if(!strcmp(code,"compatibility_engine_already_selected"))return "已在使用所选引擎。";
    if(!strcmp(code,"compatibility_asset_release_unavailable"))return "所选资产的来源已停用，或版本已撤回。";
    if(!strcmp(code,"compatibility_engine_not_running"))return "请先开启 DSH 兼容环境。";
    if(!strcmp(code,"compatibility_transition_unknown"))return "切换还需核对。请查看切换记录。";
    if(!strcmp(code,"compatibility_rollback_unavailable"))return "此前引擎已不可用，或已有更新的切换记录。";
    return code;
}
static const char *catalog_engine_status(const char *error){
    if(!strcmp(error,"cancelled"))return "已取消下载兼容资产。";
    if(!strcmp(error,"engine_asset_download_failed"))return "兼容资产下载失败，请重试。";
    if(!strcmp(error,"engine_asset_digest_mismatch")||!strcmp(error,"invalid_engine_asset_archive")||
       !strcmp(error,"engine_asset_integrity_failed"))return "兼容资产未通过完整性验证。";
    if(!strcmp(error,"catalog_changed_during_asset_download"))return "下载期间目录已变化，请重新选择版本。";
    return error;
}
static char *choose(Extensions *ui,const char *title,UiJson *versions){
    if(!json_object_is_type(versions,json_type_array)||!json_object_array_length(versions))return NULL;
    GtkWidget *d=gtk_dialog_new_with_buttons(title,ui_window_owner(ui->body,ui->c->window),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"取消",GTK_RESPONSE_CANCEL,"选择版本",GTK_RESPONSE_ACCEPT,NULL);
    GtkWidget *combo=gtk_combo_box_text_new(),*area=gtk_dialog_get_content_area(GTK_DIALOG(d));gtk_container_set_border_width(GTK_CONTAINER(area),16);
    for(gsize i=0;i<(gsize)json_object_array_length(versions);i++){
        UiJson *v=json_object_array_get_idx(versions,i);const char *version=json_object_is_type(v,json_type_string)?json_object_get_string(v):ui_text(v,"version");
        if(*version)gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo),version,version);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo),0);gtk_box_pack_start(GTK_BOX(area),combo,FALSE,FALSE,0);gtk_widget_show_all(d);
    char *s=gtk_dialog_run(GTK_DIALOG(d))==GTK_RESPONSE_ACCEPT?g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo))):NULL;gtk_widget_destroy(d);return s;
}
static const char *catalog_refresh_status(const char *error){
    if(!strcmp(error,"cancelled"))return "已取消目录同步。";
    if(!strcmp(error,"catalog_download_failed"))return "目录下载未完成，已保留上次验签的目录。";
    if(!strcmp(error,"catalog_page_mismatch")||!strcmp(error,"catalog_cursor_cycle")||!strcmp(error,"invalid_catalog_cursor_url"))
        return "目录分页信息不一致，已保留上次验签的目录。";
    if(!strcmp(error,"catalog_page_limit"))return "目录页数超过限制，已保留上次验签的目录。";
    if(!strcmp(error,"cached_catalog_expired")||!strcmp(error,"invalid_or_expired_catalog"))
        return "目录无效或已过期，请刷新签名目录。";
    if(!strcmp(error,"invalid_signature_or_envelope"))return "目录签名未通过，请核对来源公钥。";
    if(!strcmp(error,"catalog_revision_rollback_or_conflict")||!strcmp(error,"immutable_catalog_version_changed"))
        return "目录修订回退或内容与已验签版本冲突，已保留上次验签的目录。";
    return error;
}
static const char *catalog_dependency_status(const char *error){
    if(!strcmp(error,"catalog_dependency_cycle"))return "依赖形成循环。";
    if(!strcmp(error,"catalog_dependency_version_conflict"))return "同一软件包要求不同版本。";
    if(!strcmp(error,"catalog_dependency_limit"))return "所需依赖超过目录容量。";
    if(!strcmp(error,"invalid_catalog_dependency"))return "存在无效或跨来源依赖。";
    if(!strcmp(error,"version_withdrawn"))return "发布者已撤回所需版本。";
    if(!strcmp(error,"version_missing"))return "签名目录中没有所需版本。";
    if(!strcmp(error,"platform_or_architecture_unsupported"))return "所需版本不支持当前系统或处理器。";
    if(!strcmp(error,"catalog_plan_changed")||!strcmp(error,"catalog_install_state_changed")||!strcmp(error,"invalid_catalog_plan_digest"))
        return "目录或本地版本已变化，请重新查看依赖方案。";
    if(!strcmp(error,"catalog_dependency_unavailable"))return "缺少可用的精确依赖版本。";
    if(!strcmp(error,"catalog_install_state_unknown"))return "安装结果待核对，请重新读取本地库。";
    if(!strcmp(error,"package_download_failed"))return "软件包下载未完成。";
    if(!strcmp(error,"package_digest_mismatch"))return "下载的软件包与验签摘要不一致。";
    return catalog_refresh_status(error);
}
static void catalog_dependency_dialog(Extensions *ui,UiJson *reply){
    gboolean ok=json_object_get_boolean(ui_get(reply,"ok"));
    const char *title=ok?"依赖方案":"无法生成依赖方案";
    GtkWidget *dialog=gtk_dialog_new_with_buttons(title,ui_window_owner(ui->body,ui->c->window),
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"关闭",GTK_RESPONSE_CLOSE,NULL);
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(area),16);
    UiJson *data=ui_get(reply,"data");
    if(ok){
        GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*summary=gtk_box_new(GTK_ORIENTATION_VERTICAL,10);
        gtk_box_pack_start(GTK_BOX(area),scroll,TRUE,TRUE,0);
        gtk_container_add(GTK_CONTAINER(scroll),summary);
        gtk_window_set_default_size(GTK_WINDOW(dialog),580,400);
        gchar *source=g_strdup_printf("目录修订 %s · %s",ui_text(data,"revision"),ui_text(data,"keyID"));
        gtk_box_pack_start(GTK_BOX(summary),ui_label(source),FALSE,FALSE,0);
        g_free(source);
        UiJson *items=ui_get(data,"items"),*installed=ui_get(data,"installed");
        for(size_t i=0;i<json_object_array_length(items);i++){
            UiJson *item=json_object_array_get_idx(items,i);
            gchar *description=g_strdup_printf("%s · %s",ui_text(item,"displayName"),ui_text(item,"version"));
            gboolean local=FALSE;
            for(size_t k=0;k<json_object_array_length(installed)&&!local;k++)
                local=!strcmp(ui_text(item,"package"),json_object_get_string(json_object_array_get_idx(installed,k)));
            gchar *detail=g_strdup_printf("%s包 SHA-256 %s\n清单 SHA-256 %s",local?"已在本地库\n":"",
                                         ui_text(item,"digest"),ui_text(item,"manifestDigest"));
            ui_row(summary,description,detail);
            g_free(description);g_free(detail);
        }
        gchar *digest_text=g_strdup_printf("方案摘要 %s",ui_text(data,"planDigest"));
        GtkWidget *digest=ui_label(digest_text);
        g_free(digest_text);
        gtk_label_set_selectable(GTK_LABEL(digest),TRUE);
        gtk_box_pack_start(GTK_BOX(summary),digest,FALSE,FALSE,0);
        if(json_object_array_length(items))gtk_dialog_add_button(GTK_DIALOG(dialog),"安装所列版本",GTK_RESPONSE_APPLY);
    }else{
        const char *error=reply?catalog_dependency_status(ui_text(reply,"error")):"扩展服务不可用。";
        gtk_box_pack_start(GTK_BOX(area),ui_label(error),FALSE,FALSE,0);
        if(*ui_text(data,"package")){
            gchar *target=g_strdup_printf("%s %s",ui_text(data,"package"),ui_text(data,"version"));
            gtk_box_pack_start(GTK_BOX(area),ui_label(target),FALSE,FALSE,0);
            g_free(target);
        }
    }
    gtk_widget_show_all(dialog);
    int response=gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    if(response==GTK_RESPONSE_APPLY&&ok){
        UiJson *install=ui_op("catalog.installPlan");
        const char *const keys[]={"source","package","version","planDigest"};
        for(size_t i=0;i<G_N_ELEMENTS(keys);i++)ui_string(install,keys[i],ui_text(data,keys[i]));
        job(ui,TRUE,install);
    }
}
static void catalog_install_dialog(Extensions *ui,UiJson *reply){
    gboolean ok=json_object_get_boolean(ui_get(reply,"ok"));
    UiJson *data=ui_get(reply,"data");
    gchar *message=ok?g_strdup_printf("已安装 %zu 个版本，复用 %zu 个本地版本。",
        json_object_array_length(ui_get(data,"installed")),json_object_array_length(ui_get(data,"reused"))):
        g_strdup_printf("%s%s%s",reply?catalog_dependency_status(ui_text(reply,"error")):"安装服务不可用。",
            *ui_text(data,"package")?"\n":"",ui_text(data,"package"));
    copilot_status(ui->c,message);
    GtkWidget *dialog=gtk_dialog_new_with_buttons(ok?"安装完成":"安装失败",
        ui_window_owner(ui->body,ui->c->window),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
        "关闭",GTK_RESPONSE_CLOSE,NULL);
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(area),16);
    gtk_box_pack_start(GTK_BOX(area),ui_label(message),FALSE,FALSE,0);
    gtk_widget_show_all(dialog);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    g_free(message);
}
static gboolean completed(gpointer data){
    Work *w=data;Extensions *ui=w->ui;LinuxClient *c=ui->c;c->busy=FALSE;copilot_chat_refresh(c);
    if(!c->closing && !c->pending_identity){
        const char *op=ui_text(w->req,"op");UiJson *result=ui_get(w->reply,"data");
        if(!strcmp(op,"catalog.planInstall")){
            copilot_status(c,"");
            catalog_dependency_dialog(ui,w->reply);
        }else if(!strcmp(op,"catalog.installPlan")){
            catalog_install_dialog(ui,w->reply);
        }else if(!json_object_get_boolean(ui_get(w->reply,"ok"))){
            const char *error=w->reply?ui_text(w->reply,"error"):"扩展服务不可用。";
            const char *message=error;
            if(!strcmp(op,"catalog.refresh"))message=catalog_refresh_status(error);
            else if(!strcmp(op,"catalog.installEngineAssets"))message=catalog_engine_status(error);
            else if(g_str_has_prefix(op,"compat."))message=compatibility_error(error);
            else if(!strcmp(op,"python.configure")){
                if(!strcmp(error,"python_version_unsupported"))
                    message="插件需要 Python 3.8 或更新的 Python 3。请选择支持的解释器。";
                else if(!strcmp(error,"python_configuration_invalid"))
                    message="请输入已安装的 Python 解释器的绝对路径。";
            }
            if(!strcmp(error,"worker_os_sandbox_unavailable"))
                message="当前系统无法启用此插件所需的沙箱，插件保持停用。";
            else if(!strcmp(error,"extension_rollback_unavailable"))
                message="此前版本或配置已变化，当前记录无法恢复。";
            else if(!strcmp(error,"extension_rollback_finalization_failed")||!strcmp(error,"extension_switch_finalization_failed"))
                message="操作未能结算，请先查看版本切换记录。";
            copilot_status(c,message);
        }
        else if(!strcmp(op,"compat.plan")){
            copilot_status(c,"");
            compatibility_review_dialog(ui,result);
        }else if(!strcmp(op,"compat.switch")){
            copilot_surface_close_all(c);
            copilot_status(c,"兼容引擎已切换。");
        }else if(!strcmp(op,"catalog.installEngineAssets")){
            copilot_status(c,"兼容资产已下载并验证，可审核切换。");
        }else if(!strcmp(op,"compat.detect")){
            const char *disposition=ui_text(result,"action");gboolean upgrade=!strcmp(disposition,"outdated");
            const char *message=upgrade?"升级可能使已安装的插件不再兼容。是否继续？":!strcmp(disposition,"download")?"将下载并校验固定版本的兼容环境。":"将使用已检测到的兼容环境。";
            if(ui_confirm_on(ui_window_owner(ui->body,ui->c->window),"开启 DSH 兼容环境？",message,upgrade?"确认升级":"开启")){
                UiJson *r=ui_op("compat.enable");ui_string(r,"node",ui_text(w->req,"node"));json_object_object_add(r,"confirmUpgrade",json_object_new_boolean(upgrade));job(ui,FALSE,r);
            }
        }else if(!strcmp(op,"catalog.npm.versions")){
            char *v=choose(ui,"选择 npm 发布版本",result);
            if(v){UiJson *r=ui_op("catalog.npm.install");ui_string(r,"package",ui_text(w->req,"package"));ui_string(r,"repository",ui_text(w->req,"repository"));ui_string(r,"version",v);g_free(v);job(ui,TRUE,r);}
            else if(!result || !json_object_array_length(result))copilot_status(c,"没有可安装的版本。");
        }else copilot_status(c,strcmp(op,"extensions.restore")?"操作已完成。":"");
        if(!c->busy){
            copilot_settings_refresh_themes(c);
            if(gtk_widget_get_mapped(ui->body))render(ui);
        }
    }
    json_object_put(w->req);json_object_put(w->reply);g_free(w);return G_SOURCE_REMOVE;
}
static int approve_extension(void *data,const char *tool,const char *arguments){
    return copilot_chat_approval(data,tool,arguments);
}
static int cancelled(void *data){return g_atomic_int_get(&((LinuxClient *)data)->service_cancel);}
static gpointer worker(gpointer data){
    Work *w=data;LinuxClient *c=w->ui->c;dc_hooks hooks={.user=c,.cancelled=cancelled,.approve=approve_extension};
    const char *s=json_object_to_json_string(w->req);g_mutex_lock(&c->lock);
    char *raw=w->catalog?dc_catalog_call(c->store,s,&hooks):dc_extensions_call(c->store,s,&hooks);
    g_mutex_unlock(&c->lock);w->reply=raw?json_tokener_parse(raw):NULL;dc_free(raw);g_idle_add(completed,w);return NULL;
}
static void job(Extensions *ui,gboolean catalog,UiJson *r){
    if(ui->c->busy){copilot_status(ui->c,"请等待当前任务结束。");json_object_put(r);return;}
    Work *w=g_new0(Work,1);w->ui=ui;w->catalog=catalog;w->req=r;ui->c->busy=TRUE;copilot_chat_refresh(ui->c);g_atomic_int_set(&ui->c->service_cancel,0);
    copilot_status(ui->c,"正在处理…");g_thread_unref(g_thread_new("extensions",worker,w));
}
static void extension_confirmation_response(GtkDialog *dialog,gint response,Extensions *ui){
    UiJson *request=g_object_get_data(G_OBJECT(dialog),"extension-request");
    const char *identity=g_object_get_data(G_OBJECT(dialog),"extension-identity");
    if(response==GTK_RESPONSE_ACCEPT&&!ui->c->closing&&!ui->c->pending_identity&&
        !g_strcmp0(identity,ui->c->identity_id)){
        if(strcmp(ui_text(request,"op"),"compat.switch"))copilot_surface_close_all(ui->c);
        job(ui,FALSE,json_object_get(request));
    }
    gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void confirm_extension(Extensions *ui,UiJson *request,const char *title,const char *detail,const char *verb){
    GtkWidget *dialog=gtk_dialog_new_with_buttons(title,ui_window_owner(ui->body,ui->c->window),
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"取消",GTK_RESPONSE_CANCEL,verb,GTK_RESPONSE_ACCEPT,NULL);
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(area),16);
    gtk_box_pack_start(GTK_BOX(area),ui_label(detail),TRUE,TRUE,0);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);
    g_object_set_data_full(G_OBJECT(dialog),"extension-request",json_object_get(request),ui_json_release);
    g_object_set_data_full(G_OBJECT(dialog),"extension-identity",g_strdup(ui->c->identity_id),g_free);
    g_signal_connect(dialog,"response",G_CALLBACK(extension_confirmation_response),ui);
    gtk_widget_show_all(dialog);
}
static GtkWidget *compatibility_dialog(Extensions *ui,const char *title,const char *button,GtkWidget **list){
    GtkWidget *dialog=gtk_dialog_new_with_buttons(title,ui_window_owner(ui->body,ui->c->window),
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,button?"取消":"关闭",GTK_RESPONSE_CANCEL,NULL);
    if(button)gtk_dialog_add_button(GTK_DIALOG(dialog),button,GTK_RESPONSE_ACCEPT);
    GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    *list=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);
    gtk_container_set_border_width(GTK_CONTAINER(*list),16);
    gtk_window_set_default_size(GTK_WINDOW(dialog),670,455);
    gtk_box_pack_start(GTK_BOX(area),scroll,TRUE,TRUE,0);
    gtk_container_add(GTK_CONTAINER(scroll),*list);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);
    return dialog;
}
static void compatibility_review_dialog(Extensions *ui,UiJson *plan){
    if(!plan)return;
    gboolean rollback=ui_get(plan,"rollback")!=NULL;
    UiJson *target=ui_get(plan,"target"),*current=ui_get(plan,"current"),*affected=ui_get(plan,"affected");
    GtkWidget *list=NULL,*dialog=compatibility_dialog(ui,rollback?"审核恢复此前引擎":"审核兼容引擎切换",
                                                     rollback?"确认恢复":"确认切换",&list);
    ui_row(list,"当前引擎",ui_text(current,"path"));
    ui_row(list,"当前 SHA-256",ui_text(current,"sha256"));
    ui_row(list,"当前兼容基线",ui_text(current,"baseline"));
    ui_row(list,"目标引擎",ui_text(target,"path"));
    ui_row(list,"目标 SHA-256",ui_text(target,"sha256"));
    ui_row(list,"目标兼容基线",ui_text(target,"baseline"));
    if(g_strcmp0(ui_text(current,"assets"),ui_text(target,"assets"))){
        ui_row(list,"当前资产",ui_text(current,"assets"));
        ui_row(list,"目标资产",ui_text(target,"assets"));
    }
    ui_row(list,"资产清单 SHA-256",ui_text(target,"assetSha256"));
    UiJson *profile_files=ui_get(ui_get(plan,"workerProfile"),"files");
    if(json_object_is_type(profile_files,json_type_array)){
        gchar *summary=g_strdup_printf("%zu 项",json_object_array_length(profile_files));
        ui_row(list,"复制到独立环境的资料文件",summary);
        g_free(summary);
    }
    UiJson *snapshot=ui_get(plan,"clientStorage"),*restore=ui_get(plan,"restoreClientStorage");
    if(json_object_is_type(restore,json_type_array)&&json_object_array_length(restore)){
        ui_row(list,"将恢复这些插件的客户端资料，保留当前资料供再次回退。",NULL);
        for(size_t i=0;i<json_object_array_length(restore);i++){
            UiJson *row=json_object_array_get_idx(restore,i);
            ui_row(list,ui_text(row,"package"),ui_get(row,"sha256")?ui_text(row,"source"):"恢复为未写入");
        }
    }else if(json_object_is_type(snapshot,json_type_array)&&json_object_array_length(snapshot)){
        gchar *summary=g_strdup_printf("%zu 个插件",json_object_array_length(snapshot));
        ui_row(list,"保留供回退的客户端资料",summary);
        g_free(summary);
    }
    size_t count=json_object_is_type(affected,json_type_array)?json_object_array_length(affected):0;
    ui_row(list,count?"切换后暂停以下插件，可按原版本和配置重新启用。":"当前没有需暂停的 DSH 插件。",NULL);
    for(size_t i=0;i<count;i++){
        UiJson *item=json_object_array_get_idx(affected,i);
        gchar *title=g_strdup_printf("%s · %s",ui_text(item,"package"),ui_text(item,"version"));
        ui_row(list,title,ui_text(item,"source"));
        g_free(title);
    }
    UiJson *request=ui_op("compat.switch");
    ui_string(request,"review",ui_text(plan,"review"));
    if(rollback)json_object_object_add(request,"rollback",json_object_get(ui_get(plan,"rollback")));
    else{
        ui_string(request,"node",ui_text(target,"path"));
        const char *asset=ui_text(target,"assetDigest");
        if(asset&&*asset)ui_string(request,"assetDigest",asset);
    }
    g_object_set_data_full(G_OBJECT(dialog),"extension-request",request,ui_json_release);
    g_object_set_data_full(G_OBJECT(dialog),"extension-identity",g_strdup(ui->c->identity_id),g_free);
    g_signal_connect(dialog,"response",G_CALLBACK(extension_confirmation_response),ui);
    gtk_widget_show_all(dialog);
}
static void compatibility_pick_response(GtkDialog *dialog,gint response,Extensions *ui){
    const char *identity=g_object_get_data(G_OBJECT(dialog),"extension-identity");
    if(response==GTK_RESPONSE_ACCEPT&&!ui->c->closing&&!ui->c->pending_identity&&
        !g_strcmp0(identity,ui->c->identity_id)){
        GtkEntry *entry=g_object_get_data(G_OBJECT(dialog),"engine-path");
        UiJson *request=ui_op("compat.plan");
        ui_string(request,"node",gtk_entry_get_text(entry));
        job(ui,FALSE,request);
    }
    gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void compatibility_pick(GtkButton *button,Extensions *ui){
    (void)button;
    GtkWidget *dialog=gtk_dialog_new_with_buttons("选择目标兼容引擎",ui_window_owner(ui->body,ui->c->window),
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"取消",GTK_RESPONSE_CANCEL,
        "查看切换方案",GTK_RESPONSE_ACCEPT,NULL);
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog)),*entry=gtk_entry_new();
    gtk_window_set_default_size(GTK_WINDOW(dialog),560,-1);
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry),"目标 Node 路径");
    atk_object_set_name(gtk_widget_get_accessible(entry),"目标 Node 路径");
    gtk_container_set_border_width(GTK_CONTAINER(area),16);
    gtk_box_pack_start(GTK_BOX(area),entry,TRUE,TRUE,0);
    g_object_set_data(G_OBJECT(dialog),"engine-path",entry);
    g_object_set_data_full(G_OBJECT(dialog),"extension-identity",g_strdup(ui->c->identity_id),g_free);
    g_signal_connect(dialog,"response",G_CALLBACK(compatibility_pick_response),ui);
    gtk_widget_show_all(dialog);
}
static void compatibility_rollback(GtkButton *button,Extensions *ui){
    UiJson *request=json_object_get(param(button));
    gtk_widget_destroy(gtk_widget_get_toplevel(GTK_WIDGET(button)));
    job(ui,FALSE,request);
}
static const char *compatibility_transition_label(const char *state){
    if(!strcmp(state,"published"))return "已切换";
    if(!strcmp(state,"cancelled"))return "已取消";
    if(!strcmp(state,"failed"))return "候选准备失败";
    if(!strcmp(state,"unknown"))return "结果待核对";
    if(!strcmp(state,"stopped"))return "原引擎已停止";
    return "正在准备";
}
static void compatibility_history(GtkButton *button,Extensions *ui){
    (void)button;
    if(ui->c->busy)return;
    UiJson *rows=ui_call(ui->c,UI_EXTENSIONS,ui_op("compat.transitions"));
    if(!json_object_is_type(rows,json_type_array)){json_object_put(rows);return;}
    GtkWidget *list=NULL,*dialog=compatibility_dialog(ui,"兼容引擎切换记录",NULL,&list);
    if(!json_object_array_length(rows))ui_row(list,"暂无切换记录",NULL);
    for(size_t i=0;i<json_object_array_length(rows);i++){
        UiJson *receipt=json_object_array_get_idx(rows,i),*plan=ui_get(receipt,"plan");
        gchar *detail=g_strdup_printf("%s → %s",
            ui_text(ui_get(plan,"current"),"path"),ui_text(ui_get(plan,"target"),"path"));
        GtkWidget *row=ui_row(list,compatibility_transition_label(ui_text(receipt,"state")),detail);
        g_free(detail);
        if(json_object_get_boolean(ui_get(receipt,"oldStopped")))ui_row(list,"原引擎已确认停止",NULL);
        const char *error=ui_text(receipt,"error");
        if(*error)ui_row(list,compatibility_error(error),NULL);
        if(json_object_get_boolean(ui_get(receipt,"rollbackAvailable"))){
            UiJson *request=ui_op("compat.plan");
            json_object_object_add(request,"rollback",json_object_get(ui_get(receipt,"id")));
            action(row,"恢复此前引擎…",G_CALLBACK(compatibility_rollback),ui,request);
        }
    }
    json_object_put(rows);
    g_signal_connect_swapped(dialog,"response",G_CALLBACK(gtk_widget_destroy),dialog);
    gtk_widget_show_all(dialog);
}
static void run(GtkButton *b,Extensions *ui){
    UiJson *r=param(b);const char *op=ui_text(r,"op");
    if(!strcmp(op,"extensions.uninstall")&&!ui_confirm_on(ui_window_owner(ui->body,ui->c->window),"卸载这个插件？",ui_text(r,"package"),"卸载"))return;
    if(!strcmp(op,"extensions.bind")&&json_object_get_boolean(ui_get(r,"enabled"))){
        gboolean sandboxed=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b),"sandboxed"));
        if(sandboxed){confirm_extension(ui,r,"在系统沙箱中启用插件？",sandbox_summary(),"启用");return;}
        if(!ui_confirm_on(ui_window_owner(ui->body,ui->c->window),"允许此插件在兼容环境中运行？",
            "第三方插件可能读取项目数据或使用宿主服务。仅启用你信任的版本。","启用"))return;
    }
    if((!strcmp(op,"catalog.npm.versions")||!strcmp(op,"catalog.install")) &&
       !ui_confirm_on(ui_window_owner(ui->body,ui->c->window),"安装选中的软件包？","请核对发布者与版本。未经验证的插件请谨慎安装。","继续"))return;
    if(!strcmp(op,"extensions.bind")||!strcmp(op,"extensions.uninstall")||!strcmp(op,"compat.disable"))copilot_surface_close_all(ui->c);
    job(ui,g_str_has_prefix(op,"catalog."),json_object_get(r));
}
static void enable(GtkButton *b,Extensions *ui){
    (void)b;char *system=g_find_program_in_path("node");
    char *path=ui_prompt_on(ui_window_owner(ui->body,ui->c->window),"Node 可执行路径（留空使用托管环境）",system,FALSE);g_free(system);
    if(path){UiJson *r=ui_op("compat.detect");ui_string(r,"node",path);g_free(path);job(ui,FALSE,r);}
}
static gchar *python_suggestion(void)
{
    /* Ubuntu 18.04 installs Python 3.8 alongside its system Python 3.6. */
    const char *names[]={"python3","python3.8"};
    const char prefix[]="python3.";
    for(gsize i=0;i<G_N_ELEMENTS(names);i++){
        gchar *path=g_find_program_in_path(names[i]);
        if(!path)continue;
        char *resolved=realpath(path,NULL);
        g_autofree gchar *name=resolved?g_path_get_basename(resolved):NULL;
        free(resolved);
        guint64 minor;
        /* Suggest by filename only. The worker verifies the version after confirmation. */
        if(name&&g_str_has_prefix(name,prefix)&&
           g_ascii_string_to_unsigned(name+sizeof(prefix)-1,10,8,G_MAXUINT,&minor,NULL))
            return path;
        g_free(path);
    }
    return NULL;
}
static void python(GtkButton *b,Extensions *ui){
    (void)b;
    g_autofree gchar *found=python_suggestion();
    g_autofree gchar *path=ui_prompt_on(ui_window_owner(ui->body,ui->c->window),
                                       "Python 解释器（3.8 或更新的 Python 3）",found,FALSE);
    if(!path)return;
    if(!g_path_is_absolute(path)){
        copilot_status(ui->c,"请输入已安装的 Python 解释器的绝对路径。");
        return;
    }
    UiJson *r=ui_op("python.configure");
    ui_string(r,"executable",path);
    job(ui,FALSE,r);
}
static void package_import(GtkButton *b,Extensions *ui){
    (void)b;GtkWidget *d=gtk_file_chooser_dialog_new("选择本地扩展目录",ui_window_owner(ui->body,ui->c->window),GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,"取消",GTK_RESPONSE_CANCEL,"导入",GTK_RESPONSE_ACCEPT,NULL);
    if(gtk_dialog_run(GTK_DIALOG(d))==GTK_RESPONSE_ACCEPT){char *path=gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));UiJson *r=ui_op("extensions.import");ui_string(r,"path",path);g_free(path);job(ui,FALSE,r);}
    gtk_widget_destroy(d);
}
static void bind_version(GtkButton *b,Extensions *ui){
    UiJson *v=param(b);char *version=choose(ui,"使用已下载的版本",ui_get(v,"versions"));
    if(!version)return;
    gboolean enabled=json_object_get_boolean(ui_get(v,"enabled"));
    UiJson *versions=ui_get(v,"versions");
    gboolean sandboxed=FALSE;
    for(size_t i=0;json_object_is_type(versions,json_type_array)&&i<json_object_array_length(versions);i++){
        UiJson *row=json_object_array_get_idx(versions,i);
        if(!strcmp(ui_text(row,"version"),version)){sandboxed=sandboxed_version(row);break;}
    }
    if(enabled&&!sandboxed&&!ui_confirm_on(ui_window_owner(ui->body,ui->c->window),"切换已启用插件的版本？",
        "选中的版本将替换当前运行版本，并获得该插件的宿主权限。","切换版本")){g_free(version);return;}
    UiJson *r=reference("extensions.bind",v);ui_string(r,"version",version);g_free(version);
    json_object_object_add(r,"enabled",json_object_new_boolean(enabled));json_object_object_add(r,"acceptHostPermissions",json_object_new_boolean(enabled));
    if(enabled&&sandboxed){confirm_extension(ui,r,"在系统沙箱中切换插件版本？",sandbox_summary(),"切换版本");json_object_put(r);return;}
    copilot_surface_close_all(ui->c);job(ui,FALSE,r);
}
static void open_surface(GtkButton *b,Extensions *ui){
    UiJson *v=param(b);copilot_surface_open(ui->c,ui_get(v,"client"),ui_text(v,"slot"),ui->assets);
}
static void add_source(GtkButton *b,Extensions *ui){
    gboolean signed_source=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b),"signed"));
    char *title=ui_prompt_on(ui_window_owner(ui->body,ui->c->window),"目录名称","",FALSE),*url=NULL,*key=NULL;
    if(title && *title)url=ui_prompt_on(ui_window_owner(ui->body,ui->c->window),"目录 HTTPS 地址","https://",FALSE);
    if(signed_source && url && *url)key=ui_prompt_on(ui_window_owner(ui->body,ui->c->window),"发布者 Ed25519 公钥（十六进制）","",FALSE);
    if(title && url && (!signed_source || key)){
        UiJson *r=ui_op(signed_source?"catalog.add":"catalog.community.add");char *id=g_uuid_string_random();
        ui_string(r,"id",id);g_free(id);ui_string(r,"title",title);ui_string(r,"url",url);if(key)ui_string(r,"publicKey",key);job(ui,TRUE,r);
    }
    g_free(title);g_free(url);g_free(key);
}
static const char *switch_status(const char *state){
    if(!strcmp(state,"reported"))return "已确认";
    if(!strcmp(state,"not_started"))return "未开始";
    if(!strcmp(state,"committed"))return "已切换";
    if(!strcmp(state,"reported_failure")||!strcmp(state,"failed"))return "失败";
    if(!strcmp(state,"running"))return "等待结算";
    if(!strcmp(state,"unknown"))return "结果待核对";
    return state;
}
static void switch_rollback_click(GtkButton *button,Extensions *ui){
    UiJson *request=json_object_get(param(button));
    GtkWidget *history=gtk_widget_get_toplevel(GTK_WIDGET(button));
    gtk_widget_destroy(history);
    confirm_extension(ui,request,"恢复此前版本？","系统会再次核对该版本、依赖和切换前的配置摘要。","确认恢复");
    json_object_put(request);
}
static void switch_history_click(GtkButton *button,Extensions *ui){
    UiJson *selected=param(button);
    UiJson *rows=ui_call(ui->c,UI_EXTENSIONS,reference("extensions.switches",selected));
    if(!rows)return;
    GtkWidget *dialog=gtk_dialog_new_with_buttons("版本切换记录",ui_window_owner(ui->body,ui->c->window),
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"关闭",GTK_RESPONSE_CLOSE,NULL);
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*list=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);
    gtk_window_set_default_size(GTK_WINDOW(dialog),610,430);
    gtk_container_set_border_width(GTK_CONTAINER(list),16);
    gtk_box_pack_start(GTK_BOX(area),scroll,TRUE,TRUE,0);
    gtk_container_add(GTK_CONTAINER(scroll),list);
    if(!json_object_array_length(rows))gtk_box_pack_start(GTK_BOX(list),ui_label("暂无已启用版本的切换记录。"),FALSE,FALSE,0);
    for(size_t i=0;i<json_object_array_length(rows);i++){
        UiJson *receipt=json_object_array_get_idx(rows,i);
        const char *before=ui_text(receipt,"previousVersion"),*after=ui_text(receipt,"targetVersion");
        gchar *title=g_strdup_printf("%s → %s · %s",before,after,switch_status(ui_text(receipt,"outcome")));
        gchar *detail=g_strdup_printf("停止旧版本：%s · 启动新版本：%s\n%.12s → %.12s",
            switch_status(ui_text(receipt,"previousDispose")),switch_status(ui_text(receipt,"targetActivate")),
            ui_text(receipt,"previousDigest"),ui_text(receipt,"targetDigest"));
        GtkWidget *row=ui_row(list,title,detail);
        g_free(title);g_free(detail);
        const char *rollback=ui_text(receipt,"rollback");
        if(strcmp(rollback,"none")){
            gchar *state=g_strdup_printf("恢复此前版本：%s",switch_status(rollback));
            gtk_box_pack_start(GTK_BOX(list),ui_label(state),FALSE,FALSE,0);
            g_free(state);
        }
        if(json_object_get_boolean(ui_get(receipt,"rollbackAvailable"))){
            UiJson *request=reference("extensions.switchRollback",selected);
            ui_string(request,"transition",ui_text(receipt,"id"));
            json_object_object_add(request,"acceptHostPermissions",json_object_new_boolean(TRUE));
            gchar *label=g_strdup_printf("恢复 %s…",before);
            action(row,label,G_CALLBACK(switch_rollback_click),ui,request);
            g_free(label);
        }
    }
    json_object_put(rows);
    g_signal_connect_swapped(dialog,"response",G_CALLBACK(gtk_widget_destroy),dialog);
    gtk_widget_show_all(dialog);
}
static void inventory(Extensions *ui){
    ui_button(ui->body,"从本地目录导入…",G_CALLBACK(package_import),ui);
    UiJson *rows=ui_call(ui->c,UI_EXTENSIONS,ui_op("extensions.list"));
    if(rows&&!json_object_array_length(rows))ui_row(ui->body,"尚未安装插件","可在商店选择软件包，或导入本地目录。");
    for(gsize i=0;rows && i<(gsize)json_object_array_length(rows);i++){
        UiJson *v=json_object_array_get_idx(rows,i),*versions=ui_get(v,"versions"),*selected=NULL;
        for(gsize k=0;versions && k<(gsize)json_object_array_length(versions);k++){UiJson *ver=json_object_array_get_idx(versions,k);if(!strcmp(ui_text(ver,"version"),ui_text(v,"version")))selected=ver;}
        gboolean enabled=json_object_get_boolean(ui_get(v,"enabled")),quarantine=json_object_get_boolean(ui_get(selected,"quarantined"));
        UiJson *manifest=ui_get(selected,"manifest");const char *name=ui_text(manifest,"displayName");
        gboolean sandboxed=sandboxed_version(selected);
        gchar *line=g_strdup_printf("%s · %s%s%s%s",ui_text(v,"version"),enabled?"已启用":"已停用",
            sandboxed?" · 系统沙箱":"",quarantine?" · ":"",quarantine?ui_text(selected,"reason"):"");
        GtkWidget *row=ui_row(ui->body,*name?name:ui_text(v,"package"),line);g_free(line);
        UiJson *r=reference("extensions.bind",v);json_object_object_add(r,"enabled",json_object_new_boolean(!enabled));json_object_object_add(r,"acceptHostPermissions",json_object_new_boolean(!enabled));
        GtkWidget *toggle=action(row,enabled?"停用":"启用",G_CALLBACK(run),ui,r);
        g_object_set_data(G_OBJECT(toggle),"sandboxed",GINT_TO_POINTER(sandboxed));
        if(!enabled && !strcmp(ui_text(ui_get(manifest,"engines"),"host"),"node-dsh") && !ui->ready)gtk_widget_set_sensitive(toggle,FALSE);
        action(row,"版本",G_CALLBACK(bind_version),ui,json_object_get(v));
        action(row,"切换记录",G_CALLBACK(switch_history_click),ui,json_object_get(v));
        action(row,"卸载",G_CALLBACK(run),ui,reference("extensions.uninstall",v));
    }
    json_object_put(rows);
    UiJson *clients=ui_call(ui->c,UI_EXTENSIONS,ui_op("extensions.clients"));
    for(gsize i=0;clients && i<(gsize)json_object_array_length(clients);i++){
        UiJson *v=json_object_array_get_idx(clients,i),*slots=ui_get(v,"slots");
        for(gsize j=0;slots && j<(gsize)json_object_array_length(slots);j++){
            const char *slot=json_object_get_string(json_object_array_get_idx(slots,j));
            GtkWidget *row=ui_row(ui->body,ui_text(v,"package"),slot);UiJson *args=json_object_new_object();
            ui_string(args,"slot",slot);json_object_object_add(args,"client",json_object_get(v));action(row,"打开工作台",G_CALLBACK(open_surface),ui,args);
            if(!strcmp(slot,"dunlin.workbench")){
                UiJson *overlay=json_object_new_object();ui_string(overlay,"slot","shell.overlay");json_object_object_add(overlay,"client",json_object_get(v));
                GtkWidget *float_button=action(row,"桌面悬浮",G_CALLBACK(open_surface),ui,overlay);
                gtk_widget_set_tooltip_text(float_button,"显示插件注册的桌面悬浮内容");
            }
        }
    }
    json_object_put(clients);
}
static void source_list(Extensions *ui,gboolean signed_source){
    GtkWidget *add=ui_button(ui->body,signed_source?"添加签名商店…":"添加社区来源…",G_CALLBACK(add_source),ui);
    g_object_set_data(G_OBJECT(add),"signed",GINT_TO_POINTER(signed_source));
    UiJson *rows=ui_call(ui->c,UI_CATALOG,ui_op(signed_source?"catalog.list":"catalog.community.list"));
    for(gsize i=0;rows && i<(gsize)json_object_array_length(rows);i++){
        UiJson *v=json_object_array_get_idx(rows,i);GtkWidget *row=ui_row(ui->body,ui_text(v,"title"),ui_text(v,"url"));
        UiJson *sync=ui_op(signed_source?"catalog.refresh":"catalog.community.sync");ui_string(sync,"id",ui_text(v,"id"));action(row,"同步",G_CALLBACK(run),ui,sync);
        gboolean hidden=signed_source&&!json_object_get_boolean(ui_get(v,"enabled"));
        UiJson *remove=ui_op(signed_source?(hidden?"catalog.restore":"catalog.remove"):"catalog.community.remove");
        ui_string(remove,"id",ui_text(v,"id"));action(row,hidden?"恢复":"移除来源",G_CALLBACK(run),ui,remove);
        const char *error=ui_text(v,"error");
        if(signed_source&&*error)
            gtk_box_pack_start(GTK_BOX(ui->body),ui_label(catalog_refresh_status(error)),FALSE,FALSE,0);
        UiJson *entries=ui_get(v,"entries");
        for(gsize j=0;entries && j<(gsize)json_object_array_length(entries);j++){
            UiJson *e=json_object_array_get_idx(entries,j);
            const char *reason=ui_text(e,"compatibilityReason");GtkWidget *item=ui_row(ui->body,ui_text(e,signed_source?"displayName":"title"),*reason?reason:ui_text(e,"description"));
            if(signed_source){UiJson *versions=ui_get(e,"versions");
                for(gsize k=0;versions && k<(gsize)json_object_array_length(versions);k++){
                    UiJson *ver=json_object_array_get_idx(versions,k);
                    if(!strcmp(ui_text(e,"kind"),"engine-assets")){
                        const char *digest=ui_text(ver,"manifestDigest");
                        gboolean installed=json_object_get_boolean(ui_get(ver,"installed"));
                        gboolean withdraw=!strcmp(ui_text(ver,"reason"),"version_withdrawn");
                        gboolean review=installed&&*digest&&!withdraw;
                        UiJson *request=ui_op(review?"compat.plan":"catalog.installEngineAssets");
                        if(review)ui_string(request,"assetDigest",digest);
                        else {
                            ui_string(request,"source",ui_text(v,"id"));
                            ui_string(request,"package",ui_text(e,"packageId"));
                            ui_string(request,"version",ui_text(ver,"version"));
                        }
                        gchar *title=g_strdup_printf(review?"审核切换 %s…":"下载并验证 %s",ui_text(ver,"version"));
                        GtkWidget *button=action(item,title,G_CALLBACK(run),ui,request);
                        g_free(title);
                        gtk_widget_set_sensitive(button,!hidden&&(review?ui->ready:json_object_get_boolean(ui_get(ver,"installable"))));
                        const char *reason=ui_text(ver,"reason");
                        gtk_widget_set_tooltip_text(button,review&&!ui->ready?"请先开启 DSH 兼容环境":*reason?reason:NULL);
                        continue;
                    }
                    gboolean review=!strcmp(ui_text(ver,"reason"),"dependencies_not_resolved");
                    UiJson *r=ui_op(review?"catalog.planInstall":"catalog.install");
                    ui_string(r,"source",ui_text(v,"id"));ui_string(r,"package",ui_text(e,"packageId"));ui_string(r,"version",ui_text(ver,"version"));
                    gchar *label=review?g_strdup_printf("查看依赖 %s…",ui_text(ver,"version")):g_strdup(ui_text(ver,"version"));
                    GtkWidget *bt=action(item,label,G_CALLBACK(run),ui,r);
                    g_free(label);
                    gtk_widget_set_sensitive(bt,review||json_object_get_boolean(ui_get(ver,"installable")));
                    gtk_widget_set_tooltip_text(bt,ui_text(ver,"reason"));
                }
            }else{UiJson *r=ui_op("catalog.npm.versions");ui_string(r,"package",ui_text(e,"name"));ui_string(r,"repository",ui_text(e,"url"));
                GtkWidget *bt=action(item,"选择版本…",G_CALLBACK(run),ui,r);gtk_widget_set_sensitive(bt,ui->ready);gtk_widget_set_tooltip_text(bt,ui->ready?"未经验证的插件请谨慎安装":"请先开启兼容环境");}
        }
    }
    json_object_put(rows);
}
static void faults(Extensions *ui){
    UiJson *rows=ui_call(ui->c,UI_EXTENSIONS,ui_op("extensions.faults"));
    if(rows && !json_object_array_length(rows))ui_row(ui->body,"暂无插件错误",NULL);
    for(gsize i=0;rows && i<(gsize)json_object_array_length(rows);i++){
        UiJson *v=json_object_array_get_idx(rows,i);gchar *text=g_strdup_printf("%s · %s\n%s\n%s",ui_text(v,"version"),ui_text(v,"phase"),ui_text(v,"error"),ui_text(v,"diagnostic"));
        ui_row(ui->body,ui_text(v,"package"),text);g_free(text);
    }
    json_object_put(rows);
}
static void render(Extensions *ui){
    if(ui->c->busy){copilot_status(ui->c,"任务运行中，结束后可刷新插件列表。");return;}
    ui_clear(ui->body);UiJson *status=ui_call(ui->c,UI_EXTENSIONS,ui_op("compat.status"));ui->ready=!strcmp(ui_text(status,"state"),"ready");
    switch(gtk_combo_box_get_active(GTK_COMBO_BOX(ui->section))){
    case 0:inventory(ui);break;
    case 1:source_list(ui,FALSE);break;
    case 2:source_list(ui,TRUE);break;
    case 3:{
        GtkWidget *row=ui_row(ui->body,"DSH 兼容环境",ui->ready?"已开启":ui_text(status,"state"));
        if(ui->ready){
            action(row,"停用",G_CALLBACK(run),ui,ui_op("compat.disable"));
            ui_button(row,"审核切换…",G_CALLBACK(compatibility_pick),ui);
            ui_row(ui->body,"当前引擎",ui_text(status,"node"));
        }else ui_button(row,"检测并开启…",G_CALLBACK(enable),ui);
        ui_button(row,"切换记录",G_CALLBACK(compatibility_history),ui);
        if(*ui_text(status,"error"))ui_row(ui->body,"环境诊断",compatibility_error(ui_text(status,"error")));
        UiJson *p=ui_call(ui->c,UI_EXTENSIONS,ui_op("python.status"));gboolean healthy=json_object_get_boolean(ui_get(p,"healthy"));
        row=ui_row(ui->body,"Python 协作引擎",healthy?ui_text(p,"executable"):"尚未开启 · 需要 Python 3.8 或更新的 Python 3");
        if(healthy)action(row,"停用",G_CALLBACK(run),ui,ui_op("python.disable"));else ui_button(row,"选择解释器…",G_CALLBACK(python),ui);
        json_object_put(p);break;}
    case 4:faults(ui);break;
    }
    json_object_put(status);gtk_widget_show_all(ui->body);
}
static void refresh(GtkWidget *b,Extensions *ui){(void)b;render(ui);}
static void cancel(GtkButton *b,Extensions *ui){(void)b;g_atomic_int_set(&ui->c->service_cancel,1);}
GtkWidget *copilot_extensions_new(LinuxClient *c){
    Extensions *ui=g_new0(Extensions,1);ui->c=c;GtkWidget *body,*page=ui_page("插件与商店",&body),*bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    char *exe=g_file_read_link("/proc/self/exe",NULL),*dir=exe?g_path_get_dirname(exe):NULL;
    if(dir){ui->assets=g_build_filename(dir,"ExtensionAssets",NULL);if(!g_file_test(ui->assets,G_FILE_TEST_IS_DIR))g_clear_pointer(&ui->assets,g_free);}
    if(!ui->assets)ui->assets=g_strdup("/usr/share/dunlin-copilot/ExtensionAssets");
    g_free(exe);g_free(dir);gtk_box_pack_start(GTK_BOX(body),bar,FALSE,FALSE,0);ui->section=gtk_combo_box_text_new();
    const char *names[]={"已安装","社区插件目录","签名商店与 Skills","兼容环境","报错日志"};
    for(guint i=0;i<G_N_ELEMENTS(names);i++)gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ui->section),names[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(ui->section),0);gtk_box_pack_start(GTK_BOX(bar),ui->section,FALSE,FALSE,0);
    ui_button(bar,"刷新",G_CALLBACK(refresh),ui);ui_button(bar,"取消操作",G_CALLBACK(cancel),ui);
    ui->body=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);gtk_box_pack_start(GTK_BOX(body),ui->body,FALSE,FALSE,0);
    g_signal_connect(ui->section,"changed",G_CALLBACK(refresh),ui);g_object_set_data_full(G_OBJECT(page),"extensions",ui,release);g_object_set_data(G_OBJECT(page),"presentation.extensions.tabs",ui->section);return page;
}
void copilot_extensions_refresh(LinuxClient *c){if(c->extensions)render(g_object_get_data(G_OBJECT(c->extensions),"extensions"));}
void copilot_extensions_start(LinuxClient *c){
    Extensions *ui=g_object_get_data(G_OBJECT(c->extensions),"extensions");
    if(!g_file_test(ui->assets,G_FILE_TEST_IS_DIR))return;
    UiJson *r=ui_op("extensions.assets");ui_string(r,"path",ui->assets);UiJson *result=ui_call(c,UI_EXTENSIONS,r);json_object_put(result);
    ui->last_fault=-1;ui->timer=g_timeout_add_seconds(4,watch,ui);job(ui,FALSE,ui_op("extensions.restore"));
}
