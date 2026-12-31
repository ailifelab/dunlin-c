#include "ui.h"
#include "approval.h"
#include "pages.h"
#include "chat.h"
#include "surface.h"
#include "settings.h"
#include "mcp.h"
#include "web_search_settings.h"
#include "local_index.h"
#include "rich_message.h"
#include "dunlin/knowledge.h"
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void build_window(LinuxClient *c);
void copilot_status(LinuxClient *c,const gchar *message) {
    if(c->status){gtk_label_set_text(GTK_LABEL(c->status),message?message:"");gtk_widget_set_tooltip_text(c->status,message&&*message?message:NULL);}
}
static void presentation_section(LinuxClient *,const char *);
static void presentation_move(GtkWidget *widget,GtkStack *destination,const char *name){
 if(gtk_widget_get_parent(widget)==GTK_WIDGET(destination))return;
 g_object_ref(widget);GtkWidget *parent=gtk_widget_get_parent(widget);if(parent)gtk_container_remove(GTK_CONTAINER(parent),widget);gtk_stack_add_named(destination,widget,name);g_object_unref(widget);
}
void copilot_show(LinuxClient *c,const gchar *page) {
 if(!strcmp(page,"chat-skills")){presentation_section(c,"Skills");copilot_library_chat_skills(c);return;}
 if(!strcmp(page,"settings")){presentation_section(c,"通用");return;}
 if(!strcmp(page,"model-settings")){presentation_section(c,"模型");return;}
 if(!strcmp(page,"provider-settings")){presentation_section(c,"服务商");return;}
 if(!strcmp(page,"permissions")||!strcmp(page,"data")||!strcmp(page,"extensions")){presentation_section(c,!strcmp(page,"permissions")?"授权记录":!strcmp(page,"data")?"权限与数据":"插件");return;}
 if(!strcmp(page,"library")){presentation_section(c,"记忆与知识库");return;}
 if(!strcmp(page,"search")){
  GtkWidget *library=g_object_get_data(G_OBJECT(c->window),"presentation.library");
  GtkWidget *tabs=g_object_get_data(G_OBJECT(library),"presentation.library.tabs");gtk_widget_set_no_show_all(tabs,TRUE);gtk_widget_hide(tabs);GtkWidget *heading=g_object_get_data(G_OBJECT(library),"presentation.heading");if(heading)gtk_label_set_text(GTK_LABEL(heading),"搜索");gtk_combo_box_set_active(GTK_COMBO_BOX(tabs),0);presentation_move(library,c->pages,"search");page="search";
 }
 if(!strcmp(page,"activity")){GtkWidget *activity=g_object_get_data(G_OBJECT(c->window),"presentation.activity");if(activity)presentation_move(activity,c->pages,"activity");}
 gboolean project_index=!strcmp(page,"project-list");if(project_index)page="projects";
 if(!c->pages||!gtk_stack_get_child_by_name(c->pages,page))return;
 if(!strcmp(page,"projects")){GtkWidget *projects=gtk_stack_get_child_by_name(c->pages,"projects");gtk_stack_set_visible_child_name(GTK_STACK(projects),project_index||!c->project_id||!*c->project_id?"index":"home");}
 if(c->settings_window){gtk_widget_hide(GTK_WIDGET(c->settings_window));}
 gtk_stack_set_visible_child_name(c->pages,page);
 if(!strcmp(page,"tools"))copilot_records_refresh(c,FALSE);
 else if(!strcmp(page,"activity"))copilot_activity_refresh(c);
 else if(!strcmp(page,"search"))copilot_library_refresh(c);
}
static void navigate(GtkButton *button,LinuxClient *c) {copilot_show(c,g_object_get_data(G_OBJECT(button),"page"));}
static int service_cancelled(void *raw){return g_atomic_int_get(&((LinuxClient*)raw)->service_cancel);}
int copilot_chat_approval(LinuxClient *c,const char *tool,const char *arguments){
    return copilot_tool_approval(c,tool,arguments,service_cancelled,c);
}
static UiJson *identity_call(LinuxClient *c,UiJson *r) {
    char *raw=dc_identity_request(c->identities,json_object_to_json_string(r));
    UiJson *reply=raw?json_tokener_parse(raw):NULL;dc_free(raw);json_object_put(r);
    UiJson *rows=NULL;
    if(json_object_get_boolean(ui_get(reply,"ok")))rows=json_object_get(ui_get(reply,"data"));
    else copilot_status(c,reply?ui_text(reply,"error"):"无法打开身份目录。");
    json_object_put(reply);return rows;
}
static gboolean select_domain(LinuxClient *c,const char *target) {
    UiJson *rows=identity_call(c,ui_op("list")),*row=NULL;gint64 epoch=0;
    for(gsize i=0;rows && i<(gsize)json_object_array_length(rows);i++){
        UiJson *v=json_object_array_get_idx(rows,i);
        gboolean active=json_object_get_boolean(ui_get(v,"selected"));
        if(active)epoch=json_object_get_int64(ui_get(v,"epoch"));
        if(!json_object_get_boolean(ui_get(v,"hidden")) && (target?!strcmp(ui_text(v,"id"),target):active))row=v;
    }
    if(!row){json_object_put(rows);return FALSE;}
    const char *directory=ui_text(row,"directory"),*id=ui_text(row,"id");
    if(c->store && !g_strcmp0(id,c->identity_id)){json_object_put(rows);return TRUE;}
    dc_store *next=dc_open(directory);
    if(!next || !dc_bind_identity(next,id)){if(next)dc_close(next);json_object_put(rows);return FALSE;}
    copilot_mcp_configure_vault(next);
    copilot_web_search_configure_vault(next);
    if(target){
        UiJson *r=ui_op("select");ui_string(r,"id",id);json_object_object_add(r,"epoch",json_object_new_int64(epoch));
        UiJson *confirmed=identity_call(c,r);
        if(!confirmed){dc_close(next);json_object_put(rows);return FALSE;}
        json_object_put(confirmed);
    }
    for(gsize i=0;i<(gsize)json_object_array_length(rows);i++){
        UiJson *v=json_object_array_get_idx(rows,i);
        if(json_object_get_boolean(ui_get(v,"hidden")))continue;
        UiJson *subject=ui_op("memory.subject.add");ui_string(subject,"id",ui_text(v,"id"));
        ui_string(subject,"name",ui_text(v,"name"));ui_string(subject,"kind",ui_text(v,"kind"));
        dc_free(dc_knowledge_call(next,json_object_to_json_string(subject)));json_object_put(subject);
    }
    if(c->store)dc_close(c->store);
    c->store=next;g_free(c->identity_id);c->identity_id=g_strdup(id);g_free(c->data_dir);c->data_dir=g_strdup(directory);
    g_clear_pointer(&c->chat_id,g_free);g_clear_pointer(&c->project_id,g_free);g_clear_pointer(&c->model_id,g_free);
    json_object_put(rows);return TRUE;
}
static gpointer index_worker(gpointer data) {
    LinuxClient *c=data;
    if(g_mutex_trylock(&c->lock)){dc_index_pending(c->store,32);g_mutex_unlock(&c->lock);}
    copilot_local_index_tick(c);
    g_atomic_int_set(&c->indexing,0);return NULL;
}
static gboolean index_tick(gpointer data) {
    LinuxClient *c=data;
    if(!c->busy && !c->closing && !c->pending_identity && g_atomic_int_compare_and_exchange(&c->indexing,0,1)){
        g_cancellable_reset(c->index_cancel);
        g_thread_unref(g_thread_new("desktop-index",index_worker,c));
    }
    return G_SOURCE_CONTINUE;
}
static gboolean finish_transition(gpointer data) {
    LinuxClient *c=data;if(c->busy || c->native_dispatching || g_atomic_int_get(&c->indexing) || c->query_workers)return G_SOURCE_CONTINUE;
    /* 先确认最后一次输入已保存，再关闭扩展或更换身份。失败时仍使用原窗口和存储。 */
    if(!copilot_chat_try_flush(c)){
        g_log("DunlinWindow",G_LOG_LEVEL_DEBUG,"transition waiting for draft save");
        c->transition=0;
        c->closing=FALSE;
        g_clear_pointer(&c->pending_identity,g_free);
        g_atomic_int_set(&c->service_cancel,0);
        if(c->index_cancel)g_cancellable_reset(c->index_cancel);
        copilot_show(c,"chat");
        return G_SOURCE_REMOVE;
    }
    if(!copilot_surface_close_all(c))return G_SOURCE_CONTINUE;
    c->transition=0;
    char *raw=dc_extensions_call(c->store,"{\"op\":\"extensions.quiesce\"}",NULL);
    UiJson *quiesced=raw?json_tokener_parse(raw):NULL;dc_free(raw);
    if(!json_object_get_boolean(ui_get(quiesced,"ok"))){
        g_log("DunlinWindow",G_LOG_LEVEL_DEBUG,"transition waiting for extensions");
        copilot_status(c,"扩展尚未完成停止，请查看插件日志后重试。");c->closing=FALSE;g_clear_pointer(&c->pending_identity,g_free);json_object_put(quiesced);return G_SOURCE_REMOVE;
    }
    json_object_put(quiesced);
    copilot_native_stop(c);
    if(c->closing)g_log("DunlinWindow",G_LOG_LEVEL_DEBUG,"window owner stopped");
    if(c->closing){gtk_widget_destroy(GTK_WIDGET(c->window));c->window=NULL;c->status=NULL;return G_SOURCE_REMOVE;}
    if(c->pending_identity && select_domain(c,c->pending_identity)){
        g_atomic_int_set(&c->local_index_error,0);
        g_atomic_int_set(&c->local_index_wake,1);
        GtkWindow *old=c->window;g_application_hold(G_APPLICATION(c->application));
        gtk_widget_destroy(GTK_WIDGET(old));c->window=NULL;c->pages=NULL;c->status=NULL;
        build_window(c);copilot_native_start(c);g_application_release(G_APPLICATION(c->application));
    }else {copilot_status(c,"身份切换失败，当前身份仍可继续使用。");copilot_native_start(c);}
    g_clear_pointer(&c->pending_identity,g_free);return G_SOURCE_REMOVE;
}
static void transition(LinuxClient *c) {
    g_cancellable_cancel(c->index_cancel);
    copilot_local_query_cancel(c);
    g_atomic_int_set(&c->service_cancel,1);
    if(c->approval)gtk_dialog_response(GTK_DIALOG(c->approval),GTK_RESPONSE_REJECT);
    if(c->busy&&!g_atomic_int_get(&c->native_finishing)){copilot_chat_stop(c);copilot_activity_stop(c);}
    if(!c->transition)c->transition=g_timeout_add(75,finish_transition,c);
}
static gboolean close_window(GtkWidget *w,GdkEvent *e,LinuxClient *c) {
    (void)w;(void)e;
    /* 诊断仅记录事件和任务标志，以区分尚未收到关闭请求与等待保存。 */
    g_log("DunlinWindow",G_LOG_LEVEL_DEBUG,"delete event busy=%d dispatch=%d index=%d queries=%d closing=%d",
          !!c->busy,!!c->native_dispatching,!!g_atomic_int_get(&c->indexing),!!c->query_workers,!!c->closing);
    if(c->closing)return TRUE;
    if(c->busy && !g_atomic_int_get(&c->native_finishing) && !ui_confirm(c,"停止当前任务并关闭？","已写入的对话与工具记录会保留。","停止并关闭"))return TRUE;
    c->closing=TRUE;transition(c);return TRUE;
}
static char *new_identity(LinuxClient *c,UiJson *rows,gboolean family){
    GtkWidget *d=gtk_dialog_new_with_buttons(family?"创建家庭共有身份":"创建个人身份",c->window,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
        "取消",GTK_RESPONSE_CANCEL,"创建",GTK_RESPONSE_ACCEPT,NULL);
    GtkWidget *body=gtk_dialog_get_content_area(GTK_DIALOG(d)),*name=gtk_entry_new();gtk_container_set_border_width(GTK_CONTAINER(body),16);
    gtk_box_pack_start(GTK_BOX(body),ui_label("身份名称"),FALSE,FALSE,4);gtk_box_pack_start(GTK_BOX(body),name,FALSE,FALSE,4);
    GPtrArray *members=g_ptr_array_new();
    if(family){
        gtk_box_pack_start(GTK_BOX(body),ui_label("家庭成员"),FALSE,FALSE,4);
        for(gsize i=0;i<(gsize)json_object_array_length(rows);i++){
            UiJson *v=json_object_array_get_idx(rows,i);
            if(json_object_get_boolean(ui_get(v,"hidden"))||strcmp(ui_text(v,"kind"),"person"))continue;
            GtkWidget *selected=gtk_check_button_new_with_label(ui_text(v,"name"));
            g_object_set_data(G_OBJECT(selected),"person",(gpointer)ui_text(v,"id"));g_ptr_array_add(members,selected);
            gtk_box_pack_start(GTK_BOX(body),selected,FALSE,FALSE,0);
        }
    }
    gtk_widget_show_all(d);char *id=NULL;
    if(gtk_dialog_run(GTK_DIALOG(d))==GTK_RESPONSE_ACCEPT){
        id=g_uuid_string_random();UiJson *r=ui_op("create"),*list=json_object_new_array();
        ui_string(r,"id",id);ui_string(r,"name",gtk_entry_get_text(GTK_ENTRY(name)));ui_string(r,"kind",family?"shared":"person");
        for(guint i=0;i<members->len;i++){GtkWidget *toggle=g_ptr_array_index(members,i);if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(toggle)))json_object_array_add(list,json_object_new_string(g_object_get_data(G_OBJECT(toggle),"person")));}
        json_object_object_add(r,"members",list);UiJson *reply=identity_call(c,r);if(!reply)g_clear_pointer(&id,g_free);json_object_put(reply);
    }
    gtk_widget_destroy(d);g_ptr_array_unref(members);return id;
}
typedef struct {
    LinuxClient *client;
    UiJson *rows;
    GtkComboBox *choices;
} IdentityChooser;

