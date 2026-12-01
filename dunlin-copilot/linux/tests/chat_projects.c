/* Native GTK integration driver. Only run inside the disposable data tree created by the peer. */
#include "activity.h"
#include "chat.h"
#include "approval.h"
#include "settings.h"
#include "ui.h"
#include "dunlin/compact/http.h"
#include "dunlin/knowledge.h"
#include <string.h>

static int approvals;
static unsigned notification_count;
static gboolean notification_owner;
static void notification_name(GDBusConnection *connection,const gchar *name,gpointer data){(void)connection;(void)name;(void)data;notification_owner=TRUE;}
static void notification_method(GDBusConnection *connection,const gchar *sender,const gchar *path,const gchar *interface,const gchar *method,GVariant *parameters,GDBusMethodInvocation *invocation,gpointer data){
 (void)connection;(void)sender;(void)path;(void)interface;(void)data;
 if(!strcmp(method,"Notify")){
  GVariant *body=g_variant_get_child_value(parameters,4);g_assert_cmpstr(g_variant_get_string(body,NULL),==,"本轮已完成，可返回查看模型答复与执行摘要。");g_variant_unref(body);notification_count++;g_dbus_method_invocation_return_value(invocation,g_variant_new("(u)",notification_count));
 }else if(!strcmp(method,"GetCapabilities")){const gchar *capabilities[]={"body",NULL};g_dbus_method_invocation_return_value(invocation,g_variant_new("(^as)",capabilities));}
 else if(!strcmp(method,"GetServerInformation"))g_dbus_method_invocation_return_value(invocation,g_variant_new("(ssss)","Owned test daemon","Dunlin tests","1","1.2"));
 else g_dbus_method_invocation_return_value(invocation,NULL);
}
static void pump(gint milliseconds){gint64 end=g_get_monotonic_time()+milliseconds*1000;while(g_get_monotonic_time()<end){while(g_main_context_iteration(NULL,FALSE)){}g_usleep(1000);}}
static void focus(GtkWindow *window){gtk_widget_show_all(GTK_WIDGET(window));gdk_window_focus(gtk_widget_get_window(GTK_WIDGET(window)),GDK_CURRENT_TIME);pump(250);g_assert_true(gtk_window_is_active(window));}
static gint layout_peak_width,layout_peak_height;
static gboolean live_reasoning_seen;
static GtkWidget *locate(GtkWidget *,const char *);
static void expect_reply(LinuxClient *,const char *,const char *);
static gboolean observe_layout(gpointer window){gint w=0,h=0;gtk_window_get_size(GTK_WINDOW(window),&w,&h);layout_peak_width=MAX(layout_peak_width,w);layout_peak_height=MAX(layout_peak_height,h);GtkWidget *view=locate(window,"chat.live-public-reasoning");if(view&&gtk_widget_get_visible(view)){GtkWidget *body=g_object_get_data(G_OBJECT(view),"public.body");if(body&&strstr(gtk_label_get_text(GTK_LABEL(body)),"PUBLIC-REASONING-731"))live_reasoning_seen=TRUE;}return G_SOURCE_CONTINUE;}
static int fixture_body(void *u,const char *p,size_t n){(void)u;(void)p;(void)n;return 1;}
static UiJson *fixture_knowledge(dc_store *store,int vector,UiJson *request)
{
    const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
    char *raw=vector?dc_knowledge_vector_call(store,wire):dc_knowledge_call(store,wire);
    json_object_put(request);
    g_assert_nonnull(raw);
    UiJson *reply=json_tokener_parse(raw);
    if(!json_object_get_boolean(ui_get(reply,"ok")))g_test_message("Knowledge fixture: %s",raw);
    dc_free(raw);
    g_assert_true(json_object_get_boolean(ui_get(reply,"ok")));
    return reply;
}

static void seed_inbox_knowledge(LinuxClient *client,const char *endpoint)
{
    g_assert_true(dc_bind_identity(client->store,"local"));
    g_assert_true(copilot_pref_save(client,"rag","true"));
    UiJson *local=json_tokener_parse("{\"op\":\"local.configure\",\"enabled\":true,\"ipv6\":false,"
        "\"wireModel\":\"gtk-inbox-embedding\",\"version\":\"r1\",\"dimensions\":2,\"requiresBearer\":false}");
    json_object_object_add(local,"port",json_object_new_int((int)g_ascii_strtoll(strrchr(endpoint,':')+1,NULL,10)));
    json_object_put(fixture_knowledge(client->store,1,local));
    json_object_put(fixture_knowledge(client->store,0,json_tokener_parse(
        "{\"op\":\"knowledge.add\",\"id\":\"gtk-inbox-source\",\"scope\":\"project\",\"scopeID\":\"p\","
        "\"name\":\"Native inbox source\",\"text\":\"航灯照亮海港。\"}")));
    UiJson *next=fixture_knowledge(client->store,1,ui_op("next"));
    UiJson *data=ui_get(next,"data");
    UiJson *commit=json_tokener_parse("{\"op\":\"commit\",\"vector\":[1,0]}");
    json_object_object_add(commit,"job",json_object_get(ui_get(data,"job")));
    ui_string(commit,"ticket",ui_text(data,"ticket"));
    json_object_put(fixture_knowledge(client->store,1,commit));
    json_object_put(next);
}

static int approve_fixture_wake(void *user,const char *tool,const char *args)
{
    (void)user;
    (void)args;
    return !strcmp(tool,"send_child_message");
}

static void exercise_direct_inbox_knowledge(LinuxClient *c)
{
    UiJson *registry=ui_call(c,UI_READ,ui_op("config.list"));
    int revision=json_object_get_int(ui_get(registry,"revision"));
    json_object_put(registry);
    const char *jobs[]={"gtk-cold-parent","gtk-cold-child","gtk-cold-wake"};
    const dc_hooks hooks={.approve=approve_fixture_wake};
    UiJson *query=ui_op("config.model");
    ui_string(query,"id","m-fixture");
    json_object_object_add(query,"revision",json_object_new_int(revision));
    UiJson *config=ui_call(c,UI_READ,query);
    g_assert_nonnull(config);
    json_object_object_add(config,"stream",json_object_new_boolean(0));
    ui_string(config,"desktop_tools","ask");
    for(size_t i=0;i<G_N_ELEMENTS(jobs);i++){
        UiJson *request=ui_op("agents.create");
        ui_string(request,"id",jobs[i]);
        ui_string(request,"project","p");
        ui_string(request,"model","m-fixture");
        ui_string(request,"task",i==2?"gtk-send-direct-wake":"gtk-cold-inbox-seed");
        json_object_object_add(request,"revision",json_object_new_int(revision));
        if(i==1)ui_string(request,"parent",jobs[0]);
        if(i==2)ui_string(request,"chat","agent-gtk-cold-parent");
        UiJson *created=ui_call(c,UI_WORKSPACE,request);
        g_assert_nonnull(created);
        json_object_put(created);
    }
    for(size_t i=0;i<G_N_ELEMENTS(jobs);i++){
        char *seed=dc_agent_execute(c->store,jobs[i],json_object_to_json_string(config),"",&hooks);
        g_assert_nonnull(seed);
        if(!strstr(seed,"\"status\":\"completed\""))g_error("Inbox fixture seed %s: %s",jobs[i],seed);
        dc_free(seed);
    }
    json_object_put(config);
    copilot_activity_dispatch_plugins(c);
    g_assert_true(c->busy);
    for(int i=0;i<150&&c->busy;i++)pump(100);
    g_assert_false(c->busy);
    expect_reply(c,"agent-gtk-cold-child","GTK directed inbox reply");
}
void copilot_status(LinuxClient *client, const gchar *message) {
    (void)client;
    g_print("status %s\n", message);
}
void copilot_show(LinuxClient *client, const gchar *page) {
    gtk_stack_set_visible_child_name(client->pages, page);
}
int copilot_chat_approval(LinuxClient *client, const char *tool, const char *args) {
    (void)client;
    g_assert_nonnull(strstr(tool, "write_file"));
    g_assert_nonnull(strstr(args, "disallowed.txt"));
    g_atomic_int_inc(&approvals);
    return 0;
}
int copilot_tool_approval(LinuxClient *c,const char *tool,const char *args,int (*cancelled)(void *),void *user){
    if(cancelled&&cancelled(user))return 0;
    return copilot_chat_approval(c,tool,args);
}
static GtkWidget *locate(GtkWidget *node, const char *key) {
    if ((GTK_IS_BUTTON(node) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(node)), key)) ||
        (GTK_IS_ENTRY(node) && !g_strcmp0(gtk_entry_get_placeholder_text(GTK_ENTRY(node)), key)) ||
        !g_strcmp0(gtk_widget_get_name(node), key))
        return node;
    if (GTK_IS_MENU_BUTTON(node)) {
        GtkWidget *popover=GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(node)));
        GtkWidget *found=popover?locate(popover,key):NULL;if(found)return found;
    }
    if (!GTK_IS_CONTAINER(node))
        return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(node));
    GtkWidget *found = NULL;
    for (GList *p = children; p && !found; p = p->next)
        found = locate(p->data, key);
    g_list_free(children);
    return found;
}
static GtkWidget *progress_card(GtkWidget *node){
    if(GTK_IS_EXPANDER(node)&&g_str_has_prefix(gtk_expander_get_label(GTK_EXPANDER(node)),"任务进度"))return node;
    if(!GTK_IS_CONTAINER(node))return NULL;
    GList *children=gtk_container_get_children(GTK_CONTAINER(node));GtkWidget *out=NULL;
    for(GList *p=children;p&&!out;p=p->next)out=progress_card(p->data);
    g_list_free(children);return out;
}
static void click(GtkWidget *page, const char *caption) {
    GtkWidget *w = locate(page, caption);
    if (!w)
        g_error("missing button %s", caption);
    g_assert_true(gtk_widget_is_sensitive(w));
    gtk_button_clicked(GTK_BUTTON(w));
}
static char *contents(GtkWidget *view) {
    GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    GtkTextIter a, z;
    gtk_text_buffer_get_bounds(buf, &a, &z);
    return gtk_text_buffer_get_text(buf, &a, &z, FALSE);
}
static GtkWidget *skill_source_label(GtkWidget *node){
    UiJson *message=g_object_get_data(G_OBJECT(node),"message");
    if(GTK_IS_LABEL(node)&&!strcmp(ui_text(message,"content"),"Reply owned-skill-source"))
        return node;
    if(!GTK_IS_CONTAINER(node))return NULL;
    GList *children=gtk_container_get_children(GTK_CONTAINER(node));
    GtkWidget *found=NULL;
    for(GList *entry=children;entry&&!found;entry=entry->next)found=skill_source_label(entry->data);
    g_list_free(children);
    return found;
}
static void review_skill_draft(gboolean approve){
    GList *windows=gtk_window_list_toplevels();
    GtkWidget *dialog=NULL;
    for(GList *entry=windows;entry&&!dialog;entry=entry->next)
        if(!strcmp(gtk_widget_get_name(entry->data),"chat.skill-draft"))dialog=entry->data;
    g_list_free(windows);
    g_assert_nonnull(dialog);
    GtkWidget *title=locate(dialog,"title");
    g_assert_nonnull(title);
    if(!approve){
        gtk_entry_set_text(GTK_ENTRY(title),"Owned native Skill");
        gtk_entry_set_text(GTK_ENTRY(locate(dialog,"applicability")),"Owned fixture checks");
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(locate(dialog,"steps"))),"Read observation",-1);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(locate(dialog,"checks"))),"Compare fixture data",-1);
        click(dialog,"保存草稿");
    }else{
        g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(title)),==,"Owned native Skill");
        click(dialog,"审核并保存为 Skill");
    }
}
static gboolean inspect_dialog(gpointer caption) {
    GList *wins = gtk_window_list_toplevels();
    gboolean found = FALSE;
    for (GList *p = wins; p; p = p->next) {
        if (!GTK_IS_DIALOG(p->data))
            continue;
        GtkWidget *w = locate(p->data, caption);
        if (!w)
            continue;
        g_assert_true(gtk_widget_is_sensitive(w));
        if (GTK_IS_TOGGLE_BUTTON(w))
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w), TRUE);
        found = TRUE;
        gtk_dialog_response(GTK_DIALOG(p->data), GTK_RESPONSE_ACCEPT);
        break;
    }
    g_list_free(wins);
    g_assert_true(found);
    return G_SOURCE_REMOVE;
}
static void rich_snapshot(GtkWidget *node, GString *markup, GString *text, guint *grids) {
    if (GTK_IS_LABEL(node)) {
        g_string_append(markup, gtk_label_get_label(GTK_LABEL(node)));
        g_string_append_c(markup, '\n');
        g_string_append(text, gtk_label_get_text(GTK_LABEL(node)));
        g_string_append_c(text, '\n');
        return;
    }
    if (GTK_IS_GRID(node))
        (*grids)++;
    if (!GTK_IS_CONTAINER(node))
        return;
    GList *children = gtk_container_get_children(GTK_CONTAINER(node));
    for (GList *p = children; p; p = p->next)
        rich_snapshot(p->data, markup, text, grids);
    g_list_free(children);
}
static void rendered_text_sizes(GtkWidget *node, gint *heading, gint *body) {
    if (GTK_IS_LABEL(node)) {
        PangoLayout *layout = pango_layout_copy(gtk_label_get_layout(GTK_LABEL(node)));
        /* Offscreen transcript rows may be allocated zero width. Measure the
         * same styled text without clipping, rather than an invisible run. */
        pango_layout_set_width(layout, -1);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
        const char *text = pango_layout_get_text(layout);
        const char *title = strstr(text, "Result"), *plain = strstr(text, "safe");
        PangoLayoutIter *iter = pango_layout_get_iter(layout);
        do {
            PangoLayoutRun *run = pango_layout_iter_get_run_readonly(iter);
            if (!run || !run->item->analysis.font)
                continue;
            PangoRectangle logical = {0};
            pango_layout_iter_get_run_extents(iter, NULL, &logical);
            gint size = logical.height;
            if (title && title >= text + run->item->offset && title < text + run->item->offset + run->item->length)
                *heading = size;
            if (plain && plain >= text + run->item->offset && plain < text + run->item->offset + run->item->length)
                *body = size;
        } while (pango_layout_iter_next_run(iter));
        pango_layout_iter_free(iter);
        g_object_unref(layout);
    }
    if (GTK_IS_CONTAINER(node)) {
        GList *children = gtk_container_get_children(GTK_CONTAINER(node));
        for (GList *p = children; p; p = p->next)
            rendered_text_sizes(p->data, heading, body);
        g_list_free(children);
    }
}
typedef struct {
    const gchar *path;
    gboolean set;
} FileSelection;
static gboolean choose_fixture(gpointer data) {
    FileSelection *selection = data;
    GList *wins = gtk_window_list_toplevels();
    GtkWidget *dialog = NULL;
    for (GList *i = wins; i; i = i->next)
        if (GTK_IS_FILE_CHOOSER_DIALOG(i->data))
            dialog = i->data;
    g_list_free(wins);
    g_assert_nonnull(dialog);
    if (!selection->set) {
        selection->set = TRUE;
        g_assert_true(gtk_file_chooser_select_filename(GTK_FILE_CHOOSER(dialog), selection->path));
        return G_SOURCE_CONTINUE;
    }
    gchar *current = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
    gboolean ready = !g_strcmp0(current, selection->path);
    g_free(current);
    if (!ready)
        return G_SOURCE_CONTINUE;
    gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    return G_SOURCE_REMOVE;
}
static gboolean accept_attachment(gpointer data) {
    GList *wins = gtk_window_list_toplevels();
    GtkWidget *preview = NULL;
    for (GList *p = wins; p; p = p->next)
        if (GTK_IS_DIALOG(p->data) && !g_strcmp0(gtk_window_get_title(GTK_WINDOW(p->data)),"attach.txt"))
            preview = p->data;
    g_list_free(wins);
    if (!preview)
        return G_SOURCE_CONTINUE;
    GtkWidget *v = locate(preview, "GtkTextView");
    g_assert_nonnull(v);
    char *text = contents(v);
    g_assert_cmpstr(text, ==, (char *)data);
    g_free(text);
    gtk_dialog_response(GTK_DIALOG(preview), GTK_RESPONSE_CLOSE);
    return G_SOURCE_REMOVE;
}
static gboolean image_dialog(gpointer selection) {
    gboolean editing = GPOINTER_TO_INT(selection);
    GList *wins = gtk_window_list_toplevels();
    GtkWidget *preview = NULL;
    for (GList *p = wins; p; p = p->next)
        if (GTK_IS_DIALOG(p->data) && locate(p->data, "GtkImage") &&
            !g_strcmp0(gtk_window_get_title(GTK_WINDOW(p->data)), "剪贴板图片.png"))
            preview = p->data;
    g_list_free(wins);
    if (!preview)
        return G_SOURCE_CONTINUE;
    GtkWidget *image = locate(preview, "GtkImage");
    g_assert_nonnull(gtk_image_get_pixbuf(GTK_IMAGE(image)));
    gtk_dialog_response(GTK_DIALOG(preview), editing ? GTK_RESPONSE_APPLY : GTK_RESPONSE_CLOSE);
    return G_SOURCE_REMOVE;
}
static void inspect_historical_receipt(GtkWidget *activity, const char *work) {
    click(activity, "查看修改");
    GList *wins = gtk_window_list_toplevels();
    gboolean shown = FALSE;
    for (GList *p = wins; p; p = p->next) {
        if (!GTK_IS_DIALOG(p->data) || g_strcmp0(gtk_window_get_title(GTK_WINDOW(p->data)), "文件修改记录"))
            continue;
        GtkWidget *v = locate(p->data, "GtkTextView");
        char *value = contents(v);
        g_assert_nonnull(strstr(value, "current revision"));
        g_assert_nonnull(strstr(value, "restored original"));
        g_free(value);
        shown = TRUE;
        gtk_dialog_response(GTK_DIALOG(p->data), GTK_RESPONSE_CLOSE);
        break;
    }
    g_list_free(wins);
    g_assert_true(shown);
    g_idle_add(inspect_dialog, "确认回退");
    click(activity, "检查回退…");
    char *path = g_build_filename(work, "receipt-fixture.txt", NULL), *disk = NULL;
    g_assert_true(g_file_get_contents(path, &disk, NULL, NULL));
    g_assert_cmpstr(disk, ==, "restored original");
    g_free(disk);
    g_free(path);
}
static gboolean inspect_preview(gpointer data) {
    GList *wins = gtk_window_list_toplevels();
    gboolean found = FALSE;
    for (GList *p = wins; p; p = p->next) {
        if (!GTK_IS_DIALOG(p->data))
            continue;
        GtkWidget *v = locate(p->data, "GtkTextView");
        if (!v)
            continue;
        char *text = contents(v);
        g_assert_cmpstr(text, ==, (char *)data);
        g_free(text);
        found = TRUE;
        g_assert_nonnull(locate(p->data, "固定到项目上下文"));
        gtk_dialog_response(GTK_DIALOG(p->data), GTK_RESPONSE_APPLY);
        break;
    }
    g_list_free(wins);
    g_assert_true(found);
    return G_SOURCE_REMOVE;
}
static void wait_run(LinuxClient *client) {
    g_assert_true(client->busy);
    GtkWidget *permission=locate(GTK_WIDGET(client->window),"permissions.mode");
    g_assert_nonnull(permission);
    g_assert_false(gtk_widget_is_sensitive(permission));
    gint64 deadline = g_get_monotonic_time() + 25 * G_TIME_SPAN_SECOND;
    while (client->busy && g_get_monotonic_time() < deadline) {
        while (g_main_context_iteration(NULL, FALSE)) {
        }
        g_usleep(5000);
    }
    g_assert_false(client->busy);
    g_assert_true(gtk_widget_is_sensitive(permission));
    g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(permission)),==,"request");
}
static void expect_reply(LinuxClient *c, const char *id, const char *expected) {
    char *raw = dc_messages(c->store, id);
    g_assert_nonnull(raw);
    UiJson *messages = json_tokener_parse(raw);
    dc_free(raw);
    g_assert_cmpuint(json_object_array_length(messages), >=, 2);
    UiJson *last = json_object_array_get_idx(messages, json_object_array_length(messages) - 1);
    g_assert_cmpstr(ui_text(last, "role"), ==, "assistant");
    g_assert_cmpstr(ui_text(last, "content"), ==, expected);
    json_object_put(messages);
}
static void send(LinuxClient *c, GtkWidget *page, const char *text) {
    GtkWidget *entry = locate(page, "chat-input");
    g_assert_nonnull(entry);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(entry)), text, -1);
    click(page, "发送");
    wait_run(c);
}
static void key_event(GtkWidget *input,guint key,guint modifiers){GdkEventKey e={0};e.type=GDK_KEY_PRESS;e.window=gtk_widget_get_window(input);e.keyval=key;e.state=modifiers;gboolean handled=FALSE;g_signal_emit_by_name(input,"key-press-event",&e,&handled);}
static GtkWidget *plan_dialog(const char *name){
    GtkWidget *found=NULL;
    GList *windows=gtk_window_list_toplevels();
    for(GList *row=windows;row;row=row->next){
        GtkWidget *widget=row->data;
        if(gtk_widget_get_visible(widget)&&GTK_IS_DIALOG(widget)&&
           !g_strcmp0(gtk_window_get_title(GTK_WINDOW(widget)),name)){found=widget;break;}
    }
    g_list_free(windows);
    return found;
}
static gboolean enter_project_continuation(gpointer unused)
{
    (void)unused;
    GtkWidget *dialog=plan_dialog("继续原项目任务（沿用模型，遵循项目权限）");
    g_assert_nonnull(dialog);
    gtk_entry_set_text(GTK_ENTRY(locate(dialog,"GtkEntry")),"gtk-project-continuation");
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_ACCEPT);
    return G_SOURCE_REMOVE;
}
static gboolean goal_dialog_action(gpointer data)
{
    const char *action=data;
    GtkWidget *dialog=plan_dialog("聊天目标");
    g_assert_nonnull(dialog);
    if(!strcmp(action,"关闭")){
        GtkWidget *objective=locate(dialog,"goal.objective"),*summary=locate(dialog,"goal.lastRound");
        g_assert_true(GTK_IS_LABEL(objective));
        g_assert_true(GTK_IS_LABEL(summary));
        g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(objective)),==,"Owned automatic objective");
        g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(summary)),==,"第 2 轮 · 轮次预算用尽");
    }else if(!strcmp(action,"关闭目标窗口")){
        GtkWidget *objective=locate(dialog,"goal.objective");
        g_assert_true(GTK_IS_LABEL(objective));
        g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(objective)),==,"Owned stop objective");
        g_assert_null(locate(dialog,"goal.lastRound"));
    }
    click(dialog,!strcmp(action,"关闭目标窗口")?"关闭":action);
    return G_SOURCE_REMOVE;
}