static void identity_chooser_free(gpointer data)
{
    IdentityChooser *chooser=data;
    json_object_put(chooser->rows);
    g_free(chooser);
}

static void identity_chooser_response(GtkDialog *dialog,int result,gpointer data)
{
    IdentityChooser *chooser=data;
    LinuxClient *c=chooser->client;
    gchar *id=g_strdup(gtk_combo_box_get_active_id(chooser->choices));
    UiJson *rows=json_object_get(chooser->rows);
    gtk_widget_destroy(GTK_WIDGET(dialog));
    if(!c->closing&&!c->pending_identity){
        if(result==1||result==2){g_free(id);id=new_identity(c,rows,result==2);result=id?GTK_RESPONSE_ACCEPT:GTK_RESPONSE_CANCEL;}
        if(result==GTK_RESPONSE_ACCEPT&&id&&strcmp(id,c->identity_id)&&
           (!c->busy||ui_confirm(c,"停止任务并切换身份？","将先等待当前任务结束，再打开选中身份的数据。","停止并切换"))){
            c->pending_identity=g_strdup(id);
            transition(c);
        }
    }
    json_object_put(rows);
    g_free(id);
}
static void identity_selection_changed(GtkComboBox *combo,GtkDialog *dialog){
    IdentityChooser *chooser=g_object_get_data(G_OBJECT(dialog),"identity-chooser");
    const char *id=gtk_combo_box_get_active_id(combo);
    gtk_dialog_set_response_sensitive(dialog,GTK_RESPONSE_ACCEPT,id&&g_strcmp0(id,chooser->client->identity_id));
}
static void choose_identity(GtkButton *sender,LinuxClient *c) {
    if(c->closing || c->pending_identity)return;
    const char *target=sender?g_object_get_data(G_OBJECT(sender),"row-id"):NULL;
    UiJson *rows=identity_call(c,ui_op("list"));if(!rows)return;
    GtkWidget *d=gtk_dialog_new_with_buttons("身份与家庭",c->window,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
        "取消",GTK_RESPONSE_CANCEL,"创建个人身份",1,"创建家庭身份",2,"切换",GTK_RESPONSE_ACCEPT,NULL);
    GtkWidget *body=gtk_dialog_get_content_area(GTK_DIALOG(d)),*combo=gtk_combo_box_text_new();
    gtk_container_set_border_width(GTK_CONTAINER(body),16);gtk_box_pack_start(GTK_BOX(body),combo,FALSE,FALSE,5);
    for(gsize i=0;i<(gsize)json_object_array_length(rows);i++){
        UiJson *v=json_object_array_get_idx(rows,i);
        if(!json_object_get_boolean(ui_get(v,"hidden")))gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo),ui_text(v,"id"),ui_text(v,"name"));
    }
    /* 只从重新读取的可见身份中预选，不把旧列表的位置当作目标。 */
    if(!target||!gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),target))
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),c->identity_id);
    IdentityChooser *chooser=g_new(IdentityChooser,1);
    *chooser=(IdentityChooser){c,rows,GTK_COMBO_BOX(combo)};
    g_object_set_data_full(G_OBJECT(d),"identity-chooser",chooser,identity_chooser_free);
    g_signal_connect_object(combo,"changed",G_CALLBACK(identity_selection_changed),d,0);
    identity_selection_changed(GTK_COMBO_BOX(combo),GTK_DIALOG(d));
    g_signal_connect(d,"response",G_CALLBACK(identity_chooser_response),chooser);
    gtk_widget_show_all(d);
}
static gboolean presentation_hide_settings(GtkWidget *widget,GdkEvent *event,gpointer unused){(void)event;(void)unused;gtk_widget_hide(widget);return TRUE;}
static void presentation_section_click(GtkButton *button,LinuxClient *c){if(g_object_get_data(G_OBJECT(c->settings_window),"presentation.selecting"))return;presentation_section(c,g_object_get_data(G_OBJECT(button),"presentation.section"));}
static void presentation_section(LinuxClient *c,const char *section){
 if(!c->settings_window)return;
 GtkWidget *target=NULL;const char *route="settings";
 if(!strcmp(section,"身份与家庭")){route="identity";}
 else if(!strcmp(section,"授权记录")){route="permissions";copilot_records_refresh(c,TRUE);}
 else if(!strcmp(section,"权限与数据")){route="data";copilot_data_refresh(c);}
 else if(!strcmp(section,"插件")||!strcmp(section,"DSH 兼容环境")||!strcmp(section,"商店与来源")){
  route="extensions";target=c->extensions;GtkWidget *tabs=g_object_get_data(G_OBJECT(target),"presentation.extensions.tabs");gtk_widget_set_no_show_all(tabs,TRUE);gtk_widget_hide(tabs);gtk_combo_box_set_active(GTK_COMBO_BOX(tabs),!strcmp(section,"插件")?0:!strcmp(section,"DSH 兼容环境")?3:2);copilot_extensions_refresh(c);
 }else if(!strcmp(section,"Skills")||!strcmp(section,"上下文压缩")||!strcmp(section,"记忆与知识库")||!strcmp(section,"聊天检索")){
  route="library";target=g_object_get_data(G_OBJECT(c->window),"presentation.library");GtkWidget *tabs=g_object_get_data(G_OBJECT(target),"presentation.library.tabs");
  gtk_widget_set_no_show_all(tabs,TRUE);gtk_widget_set_visible(tabs,!strcmp(section,"记忆与知识库"));gtk_combo_box_set_active(GTK_COMBO_BOX(tabs),!strcmp(section,"Skills")?3:!strcmp(section,"上下文压缩")?4:!strcmp(section,"聊天检索")?0:1);copilot_library_refresh(c);
 }else if(!strcmp(section,"运行轨迹")){route="trace-settings";copilot_trace_settings_refresh(c);}
 else{copilot_settings_section(c,section);}
 if(!target)target=gtk_stack_get_child_by_name(c->settings_pages,route);
 if(target&&strcmp(route,"settings")){GtkWidget *heading=g_object_get_data(G_OBJECT(target),"presentation.heading");if(heading)gtk_label_set_text(GTK_LABEL(heading),section);}
 if(target)presentation_move(target,c->settings_pages,route);
 gtk_stack_set_visible_child_name(c->settings_pages,route);
 g_object_set_data(G_OBJECT(c->settings_window),"presentation.selecting",GINT_TO_POINTER(1));GtkWidget *sidebar=g_object_get_data(G_OBJECT(c->settings_window),"presentation.sidebar");GList *children=gtk_container_get_children(GTK_CONTAINER(sidebar));
 for(GList *p=children;p;p=p->next){if(GTK_IS_TOGGLE_BUTTON(p->data)){const char *id=g_object_get_data(G_OBJECT(p->data),"presentation.section");gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(p->data),!g_strcmp0(id,section));}}
 g_list_free(children);g_object_set_data(G_OBJECT(c->settings_window),"presentation.selecting",NULL);
 gtk_window_present(c->settings_window);
}
static void presentation_identity(GtkButton *button,LinuxClient *c){choose_identity(button,c);}
static GtkWidget *identity_settings_page(LinuxClient *c)
{
    GtkWidget *body,*page=ui_page("身份与家庭",&body);
    gtk_box_pack_start(GTK_BOX(body),ui_label("每个身份有独立聊天、偏好与授权。"),FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(body),gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),FALSE,FALSE,0);
    UiJson *identities=identity_call(c,ui_op("list"));
    for(size_t i=0;identities&&i<json_object_array_length(identities);i++){
        UiJson *identity=json_object_array_get_idx(identities,i);
        if(json_object_get_boolean(ui_get(identity,"hidden")))continue;
        GtkWidget *row=ui_row(body,ui_text(identity,"name"),
            !strcmp(ui_text(identity,"kind"),"shared")?"家庭共享空间":"个人空间");
        if(json_object_get_boolean(ui_get(identity,"selected")))
            gtk_box_pack_end(GTK_BOX(row),ui_label("当前身份"),FALSE,FALSE,0);
        else{
            GtkWidget *button=ui_button(row,"切换…",G_CALLBACK(choose_identity),c);
            g_object_set_data_full(G_OBJECT(button),"row-id",g_strdup(ui_text(identity,"id")),g_free);
        }
    }
    json_object_put(identities);
    ui_button(body,"添加身份…",G_CALLBACK(choose_identity),c);
    gtk_box_pack_start(GTK_BOX(body),ui_label("家庭空间只使用明确共享的聊天和资料。个人记忆保留在各自的空间。"),FALSE,FALSE,0);
    return page;
}
static void build_window(LinuxClient *c) {
 c->window=GTK_WINDOW(gtk_application_window_new(c->application));c->settings_window=NULL;c->settings_pages=NULL;gtk_window_set_title(c->window,"Dunlin Copilot");ui_presentation_style(GTK_WIDGET(c->window));
 /* 按桌面可用区域收窄初始窗口，给标题栏和面板留空间。Wayland 可能没有主显示器。 */
 GdkDisplay *display=gtk_widget_get_display(GTK_WIDGET(c->window));
 GdkMonitor *monitor=gdk_display_get_primary_monitor(display);
 if(!monitor&&gdk_display_get_n_monitors(display)>0)monitor=gdk_display_get_monitor(display,0);
 gint width=1360,height=830;
 if(monitor){
  GdkRectangle area;
  gdk_monitor_get_workarea(monitor,&area);
  width=CLAMP(area.width-32,940,width);
  height=CLAMP(area.height-48,640,height);
 }
 gtk_window_set_default_size(c->window,width,height);gtk_widget_set_size_request(GTK_WIDGET(c->window),940,640);
 GtkWidget *shell=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,0);gtk_container_add(GTK_CONTAINER(c->window),shell);
 c->pages=GTK_STACK(gtk_stack_new());gtk_stack_set_homogeneous(c->pages,FALSE);
 GtkWidget *chat=copilot_chat_new(c),*sidebar=g_object_get_data(G_OBJECT(chat),"presentation.sidebar");
 g_object_ref(sidebar);gtk_container_remove(GTK_CONTAINER(chat),sidebar);gtk_widget_set_size_request(sidebar,246,-1);gtk_widget_set_hexpand(sidebar,FALSE);gtk_box_pack_start(GTK_BOX(shell),sidebar,FALSE,FALSE,0);g_object_unref(sidebar);
 GtkWidget *brand=ui_label("Dunlin Copilot");gtk_style_context_add_class(gtk_widget_get_style_context(brand),"mac-sidebar-title");gtk_box_pack_start(GTK_BOX(sidebar),brand,FALSE,FALSE,0);gtk_box_reorder_child(GTK_BOX(sidebar),brand,0);
 GtkWidget *nav=gtk_box_new(GTK_ORIENTATION_VERTICAL,1);gtk_box_pack_start(GTK_BOX(sidebar),nav,FALSE,FALSE,0);gtk_box_reorder_child(GTK_BOX(sidebar),nav,2);
 struct{const char *page,*title;} links[]={{"search","搜索"},{"project-list","项目"},{"activity","Agent 协作"},{"tools","工具记录"}};
 for(guint i=0;i<G_N_ELEMENTS(links);i++){GtkWidget *button=ui_button(nav,links[i].title,G_CALLBACK(navigate),c);gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(button)),GTK_ALIGN_START);g_object_set_data(G_OBJECT(button),"page",(gpointer)links[i].page);const char *icons[]={"system-search-symbolic","folder-symbolic","avatar-default-symbolic","utilities-terminal-symbolic"};gtk_button_set_image(GTK_BUTTON(button),gtk_image_new_from_icon_name(icons[i],GTK_ICON_SIZE_MENU));gtk_button_set_always_show_image(GTK_BUTTON(button),TRUE);gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(button)),GTK_ALIGN_START);}
 GtkWidget *settings=ui_button(sidebar,"设置…",G_CALLBACK(navigate),c);g_object_set_data(G_OBJECT(settings),"page","settings");gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(settings)),GTK_ALIGN_START);gtk_box_reorder_child(GTK_BOX(sidebar),settings,-1);gtk_button_set_image(GTK_BUTTON(settings),gtk_image_new_from_icon_name("preferences-system-symbolic",GTK_ICON_SIZE_MENU));gtk_button_set_always_show_image(GTK_BUTTON(settings),TRUE);gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(settings)),GTK_ALIGN_START);
 GtkWidget *content=gtk_box_new(GTK_ORIENTATION_VERTICAL,0),*toolbar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);gtk_box_pack_start(GTK_BOX(shell),content,TRUE,TRUE,0);gtk_style_context_add_class(gtk_widget_get_style_context(toolbar),"mac-toolbar");
 gtk_box_pack_start(GTK_BOX(content),toolbar,FALSE,FALSE,0);GtkWidget *chat_toolbar=g_object_get_data(G_OBJECT(chat),"presentation.chat.toolbar");GList *chat_actions=gtk_container_get_children(GTK_CONTAINER(chat_toolbar));if(chat_actions){GtkWidget *title=chat_actions->data;g_object_ref(title);gtk_container_remove(GTK_CONTAINER(chat_toolbar),title);gtk_box_pack_start(GTK_BOX(toolbar),title,FALSE,FALSE,0);g_object_unref(title);GtkWidget *manage=g_list_last(chat_actions)->data;g_object_ref(manage);gtk_container_remove(GTK_CONTAINER(chat_toolbar),manage);gtk_box_pack_end(GTK_BOX(toolbar),manage,FALSE,FALSE,0);g_object_unref(manage);}g_list_free(chat_actions);gtk_widget_set_no_show_all(chat_toolbar,TRUE);gtk_widget_hide(chat_toolbar);GtkWidget *space=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,0);gtk_box_pack_start(GTK_BOX(toolbar),space,TRUE,TRUE,0);ui_button(toolbar,"当前身份",G_CALLBACK(presentation_identity),c);
 struct{const char *page,*title;} tools[]={{"permissions","授权记录"},{"activity","Agent 协作"},{"tools","工具记录"}};for(guint i=0;i<G_N_ELEMENTS(tools);i++){GtkWidget *button=ui_button(toolbar,tools[i].title,G_CALLBACK(navigate),c);g_object_set_data(G_OBJECT(button),"page",(gpointer)tools[i].page);}
 gtk_box_pack_start(GTK_BOX(content),GTK_WIDGET(c->pages),TRUE,TRUE,0);c->status=ui_label("");gtk_widget_set_margin_start(c->status,32);gtk_style_context_add_class(gtk_widget_get_style_context(c->status),"dim-label");gtk_label_set_line_wrap(GTK_LABEL(c->status),FALSE);gtk_label_set_single_line_mode(GTK_LABEL(c->status),TRUE);gtk_label_set_ellipsize(GTK_LABEL(c->status),PANGO_ELLIPSIZE_END);gtk_box_pack_end(GTK_BOX(content),c->status,FALSE,FALSE,0);
 GtkWidget *projects=copilot_projects_new(c),*library=copilot_library_new(c),*activity=copilot_activity_new(c);g_object_set_data(G_OBJECT(c->window),"presentation.library",library);g_object_set_data(G_OBJECT(c->window),"presentation.activity",activity);
 gtk_stack_add_named(c->pages,chat,"chat");gtk_stack_add_named(c->pages,projects,"projects");gtk_stack_add_named(c->pages,activity,"activity");c->tools=copilot_records_new(c,FALSE);gtk_stack_add_named(c->pages,c->tools,"tools");gtk_stack_add_named(c->pages,library,"search");
 c->settings_window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));gtk_window_set_title(c->settings_window,"Dunlin Copilot 设置");gtk_window_set_default_size(c->settings_window,width,height);gtk_window_set_transient_for(c->settings_window,c->window);gtk_window_set_destroy_with_parent(c->settings_window,TRUE);g_signal_connect(c->settings_window,"delete-event",G_CALLBACK(presentation_hide_settings),NULL);
 GtkWidget *settings_shell=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,0),*settings_side=gtk_box_new(GTK_ORIENTATION_VERTICAL,4);gtk_container_add(GTK_CONTAINER(c->settings_window),settings_shell);gtk_widget_set_size_request(settings_side,260,-1);gtk_widget_set_hexpand(settings_side,FALSE);gtk_style_context_add_class(gtk_widget_get_style_context(settings_side),"mac-sidebar");gtk_style_context_add_class(gtk_widget_get_style_context(settings_side),"mac-settings-sidebar");gtk_box_pack_start(GTK_BOX(settings_shell),settings_side,FALSE,FALSE,0);
 GtkWidget *heading=ui_label("设置");gtk_style_context_add_class(gtk_widget_get_style_context(heading),"mac-sidebar-title");gtk_box_pack_start(GTK_BOX(settings_side),heading,FALSE,FALSE,0);
 GtkWidget *settings_scroll=gtk_scrolled_window_new(NULL,NULL),*sections=gtk_box_new(GTK_ORIENTATION_VERTICAL,4);gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(settings_scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);gtk_container_add(GTK_CONTAINER(settings_scroll),sections);gtk_box_pack_start(GTK_BOX(settings_side),settings_scroll,TRUE,TRUE,0);g_object_set_data(G_OBJECT(c->settings_window),"presentation.sidebar",sections);
 const char *titles[]={"通用","身份与家庭","服务商","模型","上下文压缩","导入配置","Skills","插件","DSH 兼容环境","MCP 工具","网页搜索","商店与来源","外观","授权记录","权限与数据","语音与视频","记忆与知识库","聊天检索","运行轨迹"};
 for(guint i=0;i<G_N_ELEMENTS(titles);i++){GtkWidget *button=gtk_toggle_button_new_with_label(titles[i]);gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(button)),GTK_ALIGN_START);gtk_box_pack_start(GTK_BOX(sections),button,FALSE,FALSE,0);g_object_set_data(G_OBJECT(button),"presentation.section",(gpointer)titles[i]);g_signal_connect(button,"clicked",G_CALLBACK(presentation_section_click),c);}
 GtkWidget *footer=ui_label("Dunlin Copilot");gtk_style_context_add_class(gtk_widget_get_style_context(footer),"dim-label");gtk_widget_set_margin_top(footer,20);gtk_box_pack_end(GTK_BOX(settings_side),footer,FALSE,FALSE,0);
 c->settings_pages=GTK_STACK(gtk_stack_new());gtk_stack_set_homogeneous(c->settings_pages,FALSE);gtk_box_pack_start(GTK_BOX(settings_shell),GTK_WIDGET(c->settings_pages),TRUE,TRUE,0);gtk_stack_add_named(c->settings_pages,copilot_settings_new(c),"settings");gtk_stack_add_named(c->settings_pages,copilot_trace_settings_new(c),"trace-settings");
 gtk_stack_add_named(c->settings_pages,identity_settings_page(c),"identity");
 c->permissions=copilot_records_new(c,TRUE);gtk_stack_add_named(c->settings_pages,c->permissions,"permissions");gtk_stack_add_named(c->settings_pages,copilot_data_new(c),"data");c->extensions=copilot_extensions_new(c);gtk_stack_add_named(c->settings_pages,c->extensions,"extensions");
 g_signal_connect(c->window,"delete-event",G_CALLBACK(close_window),c);copilot_chat_refresh(c);gtk_widget_show_all(GTK_WIDGET(c->settings_window));gtk_widget_hide(GTK_WIDGET(c->settings_window));gtk_widget_show_all(GTK_WIDGET(c->window));copilot_show(c,"chat");copilot_extensions_start(c);
}
static void activate(GtkApplication *app,LinuxClient *c) {
    if(c->window){gtk_window_present(c->window);return;}
    c->application=app;
    GtkCssProvider *css=gtk_css_provider_new();gtk_css_provider_load_from_data(css,".page-title { font-size: 19px; font-weight:bold; }", -1,NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),GTK_STYLE_PROVIDER(css),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);g_object_unref(css);
    build_window(c);copilot_native_start(c);c->index_timer=g_timeout_add_seconds(3,index_tick,c);
}
int main(int argc,char **argv) {
#ifdef DUNLIN_WITH_WEBKIT
    if(argc==2&&!strcmp(argv[1],DUNLIN_ANIMATION_PROBE_ARG))
        return copilot_animation_probe_run();
#endif
    LinuxClient c={0};
    GOptionEntry options[]={{"data-dir",0,0,G_OPTION_ARG_FILENAME,&c.root_dir,"身份和本地数据目录","DIR"},
        {"mcp-server",0,0,G_OPTION_ARG_NONE,&c.enable_mcp,"启用原生 MCP 任务入口",NULL},{NULL}};
    GOptionContext *options_context=g_option_context_new(NULL);g_option_context_add_main_entries(options_context,options,NULL);
    GError *error=NULL;
    if(!g_option_context_parse(options_context,&argc,&argv,&error)){g_printerr("%s\n",error->message);g_error_free(error);g_option_context_free(options_context);return 2;}
    g_option_context_free(options_context);if(!c.root_dir)c.root_dir=g_build_filename(g_get_user_data_dir(),"dunlin-copilot",NULL);
    struct stat st;
    if(!g_path_is_absolute(c.root_dir) || g_mkdir_with_parents(c.root_dir,0700) || lstat(c.root_dir,&st) || !S_ISDIR(st.st_mode) || st.st_uid!=getuid() || (st.st_mode&0077)){
        g_printerr("需要当前用户专属的绝对数据目录（权限 0700）。\n");return 1;}
    c.identities=dc_identity_open(c.root_dir);g_mutex_init(&c.lock);
    if(!c.identities || !select_domain(&c,NULL)){g_printerr("身份数据无法打开或已在使用。\n");if(c.identities)dc_identity_close(c.identities);return 1;}
    c.index_cancel=g_cancellable_new();
    GtkApplication *app=gtk_application_new("org.dunlin.copilot",G_APPLICATION_NON_UNIQUE);g_signal_connect(app,"activate",G_CALLBACK(activate),&c);
    int result=g_application_run(G_APPLICATION(app),argc,argv);
    if(c.index_timer)g_source_remove(c.index_timer);
    if(c.transition)g_source_remove(c.transition);
    g_cancellable_cancel(c.index_cancel);
    c.closing=TRUE;
    copilot_local_query_cancel(&c);
    while(c.query_workers)g_main_context_iteration(NULL,TRUE);
    while(g_atomic_int_get(&c.indexing))g_usleep(1000);
    g_clear_object(&c.index_cancel);
    copilot_native_stop(&c);
    dc_close(c.store);dc_identity_close(c.identities);g_object_unref(app);g_mutex_clear(&c.lock);
    g_free(c.root_dir);g_free(c.data_dir);g_free(c.identity_id);g_free(c.project_id);g_free(c.chat_id);g_free(c.model_id);g_free(c.pending_identity);return result;
}