static UiJson *goal_request(LinuxClient *c,const char *operation,UiJson *current)
{
    UiJson *q=ui_op(operation);
    ui_string(q,"chat",c->chat_id);
    if(current){
        ui_string(q,"id",ui_text(current,"id"));
        json_object_object_add(q,"revision",json_object_get(ui_get(current,"revision")));
    }
    return ui_call(c,UI_WORKSPACE,q);
}

static UiJson *await_goal(LinuxClient *c,const char *phase)
{
    gint64 end=g_get_monotonic_time()+10*G_TIME_SPAN_SECOND;
    do{
        while(g_main_context_iteration(NULL,FALSE)){}
        if(!c->busy){
            UiJson *goal=goal_request(c,"goal.get",NULL);
            if(!strcmp(ui_text(goal,"phase"),phase))return goal;
            json_object_put(goal);
        }
        g_usleep(5000);
    }while(g_get_monotonic_time()<end);
    g_error("Goal did not reach phase %s",phase);
    return NULL;
}

static void verify_goal_ui(LinuxClient *c,GtkWidget *chat)
{
    send(c,chat,"owned-goal-automatic");
    UiJson *goal=await_goal(c,"blocked");
    g_assert_cmpint(json_object_get_int64(ui_get(goal,"roundsStarted")),==,2);
    g_idle_add(goal_dialog_action,"关闭");
    click(chat,"目标…");
    json_object_put(goal_request(c,"goal.clear",goal));json_object_put(goal);
    UiJson *q=ui_op("goal.create");
    ui_string(q,"chat",c->chat_id);ui_string(q,"objective","Owned priority objective");
    json_object_object_add(q,"maxGoalRounds",json_object_new_int(1));
    json_object_put(ui_call(c,UI_WORKSPACE,q));
    g_idle_add(goal_dialog_action,"暂停续跑");
    click(chat,"目标…");
    goal=await_goal(c,"paused");json_object_put(goal);
    GtkWidget *entry=locate(chat,"chat-input");
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(entry)),"owned-priority",-1);
    g_idle_add(goal_dialog_action,"恢复续跑");
    click(chat,"目标…");
    gint64 end=g_get_monotonic_time()+450000;
    while(g_get_monotonic_time()<end){while(g_main_context_iteration(NULL,FALSE)){}g_usleep(5000);}
    goal=await_goal(c,"active");
    g_assert_cmpint(json_object_get_int64(ui_get(goal,"roundsStarted")),==,0);
    json_object_put(goal);
    send(c,chat,"owned-priority");
    goal=await_goal(c,"blocked");
    g_assert_cmpint(json_object_get_int64(ui_get(goal,"roundsStarted")),==,1);
    json_object_put(goal_request(c,"goal.clear",goal));
    json_object_put(goal);
    q=ui_op("goal.create");
    ui_string(q,"chat",c->chat_id);ui_string(q,"objective","Owned stop objective");
    json_object_object_add(q,"maxGoalRounds",json_object_new_int(3));
    json_object_put(ui_call(c,UI_WORKSPACE,q));
    /* Closing an armed goal's inspector returns ownership to the scheduler. */
    g_idle_add(goal_dialog_action,"关闭目标窗口");
    click(chat,"目标…");
    end=g_get_monotonic_time()+4*G_TIME_SPAN_SECOND;
    while(!c->busy&&g_get_monotonic_time()<end){while(g_main_context_iteration(NULL,FALSE)){}g_usleep(5000);}
    g_assert_true(c->busy);
    end=g_get_monotonic_time()+320000;
    while(g_get_monotonic_time()<end){while(g_main_context_iteration(NULL,FALSE)){}g_usleep(5000);}
    click(chat,"停止");
    goal=await_goal(c,"paused");
    g_assert_cmpint(json_object_get_int64(ui_get(goal,"roundsStarted")),==,1);
    json_object_put(goal);
    g_print("PASS actual GTK automatic goal rounds, budget details, pause/resume buttons and draft priority\n");
    g_print("PASS actual GTK Stop cancels the admitted goal round\n");
}
static gboolean check_plan_history(gpointer unused){
    (void)unused;
    GtkWidget *dialog=plan_dialog("计划审核历史");
    g_assert_nonnull(dialog);
    GtkWidget *view=locate(dialog,"plan.draft.history");
    g_assert_nonnull(view);
    char *history=contents(view);
    g_assert_nonnull(strstr(history,"已退回"));
    g_assert_nonnull(strstr(history,"用较小的测试输入"));
    g_free(history);
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);
    return G_SOURCE_REMOVE;
}
static gboolean drive_plan_draft(gpointer raw){
    int stage=GPOINTER_TO_INT(raw);
    GtkWidget *dialog=plan_dialog("计划草稿");
    g_assert_nonnull(dialog);
    GtkWidget *editor=locate(dialog,"plan.draft.text");
    g_assert_nonnull(editor);
    if(stage==0)
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)),"# GTK Plan\nExact draft.",-1);
    if(stage==2){
        char *plan=contents(editor);g_assert_cmpstr(plan,==,"# GTK Plan\nExact draft.");g_free(plan);
        g_assert_false(gtk_text_view_get_editable(GTK_TEXT_VIEW(editor)));
        gtk_entry_set_text(GTK_ENTRY(locate(dialog,"plan.draft.feedback")),"用较小的测试输入");
    }
    if(stage<4)g_idle_add(drive_plan_draft,GINT_TO_POINTER(stage+1));
    int actions[]={11,12,14,10,GTK_RESPONSE_CLOSE};
    if(stage==3)g_idle_add_full(G_PRIORITY_HIGH_IDLE,check_plan_history,NULL,NULL);
    GtkWidget *button=gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog),actions[stage]);
    g_assert_true(gtk_widget_is_sensitive(button));
    gtk_button_clicked(GTK_BUTTON(button));
    return G_SOURCE_REMOVE;
}

#include "schedule_panel_fixture.h"

int main(int argc, char **argv) {
    gtk_init(&argc, &argv);
    g_assert_cmpint(argc, ==, 4);
    LinuxClient c = {0};
    c.data_dir = argv[1];
    c.store = dc_open(c.data_dir);
    g_assert_nonnull(c.store);
    g_mutex_init(&c.lock);
    c.window = GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));
    c.pages = GTK_STACK(gtk_stack_new());
    gtk_stack_set_homogeneous(c.pages,FALSE);
    gtk_container_add(GTK_CONTAINER(c.window), GTK_WIDGET(c.pages));
    if (g_getenv("DUNLIN_UI_SCHEDULE_PANEL")) {
        schedule_panel_fixture(&c, argv[2]);
        gtk_widget_destroy(GTK_WIDGET(c.window));
        dc_close(c.store);
        g_free(c.chat_id);
        g_mutex_clear(&c.lock);
        return 0;
    }
    if(g_getenv("DUNLIN_UI_SCHEDULE_WAKE")){
        GtkWidget *chat=copilot_chat_new(&c);
        gtk_stack_add_named(c.pages,chat,"chat");
        c.chat_id=g_strdup("visible");
        c.model_id=g_strdup("visible-profile");
        gtk_widget_show_all(GTK_WIDGET(c.window));
        copilot_chat_refresh(&c);
        GtkWidget *input=locate(chat,"chat-input");
        g_assert_nonnull(input);
        char *draft=contents(input);
        g_assert_cmpstr(draft,==,"Keep this draft");
        g_free(draft);
        const char *stop_file=g_getenv("DUNLIN_WAKE_TEST_STOP_FILE");
        if(stop_file){
            for(int i=0;i<150&&(!c.busy||!g_file_test(stop_file,G_FILE_TEST_EXISTS));i++)pump(100);
            g_assert_true(c.busy&&g_file_test(stop_file,G_FILE_TEST_EXISTS));
            copilot_chat_stop(&c);
        }
        gboolean delivered=FALSE;
        for(int i=0;i<150&&!delivered;i++){
            pump(100);
            if(c.busy)continue;
            char *text=dc_messages(c.store,"cold");
            delivered=text&&strstr(text,stop_file?"Owned cold task":"Owned cold reply")!=NULL;
            dc_free(text);
        }
        g_assert_true(delivered);
        pump(2000);
        g_assert_false(c.busy);
        g_assert_cmpstr(c.chat_id,==,"visible");
        g_assert_cmpstr(c.model_id,==,"visible-profile");
        draft=contents(input);
        g_assert_cmpstr(draft,==,"Keep this draft");
        g_free(draft);
        g_print("PASS GTK timer wakes original cold chat and preserves visible draft and model\n");
        if(stop_file)g_print("PASS GTK Stop cancels the scheduled running chat\n");
        gtk_widget_destroy(GTK_WIDGET(c.window));
        dc_close(c.store);
        g_mutex_clear(&c.lock);
        return 0;
    }
    UiJson *cfg = json_tokener_parse(
        "{\"op\":\"config.save\",\"revision\":0,\"models\":[{\"id\":\"m-fixture\",\"name\":\"Peer\","
        "\"model\":\"fixture\",\"protocolName\":\"chat\",\"maxOutput\":256,\"inputModalities\":[\"text\","
        "\"image\"],\"authentication\":\"none\"}],\"providers\":[]}");
    ui_string(json_object_array_get_idx(ui_get(cfg, "models"), 0), "endpoint", argv[3]);
    UiJson *saved = ui_call(&c, UI_WORKSPACE, cfg);
    g_assert_nonnull(saved);
    json_object_put(saved);
    g_assert_true(copilot_pref_save(&c, "default-model", "m-fixture"));
    UiJson *project =
        json_tokener_parse("{\"op\":\"projects.create\",\"id\":\"p\",\"name\":\"验收项目\",\"model\":\"m-"
                           "fixture\",\"instructions\":\"\",\"policy\":\"ask\",\"context\":[]}");
    ui_string(project, "path", argv[2]);
    saved = ui_call(&c, UI_WORKSPACE, project);
    g_assert_nonnull(saved);
    json_object_put(saved);
    GtkWidget *chat = copilot_chat_new(&c), *projects = copilot_projects_new(&c),
              *activity = copilot_activity_new(&c);
    gtk_stack_add_named(c.pages, chat, "chat");
    gtk_stack_add_named(c.pages, projects, "projects");
    gtk_stack_add_named(c.pages, activity, "activity");
    gtk_widget_show_all(GTK_WIDGET(c.window));
    copilot_chat_refresh(&c);
    copilot_show(&c, "chat");
    click(chat, "新聊天");
    if(g_getenv("DUNLIN_UI_PROJECT_CONTINUATION")){
        for(unsigned i=0;i<2;i++){
            UiJson *job=ui_op("agents.create");
            ui_string(job,"id",i?"continue-child":"continue-root");
            ui_string(job,"parent",i?"continue-root":"");
            ui_string(job,"task",i?"gtk-project-source":"gtk-project-parent");
            ui_string(job,"project","p");ui_string(job,"model","m-fixture");
            json_object_object_add(job,"revision",json_object_new_int(1));
            UiJson *created=ui_call(&c,UI_WORKSPACE,job);
            g_assert_nonnull(created);json_object_put(created);
        }
        UiJson *query=ui_op("config.model");
        ui_string(query,"id","m-fixture");
        json_object_object_add(query,"revision",json_object_new_int(1));
        UiJson *model=ui_call(&c,UI_READ,query);
        json_object_object_add(model,"stream",json_object_new_boolean(FALSE));
        char *seed=dc_agent_execute(c.store,"continue-child",json_object_to_json_string(model),"",NULL);
        g_assert_nonnull(seed);
        g_assert_nonnull(strstr(seed,"\"status\":\"completed\""));
        dc_free(seed);
        copilot_show(&c,"activity");copilot_activity_refresh(&c);
        GtkWidget *scope=locate(activity,"agent-scope");
        g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(scope),"p"));
        g_idle_add(enter_project_continuation,NULL);
        click(activity,"继续任务");
        UiJson *jobs=ui_call(&c,UI_READ,ui_op("agents.list"));
        UiJson *next=json_object_array_get_idx(jobs,0);
        g_assert_cmpstr(ui_text(next,"task"),==,"gtk-project-continuation");
        g_assert_cmpstr(ui_text(next,"parent"),==,"continue-root");
        g_assert_cmpstr(ui_text(next,"chat"),==,"agent-continue-child");
        seed=dc_agent_execute(c.store,ui_text(next,"id"),json_object_to_json_string(model),"",NULL);
        g_assert_nonnull(seed);
        g_assert_nonnull(strstr(seed,"\"status\":\"completed\""));
        dc_free(seed);json_object_put(model);json_object_put(jobs);
        expect_reply(&c,"agent-continue-child","Reply gtk-project-continuation");
        g_print("PASS GTK project continuation button preserves original child source and parent\n");
        gtk_widget_destroy(GTK_WIDGET(c.window));dc_close(c.store);
        g_free(c.chat_id);g_free(c.model_id);g_mutex_clear(&c.lock);
        return 0;
    }
    if(g_getenv("DUNLIN_UI_AUTO_INBOX")){
        if(g_getenv("DUNLIN_UI_INBOX_KNOWLEDGE"))seed_inbox_knowledge(&c,argv[3]);
        g_assert_true(dc_add_chat(c.store,"inbox-sender","Sender",argv[2]));
        g_assert_true(dc_add_chat(c.store,"inbox-recipient","Recipient",argv[2]));
        UiJson *model=ui_op("chats.update");
        ui_string(model,"id","inbox-recipient");ui_string(model,"field","model");
        ui_string(model,"value","m-fixture");
        UiJson *bound=ui_call(&c,UI_WORKSPACE,model);g_assert_nonnull(bound);json_object_put(bound);
        g_free(c.chat_id);
        c.chat_id=g_strdup("inbox-recipient");
        copilot_chat_refresh(&c);
        GtkWidget *settings=copilot_settings_new(&c);
        gtk_stack_add_named(c.pages,settings,"settings");
        GtkWidget *toggle=locate(settings,"settings.project-inbox-auto-turn");
        g_assert_true(GTK_IS_SWITCH(toggle));
        g_assert_false(gtk_switch_get_active(GTK_SWITCH(toggle)));
        gtk_switch_set_active(GTK_SWITCH(toggle),TRUE);
        copilot_settings_refresh(&c);
        g_assert_true(gtk_switch_get_active(GTK_SWITCH(toggle)));
        g_assert_true(copilot_pref_enabled(&c,"project-inbox-auto-turn"));
        GtkWidget *input=locate(chat,"chat-input");
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)),"gtk-auto-inbox",-1);
        click(chat,"发送");
        gchar *started=g_build_filename(c.data_dir,"auto-inbox-started",NULL);
        gchar *release=g_build_filename(c.data_dir,"auto-inbox-release",NULL);
        for(int i=0;i<150&&!g_file_test(started,G_FILE_TEST_EXISTS);i++)pump(100);
        g_assert_true(c.busy&&g_file_test(started,G_FILE_TEST_EXISTS));
        const char *mail="{\"op\":\"agents.send\",\"project\":\"p\",\"sender\":\"inbox-sender\","
            "\"receiver\":\"inbox-recipient\",\"id\":\"auto\",\"target\":\"next-turn\",\"text\":\"GTK_QUEUED_TURN\"}";
        char *receipt=dc_agent_mail_request(c.store,mail);
        g_assert_nonnull(receipt);
        UiJson *reply=json_tokener_parse(receipt);
        g_assert_true(json_object_get_boolean(ui_get(reply,"ok")));
        json_object_put(reply);
        dc_free(receipt);
        if(!g_getenv("DUNLIN_UI_INBOX_KNOWLEDGE")){
            const char *later="{\"op\":\"agents.send\",\"project\":\"p\",\"sender\":\"inbox-sender\","
                "\"receiver\":\"inbox-recipient\",\"id\":\"auto-later\",\"target\":\"next-turn\",\"text\":\"GTK_LATER_TURN\"}";
            receipt=dc_agent_mail_request(c.store,later);
            g_assert_nonnull(receipt);
            reply=json_tokener_parse(receipt);
            g_assert_true(json_object_get_boolean(ui_get(reply,"ok")));
            json_object_put(reply);
            dc_free(receipt);
        }
        g_assert_true(g_file_set_contents(release,"",-1,NULL));
        wait_run(&c);
        if(g_getenv("DUNLIN_UI_INBOX_KNOWLEDGE")){
            expect_reply(&c,"inbox-recipient","GTK automatic next reply");
            exercise_direct_inbox_knowledge(&c);
        }else expect_reply(&c,"inbox-recipient","GTK automatic later reply");
        g_print("PASS GTK general switch persists and the explicit composer send drives queued turns\n");
        g_free(started);g_free(release);
        gtk_widget_destroy(GTK_WIDGET(c.window));dc_close(c.store);
        g_free(c.chat_id);g_free(c.model_id);g_mutex_clear(&c.lock);
        return 0;
    }
    if(g_getenv("DUNLIN_UI_GOAL")){
        verify_goal_ui(&c,chat);
        gtk_widget_destroy(GTK_WIDGET(c.window));
        dc_close(c.store);
        return 0;
    }
    if(g_getenv("DUNLIN_UI_PLAN_DRAFT")){
        GtkWidget *mode=locate(chat,"plan.mode");
        g_assert_nonnull(mode);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(mode),TRUE);
        g_idle_add(drive_plan_draft,NULL);
        click(chat,"计划草稿…");
        UiJson *r=ui_op("plan.reviews");ui_string(r,"chat",c.chat_id);
        UiJson *history=ui_call(&c,UI_WORKSPACE,r);
        UiJson *row=json_object_array_get_idx(ui_get(history,"items"),0);
        g_assert_cmpstr(ui_text(row,"state"),==,"returned");
        g_assert_cmpstr(ui_text(row,"plan"),==,"# GTK Plan\nExact draft.");
        g_assert_cmpstr(ui_text(row,"feedback"),==,"用较小的测试输入");
        g_print("PASS actual GTK draft editor, submit, exact preview, feedback and history window\n");
        json_object_put(history);
        gtk_widget_destroy(GTK_WIDGET(c.window));
        dc_close(c.store);
        return 0;
    }
    if(g_getenv("DUNLIN_UI_SKILL_DRAFT")){
        send(&c,chat,"owned-skill-source");
        expect_reply(&c,c.chat_id,"Reply owned-skill-source");
        GtkWidget *source=skill_source_label(chat);
        g_assert_nonnull(source);
        GtkWidget *menu=gtk_menu_new();
        g_object_ref_sink(menu);
        g_signal_emit_by_name(source,"populate-popup",menu);
        GList *items=gtk_container_get_children(GTK_CONTAINER(menu));
        GtkWidget *action=NULL;
        for(GList *entry=items;entry&&!action;entry=entry->next){
            GtkMenuItem *candidate=GTK_MENU_ITEM(entry->data);
            if(!g_strcmp0(gtk_menu_item_get_label(candidate),"创建 Skill 草稿…"))action=entry->data;
        }
        g_list_free(items);
        g_assert_nonnull(action);
        g_assert_true(gtk_widget_is_sensitive(action));
        gtk_menu_item_activate(GTK_MENU_ITEM(action));
        review_skill_draft(FALSE);
        review_skill_draft(TRUE);
        gtk_widget_destroy(menu);
        g_object_unref(menu);
        UiJson *list=ui_op("skills.list");
        ui_string(list,"scope","global");
        ui_string(list,"scopeID","");
        UiJson *skills=ui_call(&c,UI_WORKSPACE,list);
        g_assert_nonnull(skills);
        g_assert_cmpuint(json_object_array_length(skills),==,1);
        UiJson *skill=json_object_array_get_idx(skills,0);
        g_assert_cmpstr(ui_text(skill,"package"),==,"Owned native Skill");
        g_assert_false(json_object_get_boolean(ui_get(skill,"enabled")));
        json_object_put(skills);
        g_print("PASS native GTK message action, draft edit/save, and explicit disabled Skill install\n");
        gtk_widget_destroy(GTK_WIDGET(c.window));
        dc_close(c.store);
        return 0;
    }
    if (g_getenv("DUNLIN_UI_AGENT_TREE")) {
        UiJson *configuration = ui_call(&c, UI_READ, ui_op("config.list"));
        UiJson *model = ui_op("config.model");
        ui_string(model, "id", "m-fixture");
        json_object_object_add(model, "revision", json_object_get(ui_get(configuration,"revision")));
        UiJson *settings = ui_call(&c, UI_READ, model);
        json_object_object_add(settings, "stream", json_object_new_boolean(FALSE));
        g_assert_true(dc_add_chat(c.store, "tree-source", "Owned tree source", argv[2]));
        char *run = dc_run(c.store, "tree-source", json_object_to_json_string(settings), "tree-source", NULL);
        g_assert_nonnull(run);
        dc_free(run);
        json_object_put(settings);
        expect_reply(&c, "tree-source", "Reply tree-source");
        for (int i = 0; i < 33; i++) {
            char *job = i == 0 ? g_strdup("tree-root") :
                        i == 32 ? g_strdup("tree-leaf") : g_strdup_printf("tree-child-%d", i);
            UiJson *create = ui_op("agents.create");
            ui_string(create, "id", job);
            ui_string(create, "task", job);
            ui_string(create, "project", "p");
            ui_string(create, "parent", i == 0 ? "" : i == 32 ? "tree-child-1" : "tree-root");
            ui_string(create, "model", "m-fixture");
            if (i == 0)
                ui_string(create, "chat", "tree-source");
            else if (i == 1)
                ui_string(create, "forkChat", "tree-source");
            json_object_object_add(create, "revision", json_object_get(ui_get(configuration,"revision")));
            UiJson *jobs = ui_call(&c, UI_WORKSPACE, create);
            g_assert_nonnull(jobs);
            json_object_put(jobs);
            g_free(job);
        }
        json_object_put(configuration);
        copilot_show(&c, "activity");
        copilot_activity_refresh(&c);
        GtkWidget *scope = locate(activity, "agent-scope");
        g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(scope), "p"));
        click(activity, "任务树");
        GList *windows = gtk_window_list_toplevels();
        GtkWidget *tree = NULL;
        for (GList *item = windows; item; item = item->next)
            if (GTK_IS_DIALOG(item->data) &&
                !g_strcmp0(gtk_window_get_title(GTK_WINDOW(item->data)), "项目任务树"))
                tree = item->data;
        g_list_free(windows);
        g_assert_nonnull(tree);
        GtkWidget *parent = locate(tree, "agent-tree-tree-root");
        g_assert_nonnull(parent);
        g_assert_null(locate(tree, "agent-tree-tree-child-1"));
        gtk_expander_set_expanded(GTK_EXPANDER(parent), TRUE);
        g_assert_null(locate(tree, "agent-tree-tree-child-1"));
        click(tree, "加载更多任务");
        GtkWidget *child = locate(tree, "agent-tree-tree-child-1");
        g_assert_nonnull(child);
        click(tree, "来源原文");
        windows = gtk_window_list_toplevels();
        GtkWidget *source = NULL;
        for (GList *item = windows; item; item = item->next)
            if (GTK_IS_DIALOG(item->data) &&
                !g_strcmp0(gtk_window_get_title(GTK_WINDOW(item->data)), "分支来源原文"))
                source = item->data;
        g_list_free(windows);
        g_assert_nonnull(source);
        char *transcript = contents(locate(source, "GtkTextView"));
        g_assert_nonnull(strstr(transcript, "Reply tree-source"));
        g_free(transcript);
        click(source, "关闭");
        gtk_expander_set_expanded(GTK_EXPANDER(child), TRUE);
        click(gtk_bin_get_child(GTK_BIN(child)), "停止");
        UiJson *jobs = ui_call(&c, UI_READ, ui_op("agents.list"));
        g_assert_cmpuint(json_object_array_length(jobs), ==, 33);
        for (size_t i = 0; i < 33; i++) {
            UiJson *job = json_object_array_get_idx(jobs, i);
            g_assert_cmpstr(ui_text(job,"state"), ==,
                !strcmp(ui_text(job,"id"),"tree-leaf") ? "cancelled" : "queued");
        }
        json_object_put(jobs);
        click(tree, "关闭");
        g_print("PASS GTK native task tree pages siblings, opens the source and stops only the selected descendant\n");
        gtk_widget_destroy(GTK_WIDGET(c.window));
        dc_close(c.store);
        return 0;
    }
    if (g_getenv("DUNLIN_UI_GENERAL_AGENT")) {
        send(&c, chat, "ordinary-fixture");
        expect_reply(&c, c.chat_id, "Reply ordinary-fixture");
        char *source = g_strdup(c.chat_id);
        copilot_show(&c, "activity");
        copilot_activity_refresh(&c);
        GtkWidget *scope = locate(activity, "agent-scope");
        g_assert_nonnull(scope);
        g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(scope), "@ordinary"));
        GtkWidget *task = locate(activity, "分配给子任务的目标");
        g_assert_nonnull(task);
        gtk_entry_set_text(GTK_ENTRY(task), "ordinary-branch");
        click(activity, "从当前聊天分支");
        UiJson *jobs = ui_call(&c, UI_READ, ui_op("agents.list"));
        g_assert_cmpuint(json_object_array_length(jobs), ==, 1);
        UiJson *job = json_object_array_get_idx(jobs, 0);
        g_assert_true(json_object_get_boolean(ui_get(job, "ordinary")));
        g_assert_cmpstr(ui_text(job, "forkSource"), ==, source);
        char *branch = g_strdup(ui_text(job, "chat"));
        json_object_put(jobs);
        click(activity, "运行");
        wait_run(&c);
        expect_reply(&c, branch, "Reply ordinary-branch");
        expect_reply(&c, source, "Reply ordinary-fixture");
        g_free(source);
        g_free(branch);
        g_print("PASS native GTK ordinary-chat fork button, individual run and original transcript\n");
        gtk_widget_destroy(GTK_WIDGET(c.window));
        dc_close(c.store);
        return 0;
    }
    const char *layout_case=g_getenv("DUNLIN_UI_LAYOUT_CASE");
    if(layout_case){
        if(!strcmp(layout_case,"stream-reasoning")){g_assert_true(copilot_pref_save(&c,"show-reasoning","true"));copilot_chat_refresh(&c);}
        gtk_window_set_default_size(c.window,1000,740);gtk_window_resize(c.window,1000,740);
        guint layout_timer=g_timeout_add(40,observe_layout,c.window);
        gchar *prompt=g_strconcat("layout-",layout_case,NULL);send(&c,chat,prompt);g_free(prompt);
        for(unsigned i=0;i<30;i++){while(gtk_events_pending())gtk_main_iteration();g_usleep(10000);}
        gint width=0,height=0;gtk_window_get_size(c.window,&width,&height);GtkWidget *input=locate(chat,"chat-input");g_assert_nonnull(input);gint x=0,y=0;g_assert_true(gtk_widget_translate_coordinates(input,GTK_WIDGET(c.window),0,0,&x,&y));
        if(!strcmp(layout_case,"resize")){
            gtk_window_resize(c.window,1400,740);for(unsigned i=0;i<20;i++){while(gtk_events_pending())gtk_main_iteration();g_usleep(10000);}
            gtk_window_resize(c.window,1000,740);for(unsigned i=0;i<20;i++){while(gtk_events_pending())gtk_main_iteration();g_usleep(10000);}
            gtk_window_get_size(c.window,&width,&height);g_print("RESIZE requested=1000x740 actual=%dx%d\n",width,height);g_assert_cmpint(width,<=,1080);
            g_assert_true(gtk_widget_translate_coordinates(input,GTK_WIDGET(c.window),0,0,&x,&y));
        }
        g_source_remove(layout_timer);g_print("LAYOUT %s window=%dx%d peak=%dx%d input=%d,%d %dx%d\n",layout_case,width,height,layout_peak_width,layout_peak_height,x,y,gtk_widget_get_allocated_width(input),gtk_widget_get_allocated_height(input));
        g_assert_cmpint(layout_peak_width,<=,!strcmp(layout_case,"resize")?1500:1200);g_assert_cmpint(layout_peak_height,<=,900);
        if(!strcmp(layout_case,"table")){GtkWidget *table_scroll=locate(chat,"reply-table-scroll");g_assert_nonnull(table_scroll);GtkAdjustment *h=gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(table_scroll));g_assert_cmpfloat(gtk_adjustment_get_upper(h),>,gtk_adjustment_get_page_size(h));}
        if(!strcmp(layout_case,"code")){click(chat,"复制代码");gchar *copied=gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));g_assert_nonnull(copied);g_assert_true(g_str_has_prefix(copied,"0123456789abcdef"));g_assert_cmpuint(strlen(copied),>,1000);g_free(copied);GtkWidget *code_scroll=locate(chat,"reply-code-scroll");g_assert_nonnull(code_scroll);g_assert_cmpint(gtk_widget_get_allocated_height(code_scroll),<=,440);}
        if(!strcmp(layout_case,"context")){
            GtkWidget *surface=locate(chat,"message-context-surface");g_assert_nonnull(surface);
            GdkEvent *event=gdk_event_new(GDK_BUTTON_PRESS);event->button.window=g_object_ref(gtk_widget_get_window(surface));event->button.button=3;event->button.time=GDK_CURRENT_TIME;event->button.x=4;event->button.y=4;
            gdk_event_set_device(event,gdk_seat_get_pointer(gdk_display_get_default_seat(gtk_widget_get_display(surface))));g_assert_true(gtk_widget_event(surface,event));gdk_event_free(event);
            GList *menus=gtk_menu_get_for_attach_widget(surface);g_assert_nonnull(menus);GtkWidget *menu=menus->data;GList *items=gtk_container_get_children(GTK_CONTAINER(menu));g_assert_cmpint(g_list_length(items),==,2);g_assert_cmpstr(gtk_menu_item_get_label(GTK_MENU_ITEM(items->data)),==,"复制消息");g_assert_cmpstr(gtk_menu_item_get_label(GTK_MENU_ITEM(items->next->data)),==,"保存为记忆候选…");
            gtk_menu_item_activate(GTK_MENU_ITEM(items->data));gchar *copied=gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));g_assert_nonnull(copied);g_assert_cmpstr(copied,==,"layout-context");g_free(copied);g_list_free(items);gtk_widget_destroy(menu);
        }
        if(!strcmp(layout_case,"settings-notice")){
            GtkWidget *settings=copilot_settings_new(&c);copilot_settings_section(&c,"模型");click(settings,"设为默认");
            GString *markup=g_string_new(NULL),*text=g_string_new(NULL);guint grids=0;rich_snapshot(settings,markup,text,&grids);g_assert_nonnull(strstr(text->str,"已设为新聊天的默认模型。"));
            copilot_settings_section(&c,"通用");g_string_truncate(markup,0);g_string_truncate(text,0);rich_snapshot(settings,markup,text,&grids);g_assert_null(strstr(text->str,"已设为新聊天的默认模型。"));g_string_free(markup,TRUE);g_string_free(text,TRUE);gtk_widget_destroy(settings);
        }
        if(!strcmp(layout_case,"general-controls")){
            GtkWidget *settings=copilot_settings_new(&c);
            GtkWidget *keys=locate(settings,"settings.send-key"),*notice=locate(settings,"settings.completion-notice"),*reasoning=locate(settings,"settings.public-reasoning");
            g_assert_nonnull(keys);g_assert_nonnull(notice);g_assert_nonnull(reasoning);
            g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(keys)),==,"return");
            g_assert_false(gtk_switch_get_active(GTK_SWITCH(notice)));g_assert_false(gtk_switch_get_active(GTK_SWITCH(reasoning)));
            g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(keys),"control-return"));
            gtk_switch_set_active(GTK_SWITCH(notice),TRUE);gtk_switch_set_active(GTK_SWITCH(reasoning),TRUE);
            gchar *saved_key=copilot_pref_read(&c,"send-key"),*saved_notice=copilot_pref_read(&c,"completion-notice"),*saved_reasoning=copilot_pref_read(&c,"show-reasoning");
            g_assert_cmpstr(saved_key,==,"control-return");g_assert_cmpstr(saved_notice,==,"true");g_assert_cmpstr(saved_reasoning,==,"true");g_free(saved_key);g_free(saved_notice);g_free(saved_reasoning);
            copilot_settings_refresh(&c);g_assert_true(gtk_switch_get_active(GTK_SWITCH(reasoning)));
            key_event(input,GDK_KEY_Return,0);g_assert_false(c.busy);
            key_event(input,GDK_KEY_Return,GDK_SHIFT_MASK);g_assert_false(c.busy);
            key_event(input,GDK_KEY_Return,GDK_CONTROL_MASK|GDK_SHIFT_MASK);g_assert_false(c.busy);
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)),"keyboard-control-fixture",-1);
            g_signal_emit_by_name(input,"preedit-changed","候选");key_event(input,GDK_KEY_Return,GDK_CONTROL_MASK);g_assert_false(c.busy);
            g_signal_emit_by_name(input,"preedit-changed","");gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)),"keyboard-control-fixture",-1);key_event(input,GDK_KEY_Return,GDK_CONTROL_MASK);wait_run(&c);expect_reply(&c,c.chat_id,"Reply keyboard-control-fixture");
            g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(keys),"return"));gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)),"keyboard-return-fixture",-1);key_event(input,GDK_KEY_Return,0);wait_run(&c);expect_reply(&c,c.chat_id,"Reply keyboard-return-fixture");
            send(&c,chat,"public-reasoning-fixture");GtkWidget *view=locate(chat,"chat.public-reasoning");g_assert_nonnull(view);g_assert_true(gtk_widget_get_visible(view));GtkWidget *body=g_object_get_data(G_OBJECT(view),"public.body");g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(body)),==,"PUBLIC-REASONING-731");
            gtk_switch_set_active(GTK_SWITCH(reasoning),FALSE);g_assert_null(locate(chat,"chat.public-reasoning"));view=locate(chat,"chat.live-public-reasoning");g_assert_nonnull(view);g_assert_false(gtk_widget_get_visible(view));
            gtk_switch_set_active(GTK_SWITCH(reasoning),TRUE);view=locate(chat,"chat.public-reasoning");g_assert_true(gtk_widget_get_visible(view));
            gtk_widget_destroy(settings);
        }
        if(!strcmp(layout_case,"stream-reasoning")||!strcmp(layout_case,"stream-reasoning-hidden")){
            gboolean enabled=!strcmp(layout_case,"stream-reasoning");g_assert_cmpint(live_reasoning_seen,==,enabled);GtkWidget *view=locate(chat,"chat.public-reasoning");if(enabled){g_assert_nonnull(view);g_assert_true(gtk_widget_get_visible(view));}else g_assert_null(view);
            GtkWidget *live=locate(chat,"chat.live-public-reasoning");g_assert_false(gtk_widget_get_visible(live));g_print("PASS public reasoning live=%d, durable projection, default hidden and bounded geometry\n",enabled);
        }
        if(!strcmp(layout_case,"notification-controls")){
            /* A real private D-Bus notification peer observes the unchanged GTK
             * application path. X11 focus is delivered by the display server. */
            const gchar *xml="<node><interface name='org.freedesktop.Notifications'><method name='Notify'><arg type='s' direction='in'/><arg type='u' direction='in'/><arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='as' direction='in'/><arg type='a{sv}' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='out'/></method><method name='GetCapabilities'><arg type='as' direction='out'/></method><method name='GetServerInformation'><arg type='s' direction='out'/><arg type='s' direction='out'/><arg type='s' direction='out'/><arg type='s' direction='out'/></method><method name='CloseNotification'><arg type='u' direction='in'/></method></interface></node>";
            GError *error=NULL;GDBusConnection *connection=g_bus_get_sync(G_BUS_TYPE_SESSION,NULL,&error);g_assert_no_error(error);g_assert_nonnull(connection);GDBusNodeInfo *info=g_dbus_node_info_new_for_xml(xml,&error);g_assert_no_error(error);
            const GDBusInterfaceVTable table={.method_call=notification_method};guint object=g_dbus_connection_register_object(connection,"/org/freedesktop/Notifications",info->interfaces[0],&table,NULL,NULL,&error);g_assert_no_error(error);g_assert_cmpuint(object,>,0);
            guint bus=g_bus_own_name_on_connection(connection,"org.freedesktop.Notifications",G_BUS_NAME_OWNER_FLAGS_NONE,notification_name,NULL,NULL,NULL);pump(250);g_assert_true(notification_owner);
            c.application=gtk_application_new("org.dunlin.notification-test",G_APPLICATION_NON_UNIQUE);g_assert_true(g_application_register(G_APPLICATION(c.application),NULL,&error));g_assert_no_error(error);gtk_application_add_window(c.application,c.window);
            GtkWindow *other=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));gtk_window_set_title(other,"Owned inactive-app fixture");gtk_window_set_default_size(other,200,120);focus(other);g_assert_false(gtk_window_is_active(c.window));
            send(&c,chat,"notification-disabled");pump(300);g_assert_cmpuint(notification_count,==,0);
            g_assert_true(copilot_pref_save(&c,"completion-notice","true"));send(&c,chat,"notification-background");pump(500);g_assert_cmpuint(notification_count,==,1);
            focus(c.window);send(&c,chat,"notification-foreground");pump(300);g_assert_cmpuint(notification_count,==,1);
            focus(other);c.settings_window=other;send(&c,chat,"notification-settings-foreground");pump(300);g_assert_cmpuint(notification_count,==,1);c.settings_window=NULL;
            send(&c,chat,"retry-fixture");pump(300);g_assert_cmpuint(notification_count,==,1);
            gtk_widget_destroy(GTK_WIDGET(other));g_bus_unown_name(bus);g_dbus_connection_unregister_object(connection,object);g_dbus_node_info_unref(info);g_object_unref(connection);gtk_application_remove_window(c.application,c.window);g_clear_object(&c.application);
            g_print("PASS native notification opt-in, actual background/foreground/settings focus, successful completion and failure admission\n");
        }
        g_assert_cmpint(width,<=,1200);g_assert_cmpint(height,<=,900);g_assert_cmpint(y,>=,0);g_assert_cmpint(y+gtk_widget_get_allocated_height(input),<=,height);
        gtk_widget_destroy(GTK_WIDGET(c.window));dc_close(c.store);return 0;
    }
    g_assert_cmpstr(c.model_id, ==, "m-fixture");
    g_assert_cmpstr(c.project_id, ==, "");
    send(&c, chat, "ordinary-fixture");
    expect_reply(&c, c.chat_id, "Reply ordinary-fixture");
    send(&c, chat, "retry-fixture");
    GtkWidget *outcome = locate(chat, "system-turn-outcome");
    g_assert_nonnull(outcome);
    g_assert_true(gtk_widget_get_visible(outcome));
    GString *outcome_markup=g_string_new(NULL),*outcome_text=g_string_new(NULL);guint outcome_grids=0;
    rich_snapshot(outcome,outcome_markup,outcome_text,&outcome_grids);
    g_assert_nonnull(strstr(outcome_text->str,"本轮结果 · 系统记录"));
    g_assert_nonnull(strstr(outcome_text->str,"本轮未完成"));
    g_assert_null(strstr(outcome_text->str,"model HTTP"));
    g_string_free(outcome_markup,TRUE);g_string_free(outcome_text,TRUE);
    GtkWidget *composer=locate(chat,"chat-input");g_assert_nonnull(composer);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(composer)),"existing draft",-1);
    click(outcome,"继续未完成部分…");
    char *preserved=contents(composer);g_assert_cmpstr(preserved,==,"existing draft");g_free(preserved);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(composer)),"",-1);
    click(outcome,"继续未完成部分…");
    char *continuation=contents(composer);g_assert_nonnull(strstr(continuation,"已经实际完成"));g_free(continuation);
    g_assert_false(c.busy); /* draft only: no model request or approval */
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(composer)),"",-1);
    g_print("PASS native GTK persistent human failure card, technical details separate, continue drafts without send/replay and preserves existing draft\n");
    g_assert_true(gtk_widget_get_visible(locate(chat, "重试未答复的回合")));
    click(chat, "重试未答复的回合");
    wait_run(&c);
    expect_reply(&c, c.chat_id, "Reply retry-fixture");
    char *history = dc_messages(c.store, c.chat_id);
    UiJson *h = json_tokener_parse(history);
    dc_free(history);
    unsigned matches = 0;
    for (size_t i = 0; i < (size_t)json_object_array_length(h); i++) {
        UiJson *row = json_object_array_get_idx(h, i);
        if (!strcmp(ui_text(row, "role"), "user") && !strcmp(ui_text(row, "content"), "retry-fixture"))
            matches++;
    }
    g_assert_cmpuint(matches, ==, 1);
    json_object_put(h);
    g_assert_false(gtk_widget_get_visible(locate(chat, "重试未答复的回合")));
    send(&c, chat, "progress-fixture");
    expect_reply(&c,c.chat_id,"Progress fixture complete; this tests task metadata only.");
    GtkWidget *progress=progress_card(chat);g_assert_nonnull(progress);g_assert_true(gtk_widget_get_visible(progress));
    g_assert_nonnull(strstr(gtk_expander_get_label(GTK_EXPANDER(progress)),"2/2"));
    gtk_expander_set_expanded(GTK_EXPANDER(progress),FALSE);copilot_chat_refresh(&c);
    g_assert_false(gtk_expander_get_expanded(GTK_EXPANDER(progress)));
    send(&c,chat,"after-progress-simple");g_assert_true(gtk_widget_get_visible(progress));
    g_assert_nonnull(strstr(gtk_expander_get_label(GTK_EXPANDER(progress)),"0/0"));
    g_print("PASS native GTK visible shared task list, completed counts, disclosure retained and new turn clears progress\n");
    send(&c, chat, "rich-fixture");
    send(&c, chat, "html-fixture");
    GString *styled = g_string_new(NULL), *text = g_string_new(NULL);
    guint tables = 0;
    rich_snapshot(chat, styled, text, &tables);
    /* Text preferences own body size. Check actual rendered hierarchy rather
     * than an obsolete fixed 18pt markup literal that bypasses those settings. */
    gint heading_size = 0, body_size = 0;
    rendered_text_sizes(chat, &heading_size, &body_size);
    g_print("Rendered heading/body heights: %d/%d; owned markup: %.2048s\n", heading_size, body_size, styled->str);
    g_assert_cmpint(body_size, >, 0);
    g_assert_cmpint(heading_size, >, body_size);
    g_assert_nonnull(strstr(styled->str, "<b>safe</b>"));
    g_assert_nonnull(strstr(styled->str, "<tt>code</tt>"));
    g_assert_cmpuint(tables, ==, 1);
    g_assert_nonnull(strstr(text->str, "<tag>"));
    g_assert_nonnull(strstr(text->str, "Native HTML"));
    g_assert_nonnull(strstr(text->str, "safe alternative"));
    g_assert_null(strstr(text->str, "never-load"));
    g_string_free(styled, TRUE);
    g_string_free(text, TRUE);
    copilot_show(&c, "projects");
    click(projects, "验收项目");
    g_assert_cmpstr(c.project_id, ==, "p");
    click(projects, "▸ src");
    g_idle_add(inspect_preview, "source-file-content");
    click(projects, "fixture.txt");
    click(projects, "新建项目对话");
    g_assert_cmpstr(c.model_id, ==, "m-fixture");
    g_assert_cmpstr(c.project_id, ==, "p");
    g_idle_add(inspect_dialog, "src/fixture.txt");
    click(chat, "本轮项目资料…");
    send(&c, chat, "project-reference");
    expect_reply(&c, c.chat_id, "Reference received");
    send(&c, chat, "project-fixture");
    expect_reply(&c, c.chat_id, "Reply project-fixture");
    gchar *attachment = g_build_filename(argv[2], "attach.txt", NULL);
    FileSelection file = {attachment, FALSE};
    g_timeout_add(35, choose_fixture, &file);
    click(chat, "添加附件…");
    g_assert_nonnull(locate(chat, "移除附件"));
    g_timeout_add(35, accept_attachment, "attachment-body");
    click(chat, "附件 · attach.txt");
    send(&c, chat, "attachment-message");
    expect_reply(&c, c.chat_id, "Attachment received");
    g_assert_null(locate(chat, "移除附件"));
    g_assert_nonnull(locate(chat, "附件 · attach.txt"));
    g_free(attachment);
    GdkPixbuf *pixels = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, 4, 3);
    gdk_pixbuf_fill(pixels, 0x123f44ff);
    gtk_clipboard_set_image(gtk_widget_get_clipboard(chat, GDK_SELECTION_CLIPBOARD), pixels);
    g_object_unref(pixels);
    g_timeout_add(30, image_dialog, GINT_TO_POINTER(1));
    click(chat, "粘贴图片");
    click(chat, "移除附件");
    g_assert_null(locate(chat, "移除附件"));
    g_assert_null(locate(chat, "附件 · 剪贴板图片.png"));
    g_timeout_add(30, image_dialog, GINT_TO_POINTER(1));
    click(chat, "粘贴图片");
    send(&c, chat, "image-prompt");
    expect_reply(&c, c.chat_id, "Image received");
    g_assert_null(locate(chat, "移除附件"));
    g_timeout_add(30, image_dialog, GINT_TO_POINTER(0));
    click(chat, "附件 · 剪贴板图片.png");
    send(&c, chat, "deny-write");
    g_assert_cmpint(g_atomic_int_get(&approvals), ==, 1);
    char *denied = g_build_filename(argv[2], "disallowed.txt", NULL);
    g_assert_false(g_file_test(denied, G_FILE_TEST_EXISTS));
    g_free(denied);
    char *records = dc_messages(c.store, c.chat_id);
    g_assert_nonnull(strstr(records, "permission denied"));
    dc_free(records);
    GtkWidget *input = locate(chat, "chat-input");
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), "pending draft", -1);
    copilot_chat_flush(&c);
    copilot_chat_refresh(&c);
    char *draft = contents(input);
    g_assert_cmpstr(draft, ==, "pending draft");
    g_free(draft);
    copilot_show(&c, "activity");
    copilot_activity_refresh(&c);
    inspect_historical_receipt(activity, argv[2]);
    GtkWidget *task = locate(activity, "分配给子任务的目标");
    g_assert_nonnull(task);
    for (int i = 0; i < 2; i++) {
        gtk_entry_set_text(GTK_ENTRY(task), i ? "agent-two" : "agent-one");
        click(activity, "创建任务");
    }
    click(activity, "将当前项目聊天加入协作");
    UiJson *queued = ui_call(&c, UI_READ, ui_op("agents.list"));
    g_assert_cmpuint(json_object_array_length(queued), ==, 2);
    UiJson *target = json_object_array_get_idx(queued, 0);
    if (strcmp(ui_text(target, "task"), "agent-two"))
        target = json_object_array_get_idx(queued, 1);
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(locate(activity, "agent-sender")), c.chat_id));
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(locate(activity, "agent-receiver")),
                                              ui_text(target, "chat")));
    json_object_put(queued);
    gtk_entry_set_text(GTK_ENTRY(locate(activity, "作为资料发送给另一段对话")), "collaboration-example");
    click(activity, "发送协作消息");
    click(activity, "运行项目队列");
    wait_run(&c);
    UiJson *mr = ui_op("agents.messages");
    ui_string(mr, "project", "p");
    UiJson *mail = ui_call(&c, UI_READ, mr);
    g_assert_cmpuint(json_object_array_length(mail), ==, 1);
    g_assert_true(json_object_get_boolean(ui_get(json_object_array_get_idx(mail, 0), "delivered")));
    json_object_put(mail);
    UiJson *jobs = ui_call(&c, UI_READ, ui_op("agents.list"));
    g_assert_cmpuint(json_object_array_length(jobs), ==, 2);
    for (size_t i = 0; i < 2; i++) {
        UiJson *job = json_object_array_get_idx(jobs, i);
        g_assert_cmpstr(ui_text(job, "state"), ==, "succeeded");
        char *expected = g_strconcat("Reply ", ui_text(job, "task"), NULL);
        expect_reply(&c, ui_text(job, "chat"), expected);
        g_free(expected);
    }
    json_object_put(jobs);
    char *seed_url=g_strconcat(argv[3],"/seed-unknown",NULL);UiJson *seed=ui_op("fixture");ui_string(seed,"chat",c.chat_id);
    dunlin_http_request seed_request={.url=seed_url,.json=json_object_to_json_string(seed),.timeout_ms=5000,.body=fixture_body};long seed_status=0;
    g_assert_cmpint(dunlin_curl_http.post(dunlin_curl_http.user,&seed_request,&seed_status),==,DUNLIN_HTTP_OK);g_assert_cmpint(seed_status,==,200);g_free(seed_url);json_object_put(seed);
    copilot_chat_refresh(&c);
    GtkWidget *unknown_card=locate(chat,"system-turn-outcome");g_assert_nonnull(unknown_card);g_assert_true(gtk_widget_get_visible(unknown_card));g_assert_null(locate(unknown_card,"继续未完成部分…"));
    GString *unknown_markup=g_string_new(NULL),*unknown_text=g_string_new(NULL);guint unknown_grids=0;rich_snapshot(unknown_card,unknown_markup,unknown_text,&unknown_grids);
    g_assert_nonnull(strstr(unknown_text->str,"结果尚未确认"));g_string_free(unknown_markup,TRUE);g_string_free(unknown_text,TRUE);
    g_print("PASS native GTK unknown-effect result survives filtered final assistant tool call; no replay/continue control\n");
    gtk_widget_destroy(GTK_WIDGET(c.window));
    dc_close(c.store);
    g_mutex_clear(&c.lock);
    g_free(c.chat_id);
    g_free(c.project_id);
    g_free(c.model_id);
    g_print(
        "PASS native GTK chat/retry, Markdown/HTML, project sources, text/image/clipboard attachments, "
        "denied writes, historical file restore, drafts, scheduled workers and delivered collaboration\n");
    return 0;
}
