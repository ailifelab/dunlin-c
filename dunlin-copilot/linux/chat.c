#include "chat.h"
#include "schedule_panel.h"
#include "dunlin/desktop_schedule.h"
#include "dunlin/compact/agent.h"
#include "dunlin/context_budget.h"
#include "dunlin/skill_draft_proposal.h"
#include "approval.h"
#include "../../modules/native_task_service/owner.h"
#include "dunlin/portal_capture_linux.h"
#include "../../modules/image_resource/gtk/screenshot.h"
#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#endif
#include "deepseek.h"
#include "dunlin/image_resource.h"
#include "rich_message.h"
#include "settings.h"
#include "local_index.h"
#include "provider_models.h"
#include "skill_share_ui.h"
#include "ui.h"
#include <json-c/json.h>
#include <string.h>

typedef struct json_object Json;
typedef struct {
    LinuxClient *client;
    dc_portal_capture *capture;GtkWidget *capture_dialog,*capture_button,*capture_fullscreen,*capture_inline_cancel;char *capture_chat,*capture_directory;
    GtkWidget *chat, *project_page, *tree, *title, *transcript, *messages, *entry;
    GtkWidget *permission_mode,*plan_mode,*plan_draft,*goal,*schedule,*persistent_shell,*model_picker,*live_reasoning,*live_reasoning_text;
    gboolean preedit,show_reasoning;
    GtkWidget *progress, *progress_rows, *reload_bar, *reload_notice;
    gboolean permission_syncing;
    GtkWidget *send, *stop, *recover, *end_turn, *retry, *busy_label, *manage, *actions;
    GtkWidget *project_list, *project_name, *project_path, *project_actions;
    GtkWidget *project_chats, *project_files, *file_path;
    GtkTreeStore *rows,*archive_rows;GtkWidget *archive_popover;
    GtkWidget *project_references, *turn_refs, *pending_box, *pending_scroll, *add_attachment, *paste, *add_menu;
    GtkWidget *workspace_change, *workspace_clear;
    char *pending_attachment, *queue_revision;
    guint queued_count;
    GHashTable *references;
    char *reference_chat, *reference_domain, *retry_run, *retry_chat, *retry_directory;
    gboolean retry_expand_context;
    Json *projects, *chats;
    char *draft_for, *submitted_input, *file_dir;
    guint draft_timer,goal_timer,schedule_timer;
    char *schedule_cursor,*schedule_directory;
    GHashTable *schedule_attempts;
    gint cancelled;
    guint64 generation;
    gboolean syncing, writing_input, follow_tail, draft_dirty, reload_needed;
} ChatUI;

enum { KIND, ID, TITLE, COLS };
enum { REGULAR, PROJECT, ARCHIVE, CHAT };
static const char state_key[] = "dunlin-chat-ui";
static void render_project(ChatUI *ui);
static void capture_owner_destroyed(GtkWidget *,ChatUI *);
static gboolean render_chat(ChatUI *ui);
static gboolean render_messages(ChatUI *ui,int64_t through);
static gboolean refresh_chat(ChatUI *ui);
static Json *reference_selection(ChatUI *ui);
static void create_chat(ChatUI *ui, const char *project_id);

static Json *get(Json *obj, const char *key) {
    Json *v = NULL;
    if (obj)
        json_object_object_get_ex(obj, key, &v);
    return v;
}
static const char *str(Json *obj, const char *key) {
    Json *v = get(obj, key);
    return json_object_is_type(v, json_type_string) ? json_object_get_string(v) : "";
}
static gboolean flag(Json *obj, const char *key) {
    return json_object_get_boolean(get(obj, key));
}
static gboolean workspace_unbound(Json *row) {
    return !g_strcmp0(str(row, "workspaceOrigin"), "unbound");
}
static gboolean workspace_ready(Json *row) {
    return flag(row, "workspaceAvailable") || workspace_unbound(row);
}
static void put(Json *obj, const char *key, const char *v) {
    json_object_object_add(obj, key, json_object_new_string(v ? v : ""));
}
static Json *request(const char *op) {
    Json *r = json_object_new_object();
    put(r, "op", op);
    return r;
}
static Json *lookup(Json *list, const char *id) {
    if (!id || !json_object_is_type(list, json_type_array))
        return NULL;
    for (size_t i = 0; i < (size_t)json_object_array_length(list); i++) {
        Json *row = json_object_array_get_idx(list, i);
        if (!strcmp(str(row, "id"), id))
            return row;
    }
    return NULL;
}
static Json *take_json(char *raw) {
    Json *j = raw ? json_tokener_parse(raw) : NULL;
    dc_free(raw);
    return j;
}
/* UI writes only while idle; worker hooks never reenter the store writer. */
static Json *call(ChatUI *ui, Json *r, gboolean *ok) {
    Json *reply = NULL, *data = NULL;
    if (!ui->client->busy) {
        g_mutex_lock(&ui->client->lock);
        reply = take_json(dc_workspace_request(ui->client->store, json_object_to_json_string(r)));
        g_mutex_unlock(&ui->client->lock);
    }
    gboolean good = flag(reply, "ok");
    if (good)
        data = json_object_get(get(reply, "data"));
    else
        copilot_status(ui->client, reply ? str(reply, "error") : "工作区正在运行或不可用。");
    if (ok)
        *ok = good;
    json_object_put(reply);
    json_object_put(r);
    return data;
}
static gboolean chat_prop(ChatUI *ui, const char *id, const char *field, Json *value) {
    Json *r = request("chats.update");
    put(r, "id", id);
    put(r, "field", field);
    json_object_object_add(r, "value", value);
    gboolean ok;
    json_object_put(call(ui, r, &ok));
    return ok;
}
static void replace(char **slot, const char *value) {
    char *next = g_strdup(value ? value : "");
    g_free(*slot);
    *slot = next;
}
static void set_margins(GtkWidget *w, int px) {
    gtk_widget_set_margin_start(w, px);
    gtk_widget_set_margin_end(w, px);
    gtk_widget_set_margin_top(w, px);
    gtk_widget_set_margin_bottom(w, px);
}
static GtkWidget *scroll(GtkWidget *child) {
    GtkWidget *s = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(s), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(s), child);
    return s;
}
static char *buffer_text(GtkWidget *w) {
    GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w));
    GtkTextIter a, z;
    gtk_text_buffer_get_bounds(b, &a, &z);
    return gtk_text_buffer_get_text(b, &a, &z, FALSE);
}
static void set_input(ChatUI *ui, const char *s) {
    ui->writing_input = TRUE;
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(ui->entry)), s ? s : "", -1);
    ui->writing_input = FALSE;
}
/* 即使读取失败也要退出运行中状态。错误与重读入口在输入区上方，不会被后续状态提示覆盖。 */
static void clear_running(ChatUI *ui) {
    gtk_widget_hide(ui->stop);
    gtk_widget_hide(ui->live_reasoning);
    gtk_label_set_text(GTK_LABEL(ui->live_reasoning_text),"");
    gtk_label_set_text(GTK_LABEL(ui->busy_label),"");
}
/* 工作线程持有存储或聊天尚未读回时，旧选项不能继续作用于当前聊天。 */
static void disable_chat_options(ChatUI *ui) {
    GtkWidget *options[]={ui->model_picker,ui->permission_mode,ui->plan_mode,ui->plan_draft,
                          ui->goal,ui->schedule,ui->persistent_shell};
    for(guint i=0;i<G_N_ELEMENTS(options);i++)
        if(options[i])gtk_widget_set_sensitive(options[i],FALSE);
}
static gboolean reload_error(ChatUI *ui,const char *message) {
    copilot_status(ui->client,message);
    if(!ui->chat||ui->client->busy)return FALSE;
    ui->reload_needed=TRUE;
    clear_running(ui);
    gtk_widget_hide(ui->progress);
    gtk_widget_hide(ui->recover);
    gtk_widget_hide(ui->end_turn);
    gtk_widget_hide(ui->retry);
    gtk_widget_set_sensitive(ui->send,FALSE);
    disable_chat_options(ui);
    gtk_widget_set_sensitive(ui->workspace_change,FALSE);
    gtk_widget_set_sensitive(ui->workspace_clear,FALSE);
    gtk_widget_set_sensitive(ui->manage,FALSE);
    gtk_widget_set_sensitive(ui->entry,ui->draft_dirty);
    gtk_label_set_text(GTK_LABEL(ui->reload_notice),message);
    gtk_widget_show(ui->reload_bar);
    return FALSE;
}
static void reload_clicked(GtkButton *button,ChatUI *ui) {
    (void)button;
    LinuxClient *c=ui->client;
    if(c->busy||c->closing||c->pending_identity||c->native_dispatching)return;
    if(refresh_chat(ui))copilot_status(c,"对话已重新加载。");
}
/* 定时器只负责延迟，不代表已写入。保存失败后仍由原聊天的输入框持有草稿。 */
static gboolean save_input(ChatUI *ui) {
    if(ui->draft_timer){
        g_source_remove(ui->draft_timer);
        ui->draft_timer=0;
    }
    if(!ui->draft_dirty)return TRUE;
    if(ui->client->busy)return FALSE;
    /* 其他入口可能已切换选中项。保存只认正在显示的原会话和身份，不把草稿写到新目标。 */
    if(!ui->draft_for||!*ui->draft_for||g_strcmp0(ui->draft_for,ui->reference_chat)||
       g_strcmp0(ui->reference_domain,ui->client->data_dir))
        return reload_error(ui,"草稿所属对话已变化，请先保留输入并重新加载。");
    g_autofree char *s=buffer_text(ui->entry);
    if(!chat_prop(ui,ui->draft_for,"draft",json_object_new_string(s)))
        return reload_error(ui,"草稿尚未保存，输入仍在本窗口。请重新加载以重试保存。");
    ui->draft_dirty=FALSE;
    return TRUE;
}
static gboolean flush_draft(gpointer ptr) {
    ChatUI *ui=ptr;
    ui->draft_timer=0;
    save_input(ui);
    return G_SOURCE_REMOVE;
}
gboolean copilot_chat_try_flush(LinuxClient *client) {
    ChatUI *ui = g_object_get_data(G_OBJECT(client->window), state_key);
    return !ui||save_input(ui);
}
void copilot_chat_flush(LinuxClient *client) {
    copilot_chat_try_flush(client);
}
static void draft_changed(GtkTextBuffer *b, ChatUI *ui) {
    (void)b;
    if (ui->writing_input || ui->client->busy || !ui->draft_for || !*ui->draft_for)
        return;
    g_clear_pointer(&ui->submitted_input,g_free);
    ui->draft_dirty=TRUE;
    if (ui->draft_timer)
        g_source_remove(ui->draft_timer);
    ui->draft_timer = g_timeout_add(250, flush_draft, ui);
}
static void release_ui(gpointer p) {
    ChatUI *ui = p;
    dc_portal_capture_free(ui->capture);g_free(ui->capture_chat);g_free(ui->capture_directory);
    if (ui->draft_timer)
        g_source_remove(ui->draft_timer);
    if (ui->goal_timer)
        g_source_remove(ui->goal_timer);
    if (ui->schedule_timer)
        g_source_remove(ui->schedule_timer);
    g_clear_pointer(&ui->schedule_attempts,g_hash_table_unref);
    g_free(ui->schedule_cursor);
    g_free(ui->schedule_directory);
    json_object_put(ui->projects);
    json_object_put(ui->chats);
    g_free(ui->retry_chat);
    g_free(ui->retry_directory);
    g_free(ui->retry_run);
    g_free(ui->reference_chat);
    g_free(ui->reference_domain);
    g_hash_table_unref(ui->references);
    g_free(ui->pending_attachment);
    g_free(ui->queue_revision);
    g_clear_object(&ui->rows);g_clear_object(&ui->archive_rows);
    g_free(ui->draft_for);
    g_free(ui->submitted_input);
    g_free(ui->file_dir);
    g_free(ui);
}
static ChatUI *state(LinuxClient *client) {
    ChatUI *ui = g_object_get_data(G_OBJECT(client->window), state_key);
    if (!ui) {
        ui = g_new0(ChatUI, 1);
        ui->client = client;
        ui->references = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
        g_object_set_data_full(G_OBJECT(client->window), state_key, ui, release_ui);
        g_signal_connect(client->window,"destroy",G_CALLBACK(capture_owner_destroyed),ui);
    }
    return ui;
}
static void save_original_attachment(GtkWindow *parent,Json *attachment,GtkLabel *status,
                                     LinuxClient *client,guint transition,const char *chat) {
    const char *prefix="data:application/octet-stream;base64,";
    const char *data=str(attachment,"dataURL");
    int64_t expected=json_object_get_int64(get(attachment,"bytes"));
    if(expected<0||expected>1048576||!g_str_has_prefix(data,prefix))return;
    gsize size=0;
    guchar *bytes=g_base64_decode(data+strlen(prefix),&size);
    if(size!=(gsize)expected){
        gtk_label_set_text(status,"原文件数据不完整。");
        g_free(bytes);return;
    }
    GtkWidget *dialog=gtk_file_chooser_dialog_new("保存原文件",parent,GTK_FILE_CHOOSER_ACTION_SAVE,
        "取消",GTK_RESPONSE_CANCEL,"保存",GTK_RESPONSE_ACCEPT,NULL);
    g_object_ref_sink(dialog);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog),TRUE);
    GtkFileChooser *chooser=GTK_FILE_CHOOSER(dialog);
    gtk_file_chooser_set_do_overwrite_confirmation(chooser,TRUE);
    char *name=g_path_get_basename(str(attachment,"name"));
    gtk_file_chooser_set_current_name(chooser,name);
    g_free(name);
    if(gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_ACCEPT&&gtk_widget_get_realized(GTK_WIDGET(parent))&&
       client->transition==transition&&!g_strcmp0(client->chat_id,chat)){
        GFile *file=gtk_file_chooser_get_file(chooser);
        gboolean saved=file&&g_file_is_native(file)&&g_file_replace_contents(file,(const char *)bytes,size,
            NULL,FALSE,G_FILE_CREATE_PRIVATE|G_FILE_CREATE_REPLACE_DESTINATION,NULL,NULL,NULL);
        if(file)g_object_unref(file);
        gtk_label_set_text(status,saved?"已保存原文件。":"无法保存原文件，请检查所选位置。");
    }
    gtk_widget_destroy(dialog);
    g_object_unref(dialog);
    g_free(bytes);
}
static gboolean preview_attachment(ChatUI *ui, Json *attachment, gboolean adding) {
    if (!attachment)
        return FALSE;
    GtkWidget *d = gtk_dialog_new_with_buttons(str(attachment, "name"), ui->client->window,
                                               GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "关闭",
                                               GTK_RESPONSE_CLOSE, NULL);
    g_object_ref_sink(d);
    gboolean binary=!strcmp(str(attachment,"format"),"file");
    guint transition=ui->client->transition;
    g_autofree char *chat=g_strdup(ui->client->chat_id);
    GtkLabel *status=NULL;
    if (adding)
        gtk_dialog_add_button(GTK_DIALOG(d), "添加到本轮", GTK_RESPONSE_APPLY);
    else if(binary)
        gtk_dialog_add_button(GTK_DIALOG(d),"保存原文件…",GTK_RESPONSE_ACCEPT);
    gtk_window_set_default_size(GTK_WINDOW(d), 560, 380);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
    set_margins(area, 12);
    const char *data = str(attachment, "dataURL");
    if (!strcmp(str(attachment, "format"), "png") && g_str_has_prefix(data, "data:image/png;base64,")) {
        gsize size = 0;
        guchar *bytes = g_base64_decode(data + strlen("data:image/png;base64,"), &size);
        GInputStream *stream = g_memory_input_stream_new_from_data(bytes, size, g_free);
        GdkPixbuf *image = gdk_pixbuf_new_from_stream_at_scale(stream, 490, 330, TRUE, NULL, NULL);
        g_object_unref(stream);
        if (image) {
            gtk_box_pack_start(GTK_BOX(area), gtk_image_new_from_pixbuf(image), TRUE, TRUE, 0);
            g_object_unref(image);
        } else {
            gtk_widget_destroy(d);
            g_object_unref(d);
            copilot_status(ui->client, "无法预览此 PNG 图片。");
            return FALSE;
        }
    } else if(binary) {
        char *detail=g_format_size((guint64)json_object_get_int64(get(attachment,"bytes")));
        GtkWidget *metadata=gtk_label_new(detail);
        g_free(detail);
        gtk_box_pack_start(GTK_BOX(area),metadata,FALSE,FALSE,0);
        status=GTK_LABEL(gtk_label_new(adding?"模型会先收到文件信息，允许读取工具时可按需读取。":"二进制文件可保存到所选位置。"));
        gtk_box_pack_start(GTK_BOX(area),GTK_WIDGET(status),FALSE,FALSE,0);
    } else {
        GtkWidget *text = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(text), FALSE);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text), GTK_WRAP_WORD_CHAR);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)), str(attachment, "text"),
                                 -1);
        gtk_box_pack_start(GTK_BOX(area), scroll(text), TRUE, TRUE, 0);
    }
    gtk_widget_show_all(d);
    int response;
    while((response=gtk_dialog_run(GTK_DIALOG(d)))==GTK_RESPONSE_ACCEPT&&binary&&!adding){
        save_original_attachment(GTK_WINDOW(d),attachment,status,ui->client,transition,chat);
        if(!gtk_widget_get_realized(d))break;
    }
    gtk_widget_destroy(d);
    g_object_unref(d);
    return response==GTK_RESPONSE_APPLY;
}
static void open_attachment(GtkButton *b, ChatUI *ui) {
    Json *attachment = g_object_get_data(G_OBJECT(b), "attachment");
    if (!attachment)
        return;
    Json *r = request("attachments.read");
    put(r, "chat", ui->client->chat_id);
    if (get(attachment, "sequence")) {
        json_object_object_add(r, "sequence", json_object_get(get(attachment, "sequence")));
        put(r, "canonicalHash", str(attachment, "canonicalHash"));
        put(r, "attachmentID", str(attachment, "id"));
    } else if (flag(attachment, "queued")) {
        put(r, "op", "attachments.readQueued");
        put(r, "id", str(attachment, "id"));
    } else
        put(r, "draftID", str(attachment, "id"));
    Json *data = ui_call(ui->client, UI_READ, r);
    preview_attachment(ui, data, FALSE);
    json_object_put(data);
}
static void release_json(gpointer ptr) {
    json_object_put(ptr);
}
static void attach_button(ChatUI *ui, GtkWidget *box, Json *attachment) {
    if (!attachment || !*str(attachment, "name"))
        return;
    char *title = g_strdup_printf("附件 · %s", str(attachment, "name"));
    GtkWidget *b = ui_button(box, title, G_CALLBACK(open_attachment), ui);
    g_free(title);
    g_object_set_data_full(G_OBJECT(b), "attachment", json_object_get(attachment), release_json);
}
static void remove_attachment(GtkButton *b, ChatUI *ui) {
    (void)b;
    if (ui->client->busy || !ui->pending_attachment)
        return;
    Json *r = request("attachments.remove");
    put(r, "chat", ui->client->chat_id);
    put(r, "expectedID", ui->pending_attachment);
    json_object_put(call(ui, r, NULL));
    copilot_chat_refresh(ui->client);
}
static gboolean queue_file(ChatUI *ui,const char *path) {
    Json *r=request("attachments.queueFile");put(r,"chat",ui->client->chat_id);put(r,"path",path);
    const char *extension=strrchr(path,'.');put(r,"format",extension&&!g_ascii_strcasecmp(extension,".png")?"png":"file");
    gboolean accepted=FALSE;json_object_put(call(ui,r,&accepted));return accepted;
}
static void add_attachment(GtkButton *b, ChatUI *ui) {
    (void)b;LinuxClient *c=ui->client;if(c->busy||!c->chat_id)return;
    guint transition=c->transition;g_autofree char *chat=g_strdup(c->chat_id);
    GtkWindow *owner=g_object_ref(c->window);
    GtkWidget *choose=gtk_file_chooser_dialog_new("添加文件",owner,GTK_FILE_CHOOSER_ACTION_OPEN,"取消",GTK_RESPONSE_CANCEL,"添加附件",GTK_RESPONSE_ACCEPT,NULL);
    g_object_ref_sink(choose);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(choose),TRUE);
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(choose),TRUE);
    GSList *files=gtk_dialog_run(GTK_DIALOG(choose))==GTK_RESPONSE_ACCEPT?gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(choose)):NULL;
    gtk_widget_destroy(choose);g_object_unref(choose);
    if(gtk_widget_get_realized(GTK_WIDGET(owner))&&c->transition==transition&&!g_strcmp0(c->chat_id,chat)){
        for(GSList *item=files;item;item=item->next)queue_file(ui,item->data);
        copilot_chat_refresh(c);
    }
    g_slist_free_full(files,g_free);
    g_object_unref(owner);
}
static void remove_queued(GtkButton *b,ChatUI *ui) {
    if(ui->client->busy)return;
    Json *r=request("attachments.removeQueued");put(r,"chat",ui->client->chat_id);
    put(r,"id",g_object_get_data(G_OBJECT(b),"attachment-id"));put(r,"revision",ui->queue_revision);
    json_object_put(call(ui,r,NULL));copilot_chat_refresh(ui->client);
}
/* Wayland may reuse one drag context across gestures and report time=0.
 * Reset deduplication at a new drop, not by context lifetime or timestamp. */
static gboolean uri_drop_begin(GtkWidget *widget,GdkDragContext *context,gint x,gint y,guint time,ChatUI *ui){
 (void)widget;(void)x;(void)y;(void)time;(void)ui;
 g_object_set_data(G_OBJECT(context),"dunlin.uri-drop.done",NULL);return FALSE;
}
static void drop_files(GtkWidget *widget,GdkDragContext *context,gint x,gint y,GtkSelectionData *data,guint info,guint time,ChatUI *ui) {
    (void)info;
    if(gtk_selection_data_get_target(data)!=gdk_atom_intern_static_string("text/uri-list"))return;
    /* GtkTextView also requests URI data through its class handler. Own this
     * URI drop once; do not let the default handler insert the paths again. */
    g_signal_stop_emission_by_name(widget,"drag-data-received");
    if(g_object_get_data(G_OBJECT(context),"dunlin.uri-drop.done"))return;
    g_object_set_data(G_OBJECT(context),"dunlin.uri-drop.done",GINT_TO_POINTER(1));
    gboolean accepted=FALSE,attempted=FALSE;
    if(!ui->client->busy&&!ui->capture&&ui->client->chat_id&&gtk_widget_get_sensitive(ui->entry)) {
        gchar **uris=gtk_selection_data_get_uris(data);GString *paths=g_string_new(NULL);
        for(guint i=0;uris&&uris[i];i++) {gchar *host=NULL,*path=g_filename_from_uri(uris[i],&host,NULL);
            if(path&&(!host||!*host||!g_ascii_strcasecmp(host,"localhost"))) {
                attempted=TRUE;
                if(widget==ui->entry){if(paths->len)g_string_append_c(paths,'\n');g_string_append(paths,path);accepted=TRUE;}else accepted=queue_file(ui,path)||accepted;
            }g_free(path);g_free(host);
        }
        if(paths->len){GtkTextIter iter;gint bx,by;gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(ui->entry),GTK_TEXT_WINDOW_WIDGET,x,y,&bx,&by);gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(ui->entry),&iter,bx,by);gtk_text_buffer_insert(gtk_text_view_get_buffer(GTK_TEXT_VIEW(ui->entry)),&iter,paths->str,-1);}
        g_string_free(paths,TRUE);g_strfreev(uris);if(widget!=ui->entry)copilot_chat_refresh(ui->client);
    }
    if(!accepted&&!attempted)copilot_status(ui->client,ui->capture||ui->client->busy?"当前正在执行或截图，请结束后再添加文件。":"文件未添加，请先打开可编辑的聊天并拖入本机文件。");
    gtk_drag_finish(context,accepted,FALSE,time);
}
static gboolean clipboard_attachment(ChatUI *ui) {
    LinuxClient *c = ui->client;
    if (!c->chat_id || c->busy || ui->capture || !gtk_widget_is_sensitive(ui->entry))
        return FALSE;
    GtkClipboard *clipboard = gtk_widget_get_clipboard(ui->entry, GDK_SELECTION_CLIPBOARD);
    GdkAtom png = gdk_atom_intern_static_string("image/png");
    GtkSelectionData *selection = gtk_clipboard_wait_for_contents(clipboard, png);
    const guchar *bytes = NULL;
    gsize length = 0;
    char *converted = NULL;
    if (selection && gtk_selection_data_get_length(selection) > 0) {
        bytes = gtk_selection_data_get_data(selection);
        length = (gsize)gtk_selection_data_get_length(selection);
    } else {
        GdkPixbuf *bitmap = gtk_clipboard_wait_for_image(clipboard);
        if (!bitmap) {
            if (selection)
                gtk_selection_data_free(selection);
            return FALSE;
        }
        if (gdk_pixbuf_get_width(bitmap) <= DL_IMAGE_MAX_DIMENSION &&
            gdk_pixbuf_get_height(bitmap) <= DL_IMAGE_MAX_DIMENSION &&
            gdk_pixbuf_save_to_buffer(bitmap, &converted, &length, "png", NULL, NULL))
            bytes = (const guchar *)converted;
        g_object_unref(bitmap);
    }
    if (!bytes || length > DL_IMAGE_MAX_BYTES) {
        copilot_status(c, "图片超出附件大小或像素限制。");
    } else {
        const char *name = "剪贴板图片.png";
        Json *response = take_json(dc_attachment_preview(name, "clipboard", 1, bytes, length));
        if (!flag(response, "ok"))
            copilot_status(c, str(response, "error"));
        else if (preview_attachment(ui, get(response, "data"), TRUE)) {
            g_mutex_lock(&c->lock);
            Json *staged = take_json(dc_attachment_stage(c->store, c->chat_id, ui->pending_attachment, name,
                                                         "clipboard", 1, bytes, length));
            g_mutex_unlock(&c->lock);
            if (!flag(staged, "ok"))
                copilot_status(c, str(staged, "error"));
            json_object_put(staged);
            copilot_chat_refresh(c);
        }
        json_object_put(response);
    }
    if (selection)
        gtk_selection_data_free(selection);
    g_free(converted);
    return TRUE;
}
static void paste_attachment(GtkButton *b, ChatUI *ui) {
    (void)b;
    if (!clipboard_attachment(ui))
        copilot_status(ui->client, "剪贴板没有可添加的图片。");
}

static void composer_extra(GtkButton *button,ChatUI *ui){GtkPopover *popover=gtk_menu_button_get_popover(GTK_MENU_BUTTON(ui->add_menu));if(popover)gtk_popover_popdown(popover);copilot_show(ui->client,g_object_get_data(G_OBJECT(button),"composer.page"));}
static void capture_owner_destroyed(GtkWidget *window,ChatUI *ui){
 (void)window;dc_portal_capture *capture=ui->capture;ui->capture=NULL;ui->capture_dialog=NULL;g_clear_pointer(&ui->capture_chat,g_free);g_clear_pointer(&ui->capture_directory,g_free);dc_portal_capture_free(capture);
}
static void capture_finished(void *raw,dc_portal_capture_status status,const char *uri){
 ChatUI *ui=raw;dc_portal_capture *capture=ui->capture;ui->capture=NULL;
 if(ui->capture_inline_cancel)gtk_widget_hide(ui->capture_inline_cancel);
 if(ui->capture_dialog){GtkWidget *dialog=ui->capture_dialog;ui->capture_dialog=NULL;gtk_widget_destroy(dialog);}
 gboolean target=!g_strcmp0(ui->capture_chat,ui->client->chat_id)&&!g_strcmp0(ui->capture_directory,ui->client->data_dir)&&!ui->client->busy;
 if(status==DC_PORTAL_CAPTURE_OK&&target){GError *error=NULL;char *host=NULL,*path=g_filename_from_uri(uri,&host,&error);if(path&&g_path_is_absolute(path)&&(!host||!*host||!g_ascii_strcasecmp(host,"localhost"))){gboolean resized=FALSE;char *prepared=dl_gtk_screenshot_prepare(path,DL_IMAGE_MAX_DIMENSION,DL_IMAGE_MAX_BYTES,&resized,&error);if(prepared){gboolean added=queue_file(ui,prepared);char *directory=g_path_get_dirname(prepared);g_unlink(prepared);g_rmdir(directory);g_free(directory);g_free(prepared);if(added&&resized)copilot_status(ui->client,"截图已按比例缩小至最长边 1024 像素以内并添加，原始截图未修改。");}else copilot_status(ui->client,"截图无法转换为附件，请缩小截图区域后重试。");}else copilot_status(ui->client,"系统截图没有返回可读取的本地图片，未添加附件。");g_clear_error(&error);g_free(host);g_free(path);}
 else if(status==DC_PORTAL_CAPTURE_OK)copilot_status(ui->client,"聊天或身份已变化，截图未添加。请在目标聊天重新截图。");
 else if(status==DC_PORTAL_CAPTURE_CANCELLED)copilot_status(ui->client,"已取消截图，可继续添加附件。");
 else if(status==DC_PORTAL_CAPTURE_TIMEOUT)copilot_status(ui->client,"等待系统截图超时，可重试或粘贴系统截图。");
 else copilot_status(ui->client,"未获取到截图。可重试、选择“整屏截图”，或使用系统截图后粘贴图片。");
 g_clear_pointer(&ui->capture_chat,g_free);g_clear_pointer(&ui->capture_directory,g_free);dc_portal_capture_free(capture);copilot_chat_refresh(ui->client);
}
static void capture_cancel(GtkDialog *d,gint response,ChatUI *ui){(void)d;(void)response;if(ui->capture)dc_portal_capture_cancel(ui->capture);}
static void capture_dialog_destroyed(GtkWidget *d,ChatUI *ui){if(ui->capture_dialog==d)ui->capture_dialog=NULL;}
static void screenshot_begin(ChatUI *ui,gboolean interactive){
 if(ui->capture||ui->client->busy||!ui->client->chat_id||!*ui->client->chat_id)return;
 GtkPopover *popover=gtk_menu_button_get_popover(GTK_MENU_BUTTON(ui->add_menu));if(popover)gtk_popover_popdown(popover);
 ui->capture_chat=g_strdup(ui->client->chat_id);ui->capture_directory=g_strdup(ui->client->data_dir);char *parent=g_strdup("");
#ifdef GDK_WINDOWING_X11
 GdkWindow *window=gtk_widget_get_window(GTK_WIDGET(ui->client->window));if(window&&GDK_IS_X11_WINDOW(window)){g_free(parent);parent=g_strdup_printf("x11:%lx",(unsigned long)gdk_x11_window_get_xid(window));}
#endif
 dc_portal_capture_options options={180000,interactive};ui->capture=dc_portal_capture_begin_with_options(parent,&options,capture_finished,ui);g_free(parent);
 if(!ui->capture){g_clear_pointer(&ui->capture_chat,g_free);g_clear_pointer(&ui->capture_directory,g_free);copilot_status(ui->client,"无法开始系统截图，请重试。");return;}
 gtk_widget_set_sensitive(ui->add_menu,FALSE);gtk_widget_set_sensitive(ui->add_attachment,FALSE);gtk_widget_set_sensitive(ui->paste,FALSE);gtk_widget_set_sensitive(ui->capture_button,FALSE);gtk_widget_set_sensitive(ui->capture_fullscreen,FALSE);
 if(!interactive){gtk_widget_show(ui->capture_inline_cancel);copilot_status(ui->client,"正在请求系统整屏截图，请在系统窗口确认；也可取消。");return;}
 ui->capture_dialog=gtk_dialog_new_with_buttons("正在截图",ui->client->window,GTK_DIALOG_DESTROY_WITH_PARENT,"取消截图",GTK_RESPONSE_CANCEL,NULL);GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(ui->capture_dialog));gtk_container_set_border_width(GTK_CONTAINER(area),20);gtk_box_pack_start(GTK_BOX(area),ui_label("请在系统截图窗口选择区域。取消后可继续添加附件。"),FALSE,FALSE,0);g_signal_connect(ui->capture_dialog,"response",G_CALLBACK(capture_cancel),ui);g_signal_connect(ui->capture_dialog,"destroy",G_CALLBACK(capture_dialog_destroyed),ui);gtk_widget_show_all(ui->capture_dialog);
}
static void screenshot(GtkButton *b,ChatUI *ui){(void)b;screenshot_begin(ui,TRUE);}
static void screenshot_fullscreen(GtkButton *b,ChatUI *ui){(void)b;screenshot_begin(ui,FALSE);}
static void screenshot_inline_cancel(GtkButton *b,ChatUI *ui){(void)b;if(ui->capture)dc_portal_capture_cancel(ui->capture);}
static void render_attachment(ChatUI *ui, Json *chat) {
    ui_clear(ui->pending_box);
    g_clear_pointer(&ui->pending_attachment, g_free);
    g_clear_pointer(&ui->queue_revision,g_free);ui->queued_count=0;gtk_widget_hide(ui->pending_scroll);
    gtk_widget_set_sensitive(ui->add_menu, chat && !flag(chat, "active") && !ui->capture);
    gtk_widget_set_sensitive(ui->add_attachment, chat && !flag(chat, "active") && !ui->capture);
    gtk_widget_set_sensitive(ui->paste, chat && !flag(chat, "active") && !ui->capture);
    if(ui->capture_button)gtk_widget_set_sensitive(ui->capture_button,chat&&!flag(chat,"active")&&!ui->capture);
    if(ui->capture_fullscreen)gtk_widget_set_sensitive(ui->capture_fullscreen,chat&&!flag(chat,"active")&&!ui->capture);
    if(ui->capture_inline_cancel)gtk_widget_set_visible(ui->capture_inline_cancel,ui->capture&&!ui->capture_dialog);
    if (!chat)
        return;
    Json *r = request("attachments.pending");
    put(r, "chat", str(chat, "id"));
    Json *pending = ui_call(ui->client, UI_READ, r);
    if (*str(pending, "id")) {
        ui->pending_attachment = g_strdup(str(pending, "id"));
        attach_button(ui, ui->pending_box, pending);
        GtkWidget *remove = ui_button(ui->pending_box, "移除附件", G_CALLBACK(remove_attachment), ui);
        gtk_widget_set_sensitive(remove, !flag(chat, "active"));
        gtk_widget_show_all(ui->pending_box);
    }
    Json *list_request=request("attachments.pendingList");put(list_request,"chat",str(chat,"id"));
    Json *list=ui_call(ui->client,UI_READ,list_request),*items=get(list,"items");ui->queue_revision=g_strdup(str(list,"revision"));
    for(size_t i=0;i<json_object_array_length(items);i++) {Json *item=json_object_array_get_idx(items,i);
        if(!g_strcmp0(str(item,"id"),ui->pending_attachment))continue;
        json_object_object_add(item,"queued",json_object_new_boolean(1));ui->queued_count++;attach_button(ui,ui->pending_box,item);
        GtkWidget *remove=ui_button(ui->pending_box,"移除附件",G_CALLBACK(remove_queued),ui);g_object_set_data_full(G_OBJECT(remove),"attachment-id",g_strdup(str(item,"id")),g_free);gtk_widget_set_sensitive(remove,!flag(chat,"active"));
    }
    gtk_widget_show_all(ui->pending_box);gtk_widget_set_visible(ui->pending_scroll,ui->queued_count>0||ui->pending_attachment!=NULL);json_object_put(list);json_object_put(pending);
}

static void remember_message(GtkMenuItem *item,ChatUI *ui){
 Json *source=g_object_get_data(G_OBJECT(item),"message");const char *chat=g_object_get_data(G_OBJECT(item),"chat"),*directory=g_object_get_data(G_OBJECT(item),"directory");
 if(ui->client->busy||g_strcmp0(directory,ui->client->data_dir)||!*str(source,"sourceHash")||!get(source,"sequence"))return;
 Json *subjects=ui_call(ui->client,UI_KNOWLEDGE,request("memory.subjects"));if(!subjects)return;
 GtkWidget *d=gtk_dialog_new_with_buttons("保存为记忆候选",ui->client->window,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"取消",GTK_RESPONSE_CANCEL,"保存候选",GTK_RESPONSE_ACCEPT,NULL),*area=gtk_dialog_get_content_area(GTK_DIALOG(d)),*subject=gtk_combo_box_text_new(),*kind=gtk_combo_box_text_new(),*text=gtk_text_view_new(),*feedback=ui_label("");set_margins(area,20);
 gtk_box_pack_start(GTK_BOX(area),ui_label("描述对象"),FALSE,FALSE,4);gtk_box_pack_start(GTK_BOX(area),subject,FALSE,FALSE,4);
 for(size_t i=0;i<json_object_array_length(subjects);i++){Json *s=json_object_array_get_idx(subjects,i);gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(subject),str(s,"id"),str(s,"name"));}gtk_combo_box_set_active(GTK_COMBO_BOX(subject),0);
 gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kind),"preference","偏好");gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kind),"fact","事实陈述");gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(kind),"inference","推断");gtk_combo_box_set_active(GTK_COMBO_BOX(kind),0);gtk_box_pack_start(GTK_BOX(area),kind,FALSE,FALSE,4);
 gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)),str(source,"content"),-1);gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text),GTK_WRAP_WORD_CHAR);gtk_widget_set_size_request(text,480,160);gtk_box_pack_start(GTK_BOX(area),text,TRUE,TRUE,8);gtk_box_pack_start(GTK_BOX(area),ui_label("候选保留原消息来源；不会自动确认为事实。"),FALSE,FALSE,4);gtk_box_pack_start(GTK_BOX(area),feedback,FALSE,FALSE,4);gtk_widget_show_all(d);
 while(gtk_dialog_run(GTK_DIALOG(d))==GTK_RESPONSE_ACCEPT){GtkTextIter start,end;GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(text));gtk_text_buffer_get_bounds(buffer,&start,&end);char *body=gtk_text_buffer_get_text(buffer,&start,&end,FALSE);const char *subject_id=gtk_combo_box_get_active_id(GTK_COMBO_BOX(subject));if(!subject_id||!*body||strlen(body)>4096){gtk_label_set_text(GTK_LABEL(feedback),"请选择描述对象，并填写不超过 4096 字节的候选内容。");g_free(body);continue;}Json *q=request("memory.create");char *id=g_uuid_string_random();put(q,"id",id);g_free(id);put(q,"subject",subject_id);put(q,"kind",gtk_combo_box_get_active_id(GTK_COMBO_BOX(kind)));put(q,"text",body);g_free(body);put(q,"scope","chat");put(q,"scopeID",chat);put(q,"sourceChat",chat);put(q,"sourceHash",str(source,"sourceHash"));json_object_object_add(q,"sourceSequence",json_object_get(get(source,"sequence")));json_object_object_add(q,"independent",json_object_new_boolean(FALSE));Json *saved=ui_call(ui->client,UI_KNOWLEDGE,q);if(saved){json_object_put(saved);copilot_status(ui->client,"已保存记忆候选，尚未确认为事实。");break;}gtk_label_set_text(GTK_LABEL(feedback),"保存失败，来源可能已变化，请重新载入聊天。");}
 gtk_widget_destroy(d);json_object_put(subjects);
}
static const char *const skill_draft_fields[]={"title","applicability","steps","checks","redactions"};

static void skill_draft_field_set(GtkWidget *field,Json *draft,size_t index){
    const char *key=skill_draft_fields[index];
    if(index<2){
        gtk_entry_set_text(GTK_ENTRY(field),str(draft,key));
        return;
    }
    GString *rows=g_string_new(NULL);
    Json *list=get(draft,key);
    for(size_t i=0;json_object_is_type(list,json_type_array)&&i<json_object_array_length(list);i++){
        if(i)g_string_append_c(rows,'\n');
        g_string_append(rows,json_object_get_string(json_object_array_get_idx(list,i)));
    }
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(field)),rows->str,-1);
    g_string_free(rows,TRUE);
}

static GtkWidget *skill_draft_field(GtkWidget *form,const char *label,Json *draft,size_t index){
    GtkWidget *caption=ui_label(label),*field=index<2?gtk_entry_new():gtk_text_view_new();
    if(index>=2){
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(field),GTK_WRAP_WORD_CHAR);
        gtk_widget_set_size_request(field,-1,54);
    }
    skill_draft_field_set(field,draft,index);
    gtk_widget_set_name(field,skill_draft_fields[index]);
    gtk_widget_set_sensitive(field,!flag(draft,"approved"));
    atk_object_set_name(gtk_widget_get_accessible(field),label);
    gtk_box_pack_start(GTK_BOX(form),caption,FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(form),field,FALSE,FALSE,0);
    return field;
}

static Json *skill_draft_field_value(GtkWidget *field){
    if(GTK_IS_ENTRY(field))return json_object_new_string(gtk_entry_get_text(GTK_ENTRY(field)));
    GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(field));
    GtkTextIter start,end;
    gtk_text_buffer_get_bounds(buffer,&start,&end);
    char *text=gtk_text_buffer_get_text(buffer,&start,&end,FALSE);
    char **lines=g_strsplit(text,"\n",-1);
    Json *values=json_object_new_array();
    for(char **line=lines;*line;line++){
        if(*g_strstrip(*line))json_object_array_add(values,json_object_new_string(*line));
    }
    g_strfreev(lines);
    g_free(text);
    return values;
}

static Json *skill_draft_write(LinuxClient *client,const char *op,Json *draft,GtkWidget **fields){
    Json *r=request(op);
    put(r,"id",str(draft,"id"));
    json_object_object_add(r,"revision",json_object_get(get(draft,"revision")));
    if(fields){
        for(size_t i=0;i<G_N_ELEMENTS(skill_draft_fields);i++)
            json_object_object_add(r,skill_draft_fields[i],skill_draft_field_value(fields[i]));
    }
    return ui_call(client,UI_WORKSPACE,r);
}

typedef struct {
    LinuxClient *client;
    Json *draft;
    char *identity;
    GtkWidget *dialog,*status,*models,*suggest,*stop,*fields[G_N_ELEMENTS(skill_draft_fields)];
    Json *configuration;
    GCancellable *suggestion;
} SkillDraftEditor;

typedef struct {
    dc_store *store;
    char *id,*model,*credential;
    int64_t draft_revision,config_revision;
} SkillDraftProposal;

static void skill_draft_release(gpointer data){
    SkillDraftEditor *editor=data;
    g_free(editor->identity);
    json_object_put(editor->draft);
    json_object_put(editor->configuration);
    g_clear_object(&editor->suggestion);
    g_free(editor);
}

static void skill_proposal_release(gpointer data){
    SkillDraftProposal *job=data;
    if(job->store)dc_close(job->store);
    if(job->credential){
        volatile char *value=job->credential;
        for(size_t i=strlen(job->credential);i;i--)*value++=0;
        g_free(job->credential);
    }
    g_free(job->id);g_free(job->model);g_free(job);
}
static int skill_proposal_cancelled(void *raw){
    return g_cancellable_is_cancelled(G_CANCELLABLE(raw));
}
static void skill_proposal_work(GTask *task,gpointer owner,gpointer data,GCancellable *cancellation){
    (void)owner;
    SkillDraftProposal *job=data;
    dc_hooks hooks={.user=cancellation,.cancelled=skill_proposal_cancelled};
    char *reply=dc_skill_draft_propose(job->store,job->id,job->draft_revision,job->model,
                                    job->config_revision,job->credential,&hooks);
    g_task_return_pointer(task,reply,dc_free);
}
static void skill_proposal_controls(SkillDraftEditor *editor,gboolean idle){
    gtk_widget_set_sensitive(editor->models,idle);
    gtk_widget_set_sensitive(editor->suggest,idle&&gtk_combo_box_get_active_id(GTK_COMBO_BOX(editor->models)));
    gtk_widget_set_sensitive(editor->stop,!idle);
    gtk_dialog_set_response_sensitive(GTK_DIALOG(editor->dialog),GTK_RESPONSE_APPLY,idle);
    gtk_dialog_set_response_sensitive(GTK_DIALOG(editor->dialog),GTK_RESPONSE_ACCEPT,idle);
    for(size_t i=0;i<G_N_ELEMENTS(editor->fields);i++)gtk_widget_set_sensitive(editor->fields[i],idle);
}
static void skill_proposal_done(GObject *owner,GAsyncResult *result,gpointer raw){
    SkillDraftEditor *editor=raw;
    GError *error=NULL;
    Json *reply=take_json(g_task_propagate_pointer(G_TASK(result),&error));
    gboolean cancelled=error&&g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED);
    gboolean visible=gtk_widget_get_visible(GTK_WIDGET(owner));
    g_clear_error(&error);
    g_clear_object(&editor->suggestion);
    if(visible){
        skill_proposal_controls(editor,TRUE);
        Json *fields=get(reply,"data");
        if(flag(reply,"ok")&&fields&&!g_strcmp0(editor->identity,editor->client->data_dir)&&
           !editor->client->pending_identity&&!editor->client->closing){
            for(size_t i=0;i<G_N_ELEMENTS(editor->fields);i++)skill_draft_field_set(editor->fields[i],fields,i);
            gtk_label_set_text(GTK_LABEL(editor->status),"拟稿已填入。请检查内容后保存。");
        }else{
            const char *code=str(reply,"error"),*status="模型未返回可用的草稿。";
            if(cancelled||!strcmp(code,"skill_draft_proposal_cancelled"))status="已取消拟稿。";
            if(!strcmp(code,"skill_draft_changed")||!strcmp(code,"skill_draft_source_unavailable"))
                status="草稿或来源已变化，请重新打开草稿。";
            if(!strcmp(code,"skill_draft_model_changed"))status="模型配置已变化，请重新打开编辑器。";
            if(!strcmp(code,"skill_draft_proposal_budget_exceeded")||!strcmp(code,"skill_draft_proposal_text_unavailable"))
                status="所选回合的纯文本不可用或超出模型预算。";
            gtk_label_set_text(GTK_LABEL(editor->status),status);
        }
    }
    json_object_put(reply);
}
static void skill_proposal_confirm(GtkDialog *dialog,gint response,SkillDraftEditor *editor){
    LinuxClient *client=editor->client;
    if(response==GTK_RESPONSE_ACCEPT&&!editor->suggestion&&!client->busy&&!client->closing&&
       !client->pending_identity&&!g_strcmp0(editor->identity,client->data_dir)){
        SkillDraftProposal *job=g_new0(SkillDraftProposal,1);
        job->model=g_strdup(g_object_get_data(G_OBJECT(dialog),"skill-proposal-model"));
        char *config=copilot_model_config_for_id(client,job->model,&job->credential);
        if(config){
            g_mutex_lock(&client->lock);
            job->store=dc_open_agent_worker(client->store);
            g_mutex_unlock(&client->lock);
            g_free(config);
        }
        if(job->store){
            job->id=g_strdup(str(editor->draft,"id"));
            job->draft_revision=json_object_get_int64(get(editor->draft,"revision"));
            job->config_revision=json_object_get_int64(get(editor->configuration,"revision"));
            editor->suggestion=g_cancellable_new();
            skill_proposal_controls(editor,FALSE);
            gtk_label_set_text(GTK_LABEL(editor->status),"模型正在拟稿…");
            GTask *task=g_task_new(editor->dialog,editor->suggestion,skill_proposal_done,editor);
            g_task_set_task_data(task,job,skill_proposal_release);
            g_task_run_in_thread(task,skill_proposal_work);
            g_object_unref(task);
        }else{
            skill_proposal_release(job);
            gtk_label_set_text(GTK_LABEL(editor->status),"当前模型或凭据不可用。");
        }
    }
    gtk_widget_destroy(GTK_WIDGET(dialog));
}
static void skill_proposal_review(GtkButton *button,SkillDraftEditor *editor){
    (void)button;
    const char *id=gtk_combo_box_get_active_id(GTK_COMBO_BOX(editor->models));
    if(!id||editor->suggestion)return;
    Json *models=get(editor->configuration,"models"),*profile=NULL;
    for(size_t i=0;i<json_object_array_length(models);i++){
        Json *item=json_object_array_get_idx(models,i);
        if(!strcmp(id,str(item,"id"))){profile=item;break;}
    }
    if(!profile)return;
    GtkWidget *dialog=gtk_dialog_new_with_buttons("发送所选回合的文字？",GTK_WINDOW(editor->dialog),
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"取消",GTK_RESPONSE_CANCEL,
        "发送并拟稿",GTK_RESPONSE_ACCEPT,NULL);
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(area),16);
    gchar *message=g_strdup_printf("将原提问和最终回复发送给 %s（%s）。拟稿会替换编辑器内的文字，保存前可以修改。",
                                  str(profile,"name"),str(profile,"endpoint"));
    GtkWidget *label=ui_label(message);
    gtk_label_set_line_wrap(GTK_LABEL(label),TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(label),60);
    gtk_box_pack_start(GTK_BOX(area),label,TRUE,TRUE,0);
    g_free(message);
    g_object_set_data_full(G_OBJECT(dialog),"skill-proposal-model",g_strdup(id),g_free);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);
    g_signal_connect(dialog,"response",G_CALLBACK(skill_proposal_confirm),editor);
    gtk_widget_show_all(dialog);
}
static void skill_proposal_stop(GtkWidget *widget,SkillDraftEditor *editor){
    (void)widget;
    if(editor->suggestion)g_cancellable_cancel(editor->suggestion);
}
static void skill_proposal_selection(GtkComboBox *picker,SkillDraftEditor *editor){
    gtk_widget_set_sensitive(editor->suggest,!editor->suggestion&&gtk_combo_box_get_active_id(picker));
}
static void skill_proposal_row(GtkWidget *form,SkillDraftEditor *editor){
    editor->configuration=ui_call(editor->client,UI_READ,request("config.list"));
    Json *models=get(editor->configuration,"models");
    if(!json_object_is_type(models,json_type_array)||!json_object_array_length(models))return;
    GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    editor->models=gtk_combo_box_text_new();
    atk_object_set_name(gtk_widget_get_accessible(editor->models),"拟稿模型");
    for(size_t i=0;i<json_object_array_length(models);i++){
        Json *model=json_object_array_get_idx(models,i);
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(editor->models),str(model,"id"),str(model,"name"));
    }
    gtk_box_pack_start(GTK_BOX(row),ui_label("拟稿模型"),FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(row),editor->models,TRUE,TRUE,0);
    editor->suggest=ui_button(row,"生成拟稿…",G_CALLBACK(skill_proposal_review),editor);
    editor->stop=ui_button(row,"取消拟稿",G_CALLBACK(skill_proposal_stop),editor);
    gtk_widget_set_sensitive(editor->suggest,FALSE);
    gtk_widget_set_sensitive(editor->stop,FALSE);
    g_signal_connect(editor->models,"changed",G_CALLBACK(skill_proposal_selection),editor);
    if(json_object_array_length(models)==1)gtk_combo_box_set_active(GTK_COMBO_BOX(editor->models),0);
    gtk_box_pack_start(GTK_BOX(form),row,FALSE,FALSE,0);
}

static gboolean skill_share_current(SkillDraftEditor *editor){
    LinuxClient *client=editor->client;
    return !client->closing&&!client->busy&&!client->pending_identity&&
        !g_strcmp0(editor->identity,client->data_dir)&&gtk_widget_get_visible(editor->dialog);
}

static Json *skill_share_call(SkillDraftEditor *editor,const char *op,Json *content,const char *digest){
    Json *r=request(op);
    put(r,"id",str(editor->draft,"id"));
    json_object_object_add(r,"revision",json_object_get(get(editor->draft,"revision")));
    json_object_object_add(r,"content",json_object_get(content));
    if(digest)put(r,"reviewDigest",digest);
    return ui_call(editor->client,UI_WORKSPACE,r);
}

static void skill_draft_share(SkillDraftEditor *editor){
    if(!skill_share_current(editor)||!flag(editor->draft,"approved"))return;
    GtkWindow *owner=GTK_WINDOW(editor->dialog);
    GtkWidget *dialog=gtk_dialog_new_with_buttons("分享 Skill 副本",owner,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
        "取消",GTK_RESPONSE_CANCEL,"预览分享内容",GTK_RESPONSE_ACCEPT,NULL);
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog)),*form=gtk_box_new(GTK_ORIENTATION_VERTICAL,7);
    gtk_window_set_default_size(GTK_WINDOW(dialog),560,420);
    set_margins(form,18);
    gtk_box_pack_start(GTK_BOX(area),form,TRUE,TRUE,0);
    gtk_box_pack_start(GTK_BOX(form),ui_label("请填写可分享的内容，并检查是否含有个人或项目资料。"),FALSE,FALSE,0);
    const char *const labels[]={"公开名称","公开适用条件","公开执行步骤（每行一项）","公开验证方式（每行一项）"};
    GtkWidget *fields[G_N_ELEMENTS(labels)];
    for(size_t i=0;i<G_N_ELEMENTS(fields);i++)fields[i]=skill_draft_field(form,labels[i],NULL,i);
    GtkWidget *status=ui_label("");
    gtk_box_pack_start(GTK_BOX(form),status,FALSE,FALSE,0);
    gtk_widget_show_all(dialog);
    while(gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_ACCEPT&&skill_share_current(editor)){
        Json *content=json_object_new_object();
        for(size_t i=0;i<G_N_ELEMENTS(fields);i++)
            json_object_object_add(content,skill_draft_fields[i],skill_draft_field_value(fields[i]));
        Json *review=skill_share_call(editor,"skills.drafts.sharePreview",content,NULL);
        json_object_put(content);
        if(!review){
            gtk_label_set_text(GTK_LABEL(status),"请检查必填内容及来源回合是否仍可读取。");
            continue;
        }
        Json *package=get(review,"package");
        if(copilot_skill_share_review(GTK_WINDOW(dialog),package,"审核分享内容",
                "确认这些内容可以交给其他人。","确认并保存文件…")&&skill_share_current(editor)){
            GtkWidget *chooser=gtk_file_chooser_dialog_new("保存分享副本",GTK_WINDOW(dialog),
                GTK_FILE_CHOOSER_ACTION_SAVE,"取消",GTK_RESPONSE_CANCEL,"保存",GTK_RESPONSE_ACCEPT,NULL);
            gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(chooser),TRUE);
            gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(chooser),TRUE);
            gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser),"dunlin-shared-skill.json");
            gchar *path=gtk_dialog_run(GTK_DIALOG(chooser))==GTK_RESPONSE_ACCEPT?
                gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser)):NULL;
            gtk_widget_destroy(chooser);
            if(path&&skill_share_current(editor)){
                Json *exported=skill_share_call(editor,"skills.drafts.shareExport",get(package,"content"),str(review,"reviewDigest"));
                gboolean saved=exported&&g_file_set_contents(path,json_object_to_json_string_ext(exported,JSON_C_TO_STRING_PLAIN),-1,NULL);
                json_object_put(exported);
                if(saved){
                    copilot_status(editor->client,"已保存 Skill 分享副本。");
                    g_free(path);
                    json_object_put(review);
                    break;
                }
                gtk_label_set_text(GTK_LABEL(status),"无法保存副本。请检查来源和目标目录。");
            }
            g_free(path);
        }
        json_object_put(review);
        if(!skill_share_current(editor))break;
    }
    gtk_widget_destroy(dialog);
}

static gboolean skill_draft_share_idle(gpointer raw){
    GtkWidget *dialog=raw;
    SkillDraftEditor *editor=g_object_get_data(G_OBJECT(dialog),"skill-draft-editor");
    if(editor)skill_draft_share(editor);
    return G_SOURCE_REMOVE;
}

static void skill_draft_response(GtkDialog *dialog,gint action,SkillDraftEditor *editor){
    LinuxClient *client=editor->client;
    if(action==GTK_RESPONSE_YES){
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE,skill_draft_share_idle,g_object_ref(dialog),g_object_unref);
        return;
    }
    if((action!=GTK_RESPONSE_APPLY&&action!=GTK_RESPONSE_ACCEPT)||
       client->closing||client->pending_identity||g_strcmp0(editor->identity,client->data_dir)){
        gtk_widget_destroy(GTK_WIDGET(dialog));
        return;
    }
    if(client->busy||editor->suggestion)return;
    Json *updated=skill_draft_write(client,"skills.drafts.update",editor->draft,editor->fields);
    if(!updated){
        gtk_label_set_text(GTK_LABEL(editor->status),"保存失败。请检查内容，或重新打开草稿。");
        return;
    }
    json_object_put(editor->draft);
    editor->draft=updated;
    if(action==GTK_RESPONSE_APPLY){
        gtk_label_set_text(GTK_LABEL(editor->status),"草稿已保存。");
        return;
    }
    Json *installed=skill_draft_write(client,"skills.drafts.approve",editor->draft,NULL);
    if(!installed){
        gtk_label_set_text(GTK_LABEL(editor->status),"请检查必填内容及来源回合是否仍可读取。");
        return;
    }
    json_object_put(installed);
    copilot_status(client,"已保存为 Skill，可在 Skills 中选择启用范围。");
    gtk_widget_destroy(GTK_WIDGET(dialog));
}

GtkWidget *copilot_skill_draft_edit(LinuxClient *client,GtkWindow *owner,Json *source){
    if(!source||client->busy||client->closing||client->pending_identity)return NULL;
    SkillDraftEditor *editor=g_new0(SkillDraftEditor,1);
    editor->client=client;
    editor->draft=json_object_get(source);
    editor->identity=g_strdup(client->data_dir);
    GtkWidget *dialog=gtk_dialog_new_with_buttons("Skill 草稿",owner,
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"关闭",GTK_RESPONSE_CLOSE,NULL);
    editor->dialog=dialog;
    gtk_widget_set_name(dialog,"chat.skill-draft");
    gtk_window_set_default_size(GTK_WINDOW(dialog),580,500);
    GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*form=gtk_box_new(GTK_ORIENTATION_VERTICAL,7);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),scroll,TRUE,TRUE,0);
    gtk_container_add(GTK_CONTAINER(scroll),form);
    set_margins(form,20);
    Json *locator=get(source,"source");
    char *range=g_strdup_printf("来源消息：%s–%s",str(locator,"start"),str(locator,"end"));
    gtk_box_pack_start(GTK_BOX(form),ui_label(range),FALSE,FALSE,0);
    g_free(range);
    if(!flag(source,"approved"))skill_proposal_row(form,editor);
    const char *const labels[]={"名称","适用条件","执行步骤（每行一项）","验证方式（每行一项）","私有脱敏备注（每行一项）"};
    for(size_t i=0;i<G_N_ELEMENTS(editor->fields);i++)
        editor->fields[i]=skill_draft_field(form,labels[i],source,i);
    editor->status=ui_label(flag(source,"approved")?"已保存为 Skill，可在 Skills 中选择启用范围。":"");
    gtk_box_pack_start(GTK_BOX(form),editor->status,FALSE,FALSE,0);
    if(!flag(source,"approved")){
        gtk_dialog_add_button(GTK_DIALOG(dialog),"保存草稿",GTK_RESPONSE_APPLY);
        gtk_dialog_add_button(GTK_DIALOG(dialog),"审核并保存为 Skill",GTK_RESPONSE_ACCEPT);
    }else{
        gtk_dialog_add_button(GTK_DIALOG(dialog),"分享副本…",GTK_RESPONSE_YES);
    }
    g_object_set_data_full(G_OBJECT(dialog),"skill-draft-editor",editor,skill_draft_release);
    g_signal_connect(dialog,"response",G_CALLBACK(skill_draft_response),editor);
    g_signal_connect(dialog,"destroy",G_CALLBACK(skill_proposal_stop),editor);
    gtk_widget_show_all(dialog);
    return dialog;
}

static void edit_skill_draft(GtkWidget *item,ChatUI *ui){
    LinuxClient *client=ui->client;
    Json *source=g_object_get_data(G_OBJECT(item),"message");
    const char *directory=g_object_get_data(G_OBJECT(item),"directory");
    const char *chat=g_object_get_data(G_OBJECT(item),"chat");
    gboolean suggested=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item),"skill-suggestion"));
    if(client->busy||g_strcmp0(directory,client->data_dir)||g_strcmp0(chat,client->chat_id)||
       !*str(source,"sourceHash")||!get(source,"sequence"))return;
    if(suggested&&!copilot_pref_enabled(client,"suggest-skill-drafts"))return;
    Json *r=request(suggested?"skills.drafts.acceptSuggestion":"skills.drafts.create");
    put(r,"chat",chat);
    put(r,"sourceHash",str(source,"sourceHash"));
    if(suggested)put(r,"turnHash",str(source,"turnHash"));
    json_object_object_add(r,"sequence",json_object_get(get(source,"sequence")));
    Json *draft=ui_call(client,UI_WORKSPACE,r);
    if(suggested||copilot_pref_enabled(client,"suggest-skill-drafts"))render_messages(ui,-1);
    if(!draft){copilot_status(client,"请选择来源仍可读取的已完成回合的最终回复。");return;}
    copilot_skill_draft_edit(client,client->window,draft);
    json_object_put(draft);
}

static void render_skill_suggestion(ChatUI *ui,Json *latest){
    LinuxClient *client=ui->client;
    if(client->busy||strcmp(str(latest,"role"),"assistant")||
       !copilot_pref_enabled(client,"suggest-skill-drafts"))return;
    Json *r=request("skills.drafts.suggest");
    put(r,"chat",client->chat_id);
    Json *source=ui_call(client,UI_WORKSPACE,r);
    if(!source)return;
    if(!json_object_equal(get(source,"sequence"),get(latest,"sequence"))||
       strcmp(str(source,"sourceHash"),str(latest,"sourceHash"))){json_object_put(source);return;}
    GtkWidget *button=ui_button(ui->messages,"建议创建 Skill 草稿…",G_CALLBACK(edit_skill_draft),ui);
    gtk_widget_set_halign(button,GTK_ALIGN_START);
    gtk_widget_set_name(button,"chat.skillDraftSuggestion");
    g_object_set_data_full(G_OBJECT(button),"message",source,ui_json_release);
    g_object_set_data_full(G_OBJECT(button),"chat",g_strdup(client->chat_id),g_free);
    g_object_set_data_full(G_OBJECT(button),"directory",g_strdup(client->data_dir),g_free);
    g_object_set_data(G_OBJECT(button),"skill-suggestion",GINT_TO_POINTER(TRUE));
}

static void copy_message(GtkMenuItem *item,ChatUI *ui){(void)ui;Json *m=g_object_get_data(G_OBJECT(item),"message");gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),str(m,"content"),-1);}
static void message_popup(GtkWidget *label,GtkWidget *menu,ChatUI *ui){
 Json *message=g_object_get_data(G_OBJECT(label),"message");const char *chat=g_object_get_data(G_OBJECT(label),"chat"),*directory=g_object_get_data(G_OBJECT(label),"directory");if(!message)return;
 const char *const titles[]={"复制消息","保存为记忆候选…","创建 Skill 草稿…"};
 GCallback actions[]={G_CALLBACK(copy_message),G_CALLBACK(remember_message),G_CALLBACK(edit_skill_draft)};
 size_t count=!strcmp(str(message,"role"),"assistant")?G_N_ELEMENTS(titles):G_N_ELEMENTS(titles)-1;
 for(size_t i=0;i<count;i++){
  GtkWidget *item=gtk_menu_item_new_with_label(titles[i]);
  g_object_set_data_full(G_OBJECT(item),"message",json_object_get(message),ui_json_release);
  g_object_set_data_full(G_OBJECT(item),"chat",g_strdup(chat),g_free);
  g_object_set_data_full(G_OBJECT(item),"directory",g_strdup(directory),g_free);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu),item);
  if(i)gtk_widget_set_sensitive(item,!ui->client->busy&&*str(message,"sourceHash")&&get(message,"sequence"));
  g_signal_connect(item,"activate",actions[i],ui);
  gtk_widget_show(item);
 }
}
static gboolean message_surface_menu(GtkWidget *widget,GdkEventButton *event,ChatUI *ui){
 if(event&&(event->button!=3||event->type!=GDK_BUTTON_PRESS))return FALSE;
 GtkWidget *menu=gtk_menu_new();message_popup(widget,menu,ui);
 gtk_menu_attach_to_widget(GTK_MENU(menu),widget,NULL);
 g_signal_connect_swapped(menu,"selection-done",G_CALLBACK(gtk_widget_destroy),menu);
 if(event)gtk_menu_popup_at_pointer(GTK_MENU(menu),(GdkEvent*)event);
 else gtk_menu_popup_at_widget(GTK_MENU(menu),widget,GDK_GRAVITY_SOUTH_WEST,GDK_GRAVITY_NORTH_WEST,NULL);
 return TRUE;
}
static gboolean message_surface_key(GtkWidget *widget,ChatUI *ui){return message_surface_menu(widget,NULL,ui);}
static void message_context(GtkWidget *widget,ChatUI *ui,Json *message){
 if(!*str(message,"content"))return;
 if(GTK_IS_LABEL(widget)||GTK_IS_EVENT_BOX(widget)||GTK_IS_BUTTON(widget)){
  g_object_set_data_full(G_OBJECT(widget),"message",json_object_get(message),ui_json_release);g_object_set_data_full(G_OBJECT(widget),"chat",g_strdup(ui->client->chat_id),g_free);g_object_set_data_full(G_OBJECT(widget),"directory",g_strdup(ui->client->data_dir),g_free);
  if(GTK_IS_LABEL(widget))g_signal_connect(widget,"populate-popup",G_CALLBACK(message_popup),ui);
  else{gtk_widget_add_events(widget,GDK_BUTTON_PRESS_MASK);g_signal_connect(widget,"button-press-event",G_CALLBACK(message_surface_menu),ui);g_signal_connect(widget,"popup-menu",G_CALLBACK(message_surface_key),ui);}
 }
 if(GTK_IS_CONTAINER(widget)){GList *children=gtk_container_get_children(GTK_CONTAINER(widget));for(GList *p=children;p;p=p->next)message_context(p->data,ui,message);g_list_free(children);}
}
/* Consume only the shared desktop public projection, never provider-private data. */
static GtkWidget *reasoning_view(const char *text,const char *kind,gboolean unavailable){
 GtkWidget *view=gtk_expander_new(!strcmp(kind,"summary")?"公开推理摘要":"公开推理");gtk_widget_set_name(view,"chat.public-reasoning");
 GtkWidget *body=ui_label(unavailable?"服务商返回的公开推理格式无法显示。":text);gtk_label_set_selectable(GTK_LABEL(body),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(body),72);gtk_style_context_add_class(gtk_widget_get_style_context(body),"chat-body");
 gtk_widget_set_margin_start(view,16);gtk_widget_set_margin_end(view,16);gtk_container_add(GTK_CONTAINER(view),body);g_object_set_data(G_OBJECT(view),"public.body",body);return view;
}

static void add_bubble(ChatUI *ui, const char *role, const char *text, const char *model,
                       Json *attachment,Json *message) {
    if ((!*text && !attachment) || !strcmp(role, "system"))
        return;
    gboolean outgoing = !strcmp(role, "user");
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0), *frame = gtk_frame_new(NULL);
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_style_context_add_class(gtk_widget_get_style_context(frame),
                                outgoing ? "chat-outgoing" : "chat-incoming");
    gtk_widget_set_name(frame, outgoing ? "user-message" : "assistant-message");
    const char *who = outgoing ? "我" : !strcmp(role, "tool") ? "工具结果" : *model ? model : "助手";
    gboolean rich = !strcmp(role, "assistant");
    GtkWidget *by = ui_label(who), *body = rich ? copilot_rich_message_new(text) : ui_label(text);
    gtk_style_context_add_class(gtk_widget_get_style_context(by), "chat-metadata");
    gtk_style_context_add_class(gtk_widget_get_style_context(body), "chat-body");
    gtk_style_context_add_class(gtk_widget_get_style_context(by), "dim-label");
    if (!rich) {
        gtk_label_set_selectable(GTK_LABEL(body), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(body), 75);
    }
    set_margins(col, 12);
    gtk_box_pack_start(GTK_BOX(col), by, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(col), body, FALSE, FALSE, 0);
    Json *members=get(message,"attachments");
    if(json_object_is_type(members,json_type_array)) {
        for(size_t i=0;i<json_object_array_length(members);i++)
            attach_button(ui,col,json_object_array_get_idx(members,i));
    } else attach_button(ui,col,attachment);
    gtk_container_add(GTK_CONTAINER(frame), col);
    gtk_widget_set_no_show_all(by,TRUE);gtk_widget_hide(by);
    if (outgoing)
        gtk_box_pack_end(GTK_BOX(row), frame, FALSE, FALSE, 0);
    else {
        GtkWidget *reply=gtk_box_new(GTK_ORIENTATION_VERTICAL,12),*header=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,10),*avatar=ui_label("D"),*brand=ui_label("Dunlin Copilot"),*name=ui_label(*model?model:"");
        gtk_style_context_add_class(gtk_widget_get_style_context(avatar),"mac-avatar");gtk_style_context_add_class(gtk_widget_get_style_context(brand),"mac-section-heading");gtk_style_context_add_class(gtk_widget_get_style_context(name),"chat-metadata");
        gtk_box_pack_start(GTK_BOX(header),avatar,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(header),brand,FALSE,FALSE,0);gtk_box_pack_end(GTK_BOX(header),name,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(reply),header,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(reply),frame,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(row),reply,TRUE,TRUE,0);
    }
    GtkWidget *surface=gtk_event_box_new();gtk_widget_set_name(surface,"message-context-surface");gtk_event_box_set_visible_window(GTK_EVENT_BOX(surface),FALSE);gtk_widget_set_can_focus(surface,TRUE);gtk_container_add(GTK_CONTAINER(surface),row);
    if(message)message_context(surface,ui,message);
    gtk_box_pack_start(GTK_BOX(ui->messages), surface, FALSE, FALSE, 0);
}
/* Keep following new messages until the user scrolls back to an older one. */
static void track_scroll(GtkAdjustment *adjustment, ChatUI *ui) {
    double end = gtk_adjustment_get_upper(adjustment) - gtk_adjustment_get_page_size(adjustment);
    ui->follow_tail = end - gtk_adjustment_get_value(adjustment) < 24;
}
static void scroll_new_messages(GtkAdjustment *adjustment, ChatUI *ui) {
    if (ui->follow_tail)
        gtk_adjustment_set_value(adjustment, gtk_adjustment_get_upper(adjustment) -
                                                 gtk_adjustment_get_page_size(adjustment));
}
static void presentation_tool_detail(GtkButton *button,ChatUI *ui){
 GtkWidget *d=gtk_dialog_new_with_buttons("执行详情",ui->client->window,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"关闭",GTK_RESPONSE_CLOSE,NULL),*area=gtk_dialog_get_content_area(GTK_DIALOG(d));set_margins(area,20);gtk_window_set_default_size(GTK_WINDOW(d),620,240);
 GtkWidget *summary=ui_label(g_object_get_data(G_OBJECT(button),"presentation.summary"));gtk_label_set_selectable(GTK_LABEL(summary),TRUE);gtk_box_pack_start(GTK_BOX(area),summary,FALSE,FALSE,10);
 const char *raw=g_object_get_data(G_OBJECT(button),"presentation.result");
 int64_t *search_id=g_object_get_data(G_OBJECT(button),"presentation.search_id");
 Json *detail=NULL;
 if(search_id){
  Json *query=request("tools.detail");
  put(query,"chat",g_object_get_data(G_OBJECT(button),"presentation.chat"));
  json_object_object_add(query,"id",json_object_new_int64(*search_id));
  detail=ui_call(ui->client,UI_READ,query);
  if(*str(detail,"result"))raw=str(detail,"result");
  Json *sources=get(get(detail,"webSearch"),"sources");
  if(json_object_is_type(sources,json_type_array)&&json_object_array_length(sources)){
   GString *body=g_string_new(NULL);
   for(size_t i=0;i<json_object_array_length(sources);i++){
    Json *source=json_object_array_get_idx(sources,i);
    if(i)g_string_append(body,"\n\n");
    if(*str(source,"title"))g_string_append_printf(body,"%s\n",str(source,"title"));
    g_string_append_printf(body,"%s\n",str(source,"url"));
    if(*str(source,"publishedAt"))g_string_append_printf(body,"%s\n",str(source,"publishedAt"));
    g_string_append(body,str(source,"snippet"));
   }
   GtkWidget *results=gtk_text_view_new();
   gtk_text_view_set_editable(GTK_TEXT_VIEW(results),FALSE);
   gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(results),FALSE);
   gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(results),GTK_WRAP_WORD_CHAR);
   gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(results)),body->str,-1);
   g_string_free(body,TRUE);
   GtkWidget *results_scroll=scroll(results);
   gtk_widget_set_size_request(results_scroll,560,200);
   gtk_box_pack_start(GTK_BOX(area),results_scroll,TRUE,TRUE,8);
  }
 }
 GtkWidget *advanced=gtk_expander_new("原始结果（诊断）"),*text=gtk_text_view_new();gtk_text_view_set_editable(GTK_TEXT_VIEW(text),FALSE);gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text),GTK_WRAP_WORD_CHAR);gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)),raw,-1);GtkWidget *scrolled=scroll(text);gtk_widget_set_size_request(scrolled,560,240);gtk_container_add(GTK_CONTAINER(advanced),scrolled);gtk_box_pack_start(GTK_BOX(area),advanced,TRUE,TRUE,8);json_object_put(detail);gtk_widget_show_all(d);gtk_dialog_run(GTK_DIALOG(d));gtk_widget_destroy(d);
}
static Json *presentation_result_record(Json *rows,int64_t sequence){
 for(size_t i=0;i<(json_object_is_type(rows,json_type_array)?json_object_array_length(rows):0);i++){
  Json *row=json_object_array_get_idx(rows,i);
  if(get(row,"resultSequence")&&json_object_get_int64(get(row,"resultSequence"))==sequence)return row;
 }
 return NULL;
}
static void presentation_tool_card(ChatUI *ui,Json *message,Json *records){
 Json *key=get(message,"sequence"),*located=NULL;
 int64_t sequence=json_object_get_int64(key);
 Json *record=presentation_result_record(records,sequence);
 if(!record&&json_object_is_type(key,json_type_int)&&sequence>=0){
  Json *query=request("tools.locate");
  put(query,"chat",ui->client->chat_id);
  json_object_object_add(query,"sequence",json_object_new_int64(sequence));
  located=ui_call(ui->client,UI_READ,query);
  record=presentation_result_record(get(located,"items"),sequence);
 }
 const char *name=record?str(record,"name"):"工具结果",*stage=record?str(record,"stage"):"",*status=!strcmp(stage,"denied")?"授权已拒绝":!strcmp(stage,"committed")?(!strcmp(str(record,"outcome"),"completed")?"已完成":!strcmp(str(record,"outcome"),"execution_failed")?"命令执行失败":"执行失败"):!strcmp(stage,"awaiting")?"等待审批":!strcmp(stage,"unknown")?"结果未知":!strcmp(stage,"not_executed")?"未执行":"查看结果";
 char *action_text=record&&*str(record,"actionSummary")?strdup(str(record,"actionSummary")):dc_agent_action_summary(name,record?str(record,"arguments"):"{}",str(message,"content"),record?(!strcmp(stage,"unknown")||!strcmp(stage,"not_executed")?stage:*str(record,"outcome")?str(record,"outcome"):stage):"unknown");
 Json *fetch=get(record,"webFetch"),*search=get(record,"webSearch");
 int http_status=json_object_get_int(get(fetch,"statusCode"));
 gchar *web_status=fetch?g_strdup_printf("HTTP %d%s",http_status,flag(fetch,"truncated")?" · 正文已截断":""):
     search?g_strdup_printf("%d 条来源%s",json_object_get_int(get(search,"count")),flag(search,"truncated")?" · 结果已截断":""):NULL;
 gchar *web_detail=fetch?g_strdup_printf("%s\n%s",web_status,str(fetch,"url")):NULL;
 if(web_status)status=web_status;
 const char *heading_text=search?"网页搜索":fetch?"网页抓取":"执行记录";
 const char *summary=search?(*str(search,"firstSource")?str(search,"firstSource"):"无搜索结果"):fetch?str(fetch,"url"):action_text?action_text:"工具结果已保存，可展开查看详情";
 gchar *short_text=g_utf8_substring(summary,0,MIN((glong)180,g_utf8_strlen(summary,-1)));
 gchar *caption=(search||fetch)?g_strdup_printf("%s · %s · %s",heading_text,short_text,status):g_strdup_printf("%s    ·    %s",short_text,status);
 GtkWidget *button=ui_button(ui->messages,caption,G_CALLBACK(presentation_tool_detail),ui);atk_object_set_name(gtk_widget_get_accessible(button),caption);gtk_container_remove(GTK_CONTAINER(button),gtk_bin_get_child(GTK_BIN(button)));
 GtkWidget *card=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,14),*description=gtk_box_new(GTK_ORIENTATION_VERTICAL,4),*heading=ui_label(heading_text),*preview=ui_label(short_text),*state=ui_label(status);
 gtk_style_context_add_class(gtk_widget_get_style_context(heading),"mac-section-heading");
 gtk_style_context_add_class(gtk_widget_get_style_context(preview),"dim-label");
 gtk_label_set_ellipsize(GTK_LABEL(preview),PANGO_ELLIPSIZE_END);
 gtk_label_set_max_width_chars(GTK_LABEL(preview),70);
 atk_object_set_name(gtk_widget_get_accessible(preview),"工具执行摘要");
 gtk_box_pack_start(GTK_BOX(description),heading,FALSE,FALSE,0);
 gtk_box_pack_start(GTK_BOX(description),preview,FALSE,FALSE,0);
 const char *icon=search?"system-search-symbolic":fetch?"web-browser-symbolic":!strcmp(name,"shell")||!strcmp(name,"exec")?"utilities-terminal-symbolic":"text-x-generic-symbolic";
 gtk_box_pack_start(GTK_BOX(card),gtk_image_new_from_icon_name(icon,GTK_ICON_SIZE_MENU),FALSE,FALSE,0);
 gtk_box_pack_start(GTK_BOX(card),description,TRUE,TRUE,0);
 const char *style=search?"status-completed":fetch?(http_status<400?"status-completed":"status-unknown"):
     !strcmp(status,"已完成")?"status-completed":!strcmp(status,"授权已拒绝")?"status-denied":"status-unknown";
 gtk_style_context_add_class(gtk_widget_get_style_context(state),style);
 gtk_box_pack_start(GTK_BOX(card),state,FALSE,FALSE,0);
 gtk_box_pack_start(GTK_BOX(card),ui_label("↗"),FALSE,FALSE,0);
 gtk_container_add(GTK_CONTAINER(button),card);
 gtk_style_context_add_class(gtk_widget_get_style_context(button),"mac-tool-card");
 g_object_set_data_full(G_OBJECT(button),"presentation.summary",g_strdup(search?status:web_detail?web_detail:summary),g_free);
 if(search){
  int64_t *search_id=g_new(int64_t,1);
  *search_id=json_object_get_int64(get(record,"id"));
  g_object_set_data_full(G_OBJECT(button),"presentation.search_id",search_id,g_free);
  g_object_set_data_full(G_OBJECT(button),"presentation.chat",g_strdup(str(record,"chat")),g_free);
 }
 g_object_set_data_full(G_OBJECT(button),"presentation.title",g_strdup(name),g_free);
 g_object_set_data_full(G_OBJECT(button),"presentation.result",g_strdup(str(message,"content")),g_free);
 message_context(button,ui,message);
 dc_free(action_text);
 g_free(web_status);g_free(web_detail);g_free(caption);g_free(short_text);
 json_object_put(located);
}
static void show_todo_history(GtkButton *button,ChatUI *ui){
    ui_task_progress_history(ui->client,GTK_WIDGET(button),ui->client->chat_id,FALSE);
}
/* Read-only shared projection; progress never authorizes or substitutes for tools. */
static void render_progress(ChatUI *ui,int64_t through){
    gtk_widget_hide(ui->progress);
    if(!ui->client->chat_id)return;
    Json *r=request("chat.progress");put(r,"chat",ui->client->chat_id);
    if(through>=0)json_object_object_add(r,"through",json_object_new_int64(through));
    Json *reply=take_json(dc_read_view(ui->client->data_dir,json_object_to_json_string(r)));json_object_put(r);
    Json *data=get(reply,"data"),*rows=get(data,"todos");
    if(flag(reply,"ok")&&json_object_is_type(rows,json_type_array)&&
        (json_object_array_length(rows)||flag(data,"hasHistory"))){
        ui_clear(ui->progress_rows);Json *counts=get(data,"counts");
        gboolean active=flag(data,"active")&&ui->client->busy;
        const char *state=str(data,"runStatus");
        gboolean stopped=*state&&strcmp(state,"running")&&strcmp(state,"completed");
        char *title=g_strdup_printf("任务进度 · %d/%zu%s",json_object_get_int(get(counts,"completed")),json_object_array_length(rows),stopped?" · 已停止，未完成项保留":"");
        gtk_expander_set_label(GTK_EXPANDER(ui->progress),title);g_free(title);
        for(size_t i=0;i<json_object_array_length(rows);i++){
            Json *row=json_object_array_get_idx(rows,i);const char *status=str(row,"status");
            const char *symbol=!strcmp(status,"completed")?"✓":!strcmp(status,"in_progress")?"◉":"○";
            const char *label=!strcmp(status,"completed")?"已完成":!strcmp(status,"in_progress")?(active?"进行中":"未完成"):"待执行";
            char *text=g_strdup_printf("%s  %s · %s",symbol,str(row,"content"),label);GtkWidget *line=ui_label(text);g_free(text);gtk_label_set_line_wrap(GTK_LABEL(line),TRUE);gtk_box_pack_start(GTK_BOX(ui->progress_rows),line,FALSE,FALSE,0);
        }
        if(flag(data,"hasHistory")){
            GtkWidget *history=ui_button(ui->progress_rows,"进度历史…",G_CALLBACK(show_todo_history),ui);
            gtk_widget_set_name(history,"chat.taskProgress.history");
        }
        gtk_widget_show_all(ui->progress_rows);gtk_widget_show(ui->progress);
    }
    json_object_put(reply);
}
static void continue_observed_task(GtkButton *button,ChatUI *ui){
 (void)button;if(ui->client->busy||ui->reload_needed)return;char *draft=buffer_text(ui->entry);
 if(draft&&*draft){g_free(draft);copilot_status(ui->client,"草稿中已有内容，请先保存或发送，现有内容未改动。");return;}g_free(draft);
 set_input(ui,"请依据前面已经实际完成的工具结果，继续尚未完成的部分。不要重做已经完成的操作。如果当前工具缺少必要的宿主授权能力，请明确说明阻碍和可行下一步，不要绕过限制或声称已经完成。");
 draft_changed(NULL,ui);
 gtk_widget_grab_focus(ui->entry);
}
static void turn_feedback_card(ChatUI *ui,Json *row){
 GtkWidget *frame=gtk_frame_new(NULL),*box=gtk_box_new(GTK_ORIENTATION_VERTICAL,10);gtk_widget_set_name(frame,"system-turn-outcome");set_margins(box,16);gtk_container_add(GTK_CONTAINER(frame),box);
 gtk_style_context_add_class(gtk_widget_get_style_context(frame),"chat-incoming");
 GtkWidget *heading=ui_label("本轮结果 · 系统记录"),*body=ui_label(str(row,"text"));gtk_label_set_line_wrap(GTK_LABEL(body),TRUE);gtk_label_set_selectable(GTK_LABEL(body),TRUE);atk_object_set_name(gtk_widget_get_accessible(body),"本轮执行结果说明");
 gtk_style_context_add_class(gtk_widget_get_style_context(heading),"mac-section-heading");gtk_box_pack_start(GTK_BOX(box),heading,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(box),body,FALSE,FALSE,0);
 if(flag(row,"canContinue")&&!ui->client->busy){GtkWidget *next=ui_button(box,"继续未完成部分…",G_CALLBACK(continue_observed_task),ui);gtk_widget_set_tooltip_text(next,"填入继续请求，确认后发送；保留已保存的执行结果。");}
 GtkWidget *detail=ui_button(box,"查看技术详情",G_CALLBACK(presentation_tool_detail),ui);g_object_set_data_full(G_OBJECT(detail),"presentation.title",g_strdup("本轮诊断"),g_free);g_object_set_data_full(G_OBJECT(detail),"presentation.summary",g_strdup(str(row,"text")),g_free);g_object_set_data_full(G_OBJECT(detail),"presentation.result",g_strdup(str(row,"detail")),g_free);
 gtk_box_pack_start(GTK_BOX(ui->messages),frame,FALSE,FALSE,0);
}
static gboolean render_messages(ChatUI *ui, int64_t through) {
    render_progress(ui,through);
    Json *r = request("chat.messages");
    put(r, "chat", ui->client->chat_id);
    if (through >= 0)
        json_object_object_add(r, "through", json_object_new_int64(through));
    Json *reply = take_json(dc_read_view(ui->client->data_dir, json_object_to_json_string(r)));
    json_object_put(r);
    Json *a=get(reply,"data");
    if (!flag(reply, "ok")||!json_object_is_type(a,json_type_array)) {
        json_object_put(reply);
        return through<0?reload_error(ui,"无法读取对话消息。请重新加载，已提交的请求不会重发。"):FALSE;
    }
    Json *outcome_query=request("chat.outcomes");put(outcome_query,"chat",ui->client->chat_id);if(through>=0)json_object_object_add(outcome_query,"through",json_object_new_int64(through));Json *outcomes=take_json(dc_read_view(ui->client->data_dir,json_object_to_json_string(outcome_query)));json_object_put(outcome_query);Json *outcome_rows=get(outcomes,"data");
    if(!flag(outcomes,"ok")||!json_object_is_type(outcome_rows,json_type_array)){
        json_object_put(outcomes);json_object_put(reply);
        return through<0?reload_error(ui,"无法读取本轮结果。请重新加载对话。"):FALSE;
    }
    /* 同一聊天只有在消息和执行结果均可用时才替换旧画面。 */
    Json *tool_query=request("tools.list");put(tool_query,"chat",ui->client->chat_id);Json *tool_rows=ui_call(ui->client,UI_READ,tool_query);
    ui_clear(ui->messages);
    size_t next_outcome=0,outcome_count=json_object_array_length(outcome_rows);
    for (size_t i = 0; i < (size_t)json_object_array_length(a); i++) {
        Json *m = json_object_array_get_idx(a, i);
        int64_t sequence=json_object_get_int64(get(m,"sequence"));
        while(next_outcome<outcome_count&&json_object_get_int64(get(json_object_array_get_idx(outcome_rows,next_outcome),"through"))<sequence)turn_feedback_card(ui,json_object_array_get_idx(outcome_rows,next_outcome++));
        if(!strcmp(str(m,"role"),"assistant")&&ui->show_reasoning&&(*str(m,"reasoning")||flag(m,"reasoningUnavailable")))gtk_box_pack_start(GTK_BOX(ui->messages),reasoning_view(str(m,"reasoning"),str(m,"reasoningKind"),flag(m,"reasoningUnavailable")),FALSE,FALSE,0);
        if(!strcmp(str(m,"role"),"tool")&&!get(m,"attachment"))presentation_tool_card(ui,m,get(tool_rows,"items"));
        else add_bubble(ui, str(m, "role"), str(m, "content"), str(m, "modelName"), get(m, "attachment"),m);
        while(next_outcome<outcome_count&&json_object_get_int64(get(json_object_array_get_idx(outcome_rows,next_outcome),"through"))==sequence)turn_feedback_card(ui,json_object_array_get_idx(outcome_rows,next_outcome++));
    }
    /* A final assistant tool-call proposal may be absent from the public message
     * DTO. Its terminal outcome still belongs after the committed prefix. */
    while(next_outcome<outcome_count)turn_feedback_card(ui,json_object_array_get_idx(outcome_rows,next_outcome++));
    if(through<0&&json_object_array_length(a))
        render_skill_suggestion(ui,json_object_array_get_idx(a,json_object_array_length(a)-1));
    if (!json_object_array_length(a)&&!outcome_count)
        gtk_box_pack_start(GTK_BOX(ui->messages), ui_label("今天想一起做什么？"), FALSE, FALSE, 0);
    gtk_widget_show_all(ui->messages);
    json_object_put(outcomes);json_object_put(tool_rows);json_object_put(reply);
    return TRUE;
}
static gboolean select_chat(ChatUI *ui, const char *id) {
    if (ui->client->busy)
        return FALSE;
    Json *row = lookup(ui->chats, id);
    if (!row||!save_input(ui))
        return FALSE;
    ui->follow_tail = TRUE;
    replace(&ui->client->chat_id, id);
    replace(&ui->client->project_id, str(row, "project"));
    replace(&ui->file_dir, "");
    replace(&ui->client->model_id, str(row, "model"));
    copilot_show(ui->client, "chat");
    return render_chat(ui)&&!g_strcmp0(ui->client->chat_id,str(row,"id"));
}
gboolean copilot_chat_open(LinuxClient *client,const char *id) {
    if(!client->window||!id||!*id||client->closing||client->pending_identity||
       client->transition||client->busy||client->native_dispatching)return FALSE;
    ChatUI *ui=g_object_get_data(G_OBJECT(client->window),state_key);
    /* 插件请求刚刷新过宿主。刷新失败时不能用上一次的列表继续，也不能替用户重试草稿。 */
    if(!ui||!ui->chat||ui->reload_needed||g_strcmp0(ui->reference_domain,client->data_dir))return FALSE;
    if(!select_chat(ui,id))return FALSE;
    render_project(ui);
    return TRUE;
}
static void row_pressed(GtkTreeSelection *sel, ChatUI *ui) {
    GtkTreeModel *model;
    GtkTreeIter iter;
    gint kind;
    gchar *id = NULL;
    if (ui->syncing || ui->client->busy || !gtk_tree_selection_get_selected(sel, &model, &iter))
        return;
    gtk_tree_model_get(model, &iter, KIND, &kind, ID, &id, -1);
    if (kind == CHAT) {
        if(!select_chat(ui,id)&&g_strcmp0(id,ui->client->chat_id))
            gtk_tree_selection_unselect_all(sel);
    }
    else if (kind == PROJECT) {
        replace(&ui->client->project_id, id);
        replace(&ui->file_dir, "");
        copilot_show(ui->client, "projects");
        render_project(ui);
    }
    g_free(id);
}
static void archive_selected(GtkTreeSelection *selection,ChatUI *ui){row_pressed(selection,ui);gtk_popover_popdown(GTK_POPOVER(ui->archive_popover));}
static void expanded(GtkTreeView *tree, GtkTreeIter *iter, GtkTreePath *path, ChatUI *ui) {
    if (ui->syncing || ui->client->busy)
        return;
    gint kind;
    gchar *id = NULL;
    gtk_tree_model_get(GTK_TREE_MODEL(ui->rows), iter, KIND, &kind, ID, &id, -1);
    if (kind == PROJECT) {
        Json *r = request("projects.expanded");
        put(r, "id", id);
        json_object_object_add(r, "value", json_object_new_boolean(gtk_tree_view_row_expanded(tree, path)));
        json_object_put(call(ui, r, NULL));
    }
    g_free(id);
}
static GtkTreeIter tree_row(ChatUI *ui, GtkTreeIter *parent, int kind, const char *id, const char *title) {
    GtkTreeIter row;
    gtk_tree_store_append(ui->rows, &row, parent);
    gtk_tree_store_set(ui->rows, &row, KIND, kind, ID, id, TITLE, title, -1);
    return row;
}
static void tree_chats(ChatUI *ui, GtkTreeIter *parent, const char *project, gboolean archived) {
    for (size_t i = 0; i < (size_t)json_object_array_length(ui->chats); i++) {
        Json *c = json_object_array_get_idx(ui->chats, i);
        if (flag(c, "archived") != archived || (!archived && strcmp(str(c, "project"), project)))
            continue;
        char *name = g_strdup_printf("%s%s%s", flag(c, "pinned") ? "★ " : "", str(c, "title"),
                                     flag(c, "active") ? " · 等待恢复" : "");
        tree_row(ui, parent, CHAT, str(c, "id"), name);
        g_free(name);
    }
}
static void expand_row(ChatUI *ui, GtkTreeIter *row) {
    GtkTreePath *p = gtk_tree_model_get_path(GTK_TREE_MODEL(ui->rows), row);
    gtk_tree_view_expand_row(GTK_TREE_VIEW(ui->tree), p, FALSE);
    gtk_tree_path_free(p);
}
static void show_plan_history(ChatUI *ui,GtkWindow *parent,const char *chat)
{
    GtkWidget *dialog=gtk_dialog_new_with_buttons("计划审核历史",parent,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
        "关闭",GTK_RESPONSE_CLOSE,"更早记录",GTK_RESPONSE_APPLY,NULL);
    gtk_window_set_default_size(GTK_WINDOW(dialog),550,420);
    GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL),*view=gtk_text_view_new();
    gtk_widget_set_name(view,"plan.draft.history");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view),FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view),GTK_WRAP_WORD_CHAR);
    gtk_container_add(GTK_CONTAINER(scroll),view);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),scroll,TRUE,TRUE,0);
    int64_t before=0;
    do{
        Json *r=request("plan.reviews");put(r,"chat",chat);
        if(before)json_object_object_add(r,"before",json_object_new_int64(before));
        Json *page=call(ui,r,NULL),*items=get(page,"items");
        GString *text=g_string_new(NULL);
        for(size_t i=0;json_object_is_type(items,json_type_array)&&i<json_object_array_length(items);i++){
            Json *row=json_object_array_get_idx(items,i);
            const char *state=str(row,"state");
            const char *label=!strcmp(state,"approved")?"已批准":!strcmp(state,"returned")?"已退回":
                !strcmp(state,"submitted")||!strcmp(state,"reviewing")?"待审核":
                !strcmp(state,"superseded")?"已被替代":!strcmp(state,"dismissed")?"已关闭":"已中断";
            g_string_append_printf(text,"#%" G_GINT64_FORMAT " · %s\n%s\n",
                (gint64)json_object_get_int64(get(row,"id")),label,str(row,"plan"));
            if(*str(row,"feedback"))g_string_append_printf(text,"%s\n",str(row,"feedback"));
            g_string_append_c(text,'\n');
        }
        if(!text->len)g_string_assign(text,page?"暂无审核记录。":"审核记录暂不可读。");
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),text->str,-1);
        g_string_free(text,TRUE);
        before=json_object_get_int64(get(page,"nextBefore"));
        json_object_put(page);
        gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),GTK_RESPONSE_APPLY,before>0);
        gtk_widget_show_all(dialog);
    }while(gtk_dialog_run(GTK_DIALOG(dialog))==GTK_RESPONSE_APPLY&&before>0&&!ui->client->closing);
    gtk_widget_destroy(dialog);
}

static void show_plan_draft(GtkButton *button,ChatUI *ui)
{
    (void)button;
    LinuxClient *c=ui->client;
    if(c->busy||!c->chat_id)return;
    char *chat=g_strdup(c->chat_id);
    GtkWidget *dialog=gtk_dialog_new_with_buttons("计划草稿",c->window,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
        "关闭",GTK_RESPONSE_CLOSE,"审核历史",10,"保存草稿",11,"提交审核",12,
        "批准计划",13,"退回修改",14,"关闭审核",15,NULL);
    gtk_widget_set_name(dialog,"plan.draft");
    gtk_window_set_default_size(GTK_WINDOW(dialog),650,470);
    GtkWidget *box=gtk_dialog_get_content_area(GTK_DIALOG(dialog)),*scroll=gtk_scrolled_window_new(NULL,NULL);
    GtkWidget *editor=gtk_text_view_new(),*feedback=gtk_entry_new(),*status=ui_label("");
    gtk_container_set_border_width(GTK_CONTAINER(box),12);
    gtk_widget_set_name(editor,"plan.draft.text");
    gtk_widget_set_name(feedback,"plan.draft.feedback");
    gtk_entry_set_placeholder_text(GTK_ENTRY(feedback),"退回反馈（可选）");
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(editor),GTK_WRAP_WORD_CHAR);
    gtk_container_add(GTK_CONTAINER(scroll),editor);
    gtk_box_pack_start(GTK_BOX(box),status,FALSE,FALSE,6);
    gtk_box_pack_start(GTK_BOX(box),scroll,TRUE,TRUE,6);
    gtk_box_pack_start(GTK_BOX(box),feedback,FALSE,FALSE,6);
    GtkTextBuffer *buffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor));
    Json *r=request("plan.draft.get");put(r,"chat",chat);
    Json *draft=call(ui,r,NULL);
    gtk_text_buffer_set_text(buffer,str(draft,"plan"),-1);
    while(draft&&!c->busy&&!c->closing&&!c->pending_identity&&!g_strcmp0(c->chat_id,chat)){
        Json *review=get(draft,"pendingReview"),*version=get(draft,"draftRevision");
        gtk_text_view_set_editable(GTK_TEXT_VIEW(editor),!review);
        for(int response=11;response<=15;response++)
            gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog),response,
                response==11?!review:response==12?!review&&json_object_get_int64(version)>0:review!=NULL);
        gtk_widget_show_all(dialog);
        gtk_widget_set_visible(feedback,review!=NULL);
        int answer=gtk_dialog_run(GTK_DIALOG(dialog));
        if(answer<0||c->busy||c->closing||c->pending_identity||g_strcmp0(c->chat_id,chat))break;
        if(answer==10){show_plan_history(ui,GTK_WINDOW(dialog),chat);continue;}
        GtkTextIter first,last;
        gtk_text_buffer_get_bounds(buffer,&first,&last);
        char *body=gtk_text_buffer_get_text(buffer,&first,&last,FALSE);
        if(answer==12&&strcmp(body,str(draft,"plan"))){
            gtk_label_set_text(GTK_LABEL(status),"先保存草稿，再提交审核。");
            g_free(body);continue;
        }
        r=request(answer==11?"plan.draft.save":answer==12?"plan.draft.submit":"plan.draft.decide");
        put(r,"chat",chat);
        json_object_object_add(r,"draftRevision",json_object_get(version));
        if(answer==11)put(r,"plan",body);
        else if(answer>=13){
            json_object_object_add(r,"review",json_object_get(get(review,"id")));
            put(r,"sha256",str(review,"sha256"));
            put(r,"decision",answer==13?"approved":answer==14?"returned":"dismissed");
            if(answer==14)put(r,"feedback",gtk_entry_get_text(GTK_ENTRY(feedback)));
        }
        g_free(body);
        Json *saved=call(ui,r,NULL);
        if(!saved){gtk_label_set_text(GTK_LABEL(status),"操作未完成。请检查计划模式、草稿版本和内容。");continue;}
        json_object_put(saved);json_object_put(draft);
        r=request("plan.draft.get");put(r,"chat",chat);draft=call(ui,r,NULL);
        gtk_entry_set_text(GTK_ENTRY(feedback),"");
        gtk_text_buffer_set_text(buffer,str(draft,"plan"),-1);
        gtk_label_set_text(GTK_LABEL(status),answer==12?"请审核下方已保存的完整计划。":"已保存。");
    }
    json_object_put(draft);gtk_widget_destroy(dialog);
    if(!c->closing&&!c->pending_identity&&!g_strcmp0(c->chat_id,chat)&&!c->busy){
        r=request("plan.status");put(r,"chat",chat);Json *mode=call(ui,r,NULL);
        ui->permission_syncing=TRUE;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ui->plan_mode),flag(mode,"wanted"));
        ui->permission_syncing=FALSE;
        json_object_put(mode);
    }
    g_free(chat);
}

static void plan_changed(GtkToggleButton *button,ChatUI *ui){
    if(ui->permission_syncing||ui->client->busy||!ui->client->chat_id)return;
    Json *r=request("plan.status");put(r,"chat",ui->client->chat_id);
    Json *status=call(ui,r,NULL);
    if(status){
        r=request("plan.set");put(r,"chat",ui->client->chat_id);
        json_object_object_add(r,"enabled",json_object_new_boolean(gtk_toggle_button_get_active(button)));
        json_object_object_add(r,"revision",json_object_get(get(status,"revision")));
        json_object_put(status);
        status=call(ui,r,NULL);
    }
    if(!status)copilot_status(ui->client,"计划模式无法保存，请重新打开聊天。");
    json_object_put(status);
    render_chat(ui);
}
static void permission_changed(GtkComboBox *combo,ChatUI *ui){
    if(ui->permission_syncing||ui->client->busy||!ui->client->chat_id)return;
    const char *mode=gtk_combo_box_get_active_id(combo);if(!mode)return;
    Json *r=request("permissions.select");put(r,"chat",ui->client->chat_id);put(r,"mode",mode);
    Json *reply=call(ui,r,NULL);
    if(!reply)copilot_status(ui->client,"权限未能保存，请在回合结束后重试。");
    else{
        copilot_settings_chat_state(ui->client,TRUE);
        copilot_status(ui->client,"已保存当前聊天的权限，新建聊天也会使用此选择。");
    }
    json_object_put(reply);
    render_chat(ui);
}
static void sync_shell_preference(ChatUI *ui,Json *chat){
    if(!ui->persistent_shell)return;
    Json *pref=NULL;
    if(chat){
        Json *r=request("permissions.shell.get");put(r,"chat",str(chat,"id"));
        pref=call(ui,r,NULL);
    }
    ui->permission_syncing=TRUE;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ui->persistent_shell),flag(pref,"enabled"));
    gtk_widget_set_sensitive(ui->persistent_shell,chat&&flag(pref,"supported")&&!flag(chat,"active"));
    ui->permission_syncing=FALSE;
    json_object_put(pref);
}
static void persistent_shell_changed(GtkToggleButton *toggle,ChatUI *ui){
    if(ui->permission_syncing||ui->client->busy||!ui->client->chat_id)return;
    Json *r=request("permissions.shell.set");
    put(r,"chat",ui->client->chat_id);
    json_object_object_add(r,"enabled",json_object_new_boolean(gtk_toggle_button_get_active(toggle)));
    Json *result=call(ui,r,NULL);
    if(!result)copilot_status(ui->client,"持久 Bash 设置未保存。请先结束当前回合。");
    json_object_put(result);
    sync_shell_preference(ui,lookup(ui->chats,ui->client->chat_id));
}
void copilot_chat_sync_model_caption(LinuxClient *client,Json *registry) {
    ChatUI *ui=client->window?g_object_get_data(G_OBJECT(client->window),state_key):NULL;
    if(!ui||!ui->model_picker||g_strcmp0(ui->reference_domain,client->data_dir)||
       g_strcmp0(ui->reference_chat,client->chat_id))return;
    Json *row=lookup(ui->chats,client->chat_id);
    Json *model=lookup(get(registry,"models"),row?str(row,"model"):client->model_id);
    Json *provider=lookup(get(registry,"providers"),str(model,"providerID"));
    g_autofree gchar *caption=provider?g_strdup_printf("%s · %s",str(provider,"name"),str(model,"name")):
        g_strdup(model?str(model,"name"):"选择模型");
    gtk_widget_set_tooltip_text(ui->model_picker,model?caption:"选择聊天模型。还没有可选模型时，直接打开相应设置。");
    gtk_button_set_label(GTK_BUTTON(ui->model_picker),caption);
    GtkWidget *label=gtk_bin_get_child(GTK_BIN(ui->model_picker));
    gtk_label_set_ellipsize(GTK_LABEL(label),PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(label),32);
}
static gboolean render_chat(ChatUI *ui) {
    if (!ui->chat || ui->client->busy || !save_input(ui))
        return FALSE;
    Json *c = lookup(ui->chats, ui->client->chat_id);
    gboolean changed=g_strcmp0(ui->reference_chat,ui->client->chat_id)||
                     g_strcmp0(ui->reference_domain,ui->client->data_dir);
    if (changed) {
        g_hash_table_remove_all(ui->references);
        g_free(ui->reference_chat);
        g_free(ui->reference_domain);
        ui->reference_chat = g_strdup(ui->client->chat_id);
        ui->reference_domain = g_strdup(ui->client->data_dir);
    }
    gtk_widget_set_visible(ui->turn_refs, c && *str(c, "project"));
    gtk_widget_set_sensitive(ui->turn_refs, c && !flag(c, "active"));
    gtk_widget_set_sensitive(ui->pending_box, TRUE);
    render_attachment(ui, c);
    gtk_label_set_text(GTK_LABEL(ui->title), c ? str(c, "title") : "普通聊天");
    /* 目标改变时先隔离原会话。原会话重读失败时仍保留其消息和输入。 */
    if(changed||!c){
        g_clear_pointer(&ui->submitted_input,g_free);
        ui_clear(ui->messages);
        set_input(ui,"");
    }
    gtk_widget_hide(ui->progress);
    replace(&ui->draft_for, c ? str(c, "id") : "");
    if(ui->model_picker){
        Json *registry=call(ui,request("config.list"),NULL);
        copilot_chat_sync_model_caption(ui->client,registry);
        gtk_widget_set_sensitive(ui->model_picker,!flag(c,"active"));
        json_object_put(registry);
    }
    if(ui->permission_mode){
        Json *permission=NULL;
        if(c){
            Json *r=request("permissions.get");
            put(r,"chat",str(c,"id"));
            permission=call(ui,r,NULL);
        }
        /* 读取失败不代表逐次批准。清除上一个聊天的显示，重读成功后才允许发送。 */
        ui->permission_syncing=TRUE;
        GtkComboBox *picker=GTK_COMBO_BOX(ui->permission_mode);
        gboolean known=gtk_combo_box_set_active_id(picker,c?str(permission,"mode"):"request");
        if(!known)gtk_combo_box_set_active(picker,-1);
        gtk_widget_set_sensitive(ui->permission_mode,c&&known&&!flag(c,"active"));
        ui->permission_syncing=FALSE;
        json_object_put(permission);
        if(c&&!known)return reload_error(ui,"无法读取当前聊天权限。请重新加载对话后再发送。");
    }
    if(ui->plan_mode){
        ui->permission_syncing=TRUE;
        Json *status=NULL;
        if(c){Json *r=request("plan.status");put(r,"chat",str(c,"id"));status=call(ui,r,NULL);}
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ui->plan_mode),flag(status,"wanted"));
        gtk_widget_set_sensitive(ui->plan_mode,c&&!ui->client->busy&&status);
        gtk_widget_set_sensitive(ui->plan_draft,c&&!ui->client->busy&&status);
        if(ui->goal)gtk_widget_set_sensitive(ui->goal,c&&!ui->client->busy);
        if(ui->schedule)gtk_widget_set_sensitive(ui->schedule,c&&!ui->client->busy);
        json_object_put(status);
        ui->permission_syncing=FALSE;
    }
    sync_shell_preference(ui,c);
    if (c) {
        Json *r = request("chats.metadata");
        put(r, "id", str(c, "id"));
        Json *meta = call(ui, r, NULL);
        if(!json_object_is_type(get(meta,"draft"),json_type_string)){
            json_object_put(meta);
            return reload_error(ui,"无法读取对话草稿。请重新加载后再输入。");
        }
        /* 存储通常已在提交消息时清掉对应原文。若期间已另存新草稿，绝不能再覆盖。 */
        const char *draft=str(meta,"draft");
        if(*draft&&!g_strcmp0(ui->submitted_input,draft)){
            if(!chat_prop(ui,str(c,"id"),"draft",json_object_new_string(""))){
                json_object_put(meta);
                return reload_error(ui,"本次输入已提交，清理原草稿失败。请重新加载，不要重复发送。");
            }
            draft="";
        }
        set_input(ui,draft);
        g_clear_pointer(&ui->submitted_input,g_free);
        json_object_put(meta);
        if(!render_messages(ui,-1))return FALSE;
    } else {
        gtk_box_pack_start(GTK_BOX(ui->messages), ui_label("新建聊天，或从左侧打开一段对话。"), FALSE,
                           FALSE, 0);
    }
    gboolean active = c && flag(c, "active"), available = workspace_ready(c);
    gboolean ordinary = c && !*str(c, "project"), bound = ordinary && *str(c, "workspace");
    gtk_button_set_label(GTK_BUTTON(ui->workspace_change), bound ? "更改工作区…" : "设置工作区…");
    gtk_widget_set_tooltip_text(ui->workspace_change, bound ? str(c, "workspace") : "未设置工作区");
    gtk_widget_set_visible(ui->workspace_change, ordinary);
    gtk_widget_set_visible(ui->workspace_clear, bound);
    gtk_widget_set_sensitive(ui->workspace_change, ordinary && !active);
    gtk_widget_set_sensitive(ui->workspace_clear, bound && !active);
    gtk_widget_set_sensitive(ui->entry, c && !active);
    gtk_widget_set_sensitive(ui->send, c && !active);
    gchar *send_key=copilot_pref_read(ui->client,"send-key");gtk_widget_set_tooltip_text(ui->send,!g_strcmp0(send_key,"control-return")?"Ctrl + Return 发送；Return 换行":"Return 发送；Shift + Return 换行");g_free(send_key);
    gtk_widget_set_sensitive(ui->manage, c != NULL);
    gtk_widget_set_visible(ui->retry, c && !active && ui->retry_run &&
                                          !g_strcmp0(ui->retry_chat, ui->client->chat_id) &&
                                          !g_strcmp0(ui->retry_directory, ui->client->data_dir));
    gtk_widget_set_visible(ui->recover, active);
    gtk_widget_set_visible(ui->end_turn, active);
    ui->reload_needed=FALSE;
    gtk_widget_hide(ui->reload_bar);
    clear_running(ui);
    gtk_label_set_text(GTK_LABEL(ui->busy_label), active            ? "上次回合未结束，请先检查恢复状态。"
                                                  : c && !available ? "原工作目录已不可用。可以继续文字聊天，文件工具已关闭。"
                                                                    : "");
    gtk_widget_show_all(ui->messages);
    return TRUE;
}
static gboolean refresh_chat(ChatUI *ui) {
    LinuxClient *client=ui->client;
    copilot_settings_chat_state(client,FALSE);
    ui->show_reasoning=copilot_pref_enabled(client,"show-reasoning");
    if(ui->live_reasoning)gtk_widget_set_visible(ui->live_reasoning,ui->show_reasoning&&*gtk_label_get_text(GTK_LABEL(ui->live_reasoning_text)));
    if (client->busy) {
        disable_chat_options(ui);
        return FALSE;
    }
    if(!save_input(ui))return FALSE;
    gboolean ok = FALSE;
    Json *projects = call(ui, request("projects.list"), &ok);
    if (!ok || !json_object_is_type(projects, json_type_array)) {
        json_object_put(projects);
        return reload_error(ui,"无法读取项目列表。请重新加载对话，已提交的请求不会重发。");
    }
    g_mutex_lock(&client->lock);
    Json *chats = take_json(dc_chats(client->store));
    g_mutex_unlock(&client->lock);
    if (!json_object_is_type(chats, json_type_array)||
        (client->chat_id&&*client->chat_id&&!lookup(chats,client->chat_id))) {
        json_object_put(chats);
        json_object_put(projects);
        return reload_error(ui,"无法读取聊天列表。请重新加载对话，已提交的请求不会重发。");
    }
    json_object_put(ui->projects);
    ui->projects = projects;
    json_object_put(ui->chats);
    ui->chats = chats;
    if (ui->tree) {
        ui->syncing = TRUE;
        gtk_tree_store_clear(ui->rows);
        for (size_t i = 0; i < (size_t)json_object_array_length(projects); i++) {
            Json *p = json_object_array_get_idx(projects, i);
            GtkTreeIter group = tree_row(ui, NULL, PROJECT, str(p, "id"), str(p, "name"));
            tree_chats(ui, &group, str(p, "id"), FALSE);
            if (flag(p, "expanded"))
                expand_row(ui, &group);
        }
        GtkTreeIter ordinary = tree_row(ui, NULL, REGULAR, "", "最近聊天");
        tree_chats(ui, &ordinary, "", FALSE);expand_row(ui,&ordinary);
        if(ui->archive_rows){gtk_tree_store_clear(ui->archive_rows);for(size_t i=0;i<json_object_array_length(chats);i++){Json *item=json_object_array_get_idx(chats,i);if(flag(item,"archived")){GtkTreeIter row;gtk_tree_store_append(ui->archive_rows,&row,NULL);gtk_tree_store_set(ui->archive_rows,&row,KIND,CHAT,ID,str(item,"id"),TITLE,str(item,"title"),-1);}}}
        ui->syncing = FALSE;
    }
    gboolean ready=render_chat(ui);
    render_project(ui);
    return ready;
}
void copilot_chat_refresh(LinuxClient *client) {
    refresh_chat(state(client));
}
typedef struct {
    ChatUI *ui;
    char *id, *model_config, *credential, *input, *draft_attachment, *retry_run, *native_task;
    gboolean terminal_review,prepare_knowledge;
    gint grant_stopped;
    char *goal_id,*next_goal;
    int64_t goal_revision,next_revision,schedule_decision;
    char *phase,*active_call;
    GMutex progress_lock;
    GString *stream,*public_reasoning;
    gboolean reasoning_summary;
    gint64 through, rendered;
    gboolean changed;
    guint timer;
    int committed;
    Json *result;
} ChatRun;
typedef struct {
    ChatUI *ui;
    char *chat,*directory,*id;
    int64_t revision;
} GoalWake;

static void start_run_goal(ChatUI *,gboolean,const char *,Json *,const char *,int64_t,const char *,int64_t);

static void free_goal_wake(gpointer data)
{
    GoalWake *wake=data;
    g_free(wake->chat);
    g_free(wake->directory);
    dc_free(wake->id);
    g_free(wake);
}

static gboolean wake_goal(gpointer data)
{
    GoalWake *wake=data;
    ChatUI *ui=wake->ui;
    LinuxClient *c=ui->client;
    ui->goal_timer=0;
    if(c->busy||c->closing||c->pending_identity||g_strcmp0(c->chat_id,wake->chat)||
       g_strcmp0(c->data_dir,wake->directory)||ui->pending_attachment||ui->queued_count)
        return G_SOURCE_REMOVE;
    char *draft=buffer_text(ui->entry);
    gboolean ready=!*draft;
    g_free(draft);
    if(ready)start_run_goal(ui,FALSE,NULL,NULL,wake->id,wake->revision,NULL,0);
    return G_SOURCE_REMOVE;
}

static void cancel_goal_wake(ChatUI *ui)
{
    if(ui&&ui->goal_timer){
        g_source_remove(ui->goal_timer);
        ui->goal_timer=0;
    }
}

static void schedule_goal_wake(ChatUI *ui,const char *chat,char *owned_id,int64_t revision)
{
    cancel_goal_wake(ui);
    GoalWake *wake=g_new0(GoalWake,1);
    wake->ui=ui;wake->chat=g_strdup(chat);wake->directory=g_strdup(ui->client->data_dir);
    wake->id=owned_id;wake->revision=revision;
    ui->goal_timer=g_timeout_add_full(G_PRIORITY_DEFAULT,180,wake_goal,wake,free_goal_wake);
}
static void event(void *context, const char *name, const char *text) {
    ChatRun *run = context;
    g_mutex_lock(&run->progress_lock);
    if (!strcmp(name,"tool.start")||!strcmp(name,"tool.result")||!strcmp(name,"tool.outcome_unknown")||!strcmp(name,"model.request")){
        g_clear_pointer(&run->active_call,g_free);if(strcmp(name,"model.request"))run->active_call=g_strdup(text);
        g_free(run->phase);run->phase=g_strdup(!strcmp(name,"tool.start")?"正在执行工具操作…":!strcmp(name,"tool.result")?"已收到工具结果，正在整理并继续…":!strcmp(name,"tool.outcome_unknown")?"工具效果尚未确认，请勿重复执行。":"正在等待模型回复…");run->changed=TRUE;
    }
    if (!strcmp(name, "delta")) {
        g_string_append(run->stream, text);
        run->changed = TRUE;
    } else if(!strcmp(name,"reasoning.delta")||!strcmp(name,"reasoning.summary")){
        g_string_append(run->public_reasoning,text);run->reasoning_summary=!strcmp(name,"reasoning.summary");run->changed=TRUE;
    } else if (!strcmp(name, "model.request")) {
        g_string_truncate(run->stream, 0);
        g_string_truncate(run->public_reasoning,0);run->reasoning_summary=FALSE;
        run->changed = TRUE;
    } else if (!strcmp(name, "chat.commit")) {
        Json *j = json_tokener_parse(text);
        if (j && !strcmp(str(j, "chat"), run->id)) {
            run->through = MAX(run->through, json_object_get_int64(get(j, "through")));
            if (flag(j, "settlesModel")){
                g_string_truncate(run->stream, 0);
                g_string_truncate(run->public_reasoning,0);
            }
            run->changed = TRUE;
        }
        json_object_put(j);
    }
    g_mutex_unlock(&run->progress_lock);
}
static gboolean poll_run(gpointer context) {
    ChatRun *r = context;
    if(r->schedule_decision&&g_strcmp0(r->id,r->ui->client->chat_id))return G_SOURCE_CONTINUE;
    g_mutex_lock(&r->progress_lock);
    gint64 through = r->through;
    gboolean changed = r->changed;
    char *stream = changed ? g_strdup(*r->stream->str?r->stream->str:r->phase?r->phase:"正在处理…") : NULL;
    char *active_call=changed?g_strdup(r->active_call):NULL;
    char *reasoning=changed?g_strdup(r->public_reasoning->str):NULL;gboolean summary=r->reasoning_summary;
    r->changed = FALSE;
    g_mutex_unlock(&r->progress_lock);
    if (changed) {
        if (through > r->rendered && render_messages(r->ui, through)) {
            r->rendered = through;
        }
        if(active_call){Json *q=request("tools.list");put(q,"chat",r->id);Json *rows=ui_call(r->ui->client,UI_READ,q),*items=get(rows,"items");for(size_t i=0;i<(json_object_is_type(items,json_type_array)?json_object_array_length(items):0);i++){Json *v=json_object_array_get_idx(items,i);if(!strcmp(str(v,"callID"),active_call)){char *summary=dc_agent_action_summary(str(v,"name"),str(v,"arguments"),str(v,"result"),!strcmp(str(v,"stage"),"unknown")?"unknown":str(v,"outcome"));if(summary){char *notice=g_strdup_printf("%s\n%s",stream,summary);g_free(stream);stream=notice;dc_free(summary);}break;}}json_object_put(rows);}
        gtk_label_set_text(GTK_LABEL(r->ui->busy_label), *stream ? stream : "正在运行…");
        gtk_label_set_text(GTK_LABEL(r->ui->live_reasoning_text),reasoning);gtk_expander_set_label(GTK_EXPANDER(r->ui->live_reasoning),summary?"公开推理摘要":"公开推理");
        g_free(stream);
    }
    g_free(active_call);
    g_free(reasoning);gtk_widget_set_visible(r->ui->live_reasoning,r->ui->show_reasoning&&*gtk_label_get_text(GTK_LABEL(r->ui->live_reasoning_text)));
    return G_SOURCE_CONTINUE;
}
/* 只通知本轮，GTK 对话框和终端审批均通过 cancel_run 轮询。 */
static void stop_chat_grant(void *context) {
    ChatRun *run=context;
    g_atomic_int_set(&run->grant_stopped,1);
}
static int cancel_run(void *context) {
    ChatRun *run=context;
    return g_atomic_int_get(&run->grant_stopped) || g_atomic_int_get(&run->ui->cancelled) ||
        (run->native_task && dc_native_service_cancelled(run->ui->client->native_service,run->native_task));
}
static int approve(void *context, const char *tool, const char *args) {
    ChatRun *r = context;
    if (cancel_run(r))
        return 0;
    if(r->native_task&&!strcmp(tool,"temporary_path_access"))
        return 0;
    if(r->native_task)dc_native_service_progress(r->ui->client->native_service,r->native_task,"waiting_approval");
    g_mutex_lock(&r->progress_lock);g_free(r->phase);r->phase=g_strdup(!strcmp(tool,"exit_plan_mode")?"等待计划审核…":"等待工具授权，请核对操作；停止将取消本次授权。");r->changed=TRUE;g_mutex_unlock(&r->progress_lock);
    int allowed=0;
    if(r->terminal_review){
        dc_native_service *service=r->ui->client->native_service;
        if(dc_native_service_review_begin(service,r->native_task,tool,args,120000)){
            while((allowed=dc_native_service_review_poll(service,r->native_task,cancel_run(r)))<0)
                g_usleep(25000);
        }
    }else allowed=copilot_tool_approval(r->ui->client,tool,args,cancel_run,r);
    if(r->native_task)dc_native_service_progress(r->ui->client->native_service,r->native_task,"running");
    return allowed;
}
static gboolean finish_run(gpointer context) {
    ChatRun *r = context;
    ChatUI *ui = r->ui;
    LinuxClient *c = ui->client;
    g_source_remove(r->timer);
    c->busy = FALSE;
    if(r->native_task)g_atomic_int_set(&c->native_finishing,0);
    if (!r->goal_id && !r->schedule_decision && !r->native_task && (r->committed || !strcmp(str(r->result, "status"), "completed"))) {
        copilot_settings_consume_sources(c, r->id);
        g_hash_table_remove_all(ui->references);
    }
    /* 只收起本次确认提交的输入。恢复、定时或外部回合不能清掉用户另存的草稿。 */
    if (r->committed && r->input && !r->native_task && !g_strcmp0(ui->draft_for,r->id)) {
        g_autofree char *current=buffer_text(ui->entry);
        if(!g_strcmp0(current,r->input)){
            set_input(ui,"");
            g_free(ui->submitted_input);
            ui->submitted_input=g_steal_pointer(&r->input);
        }
    }
    if (!r->schedule_decision&&(!g_strcmp0(ui->retry_chat, r->id) || *str(r->result, "retryRun"))) {
        g_clear_pointer(&ui->retry_run, g_free);
        g_clear_pointer(&ui->retry_chat, g_free);
        g_clear_pointer(&ui->retry_directory, g_free);
        ui->retry_expand_context = FALSE;
        if (*str(r->result, "retryRun")) {
            ui->retry_run = g_strdup(str(r->result, "retryRun"));
            ui->retry_chat = g_strdup(r->id);
            ui->retry_directory = g_strdup(c->data_dir);
            ui->retry_expand_context = !strcmp(str(r->result,"contextRetry"),"expand");
        }
        gtk_button_set_label(GTK_BUTTON(ui->retry), ui->retry_expand_context ?
                             "使用模型上限继续本轮" : "重试未答复的回合");
    }
    clear_running(ui);
    gboolean ready=refresh_chat(ui);
    gtk_widget_set_sensitive(ui->tree, TRUE);
    gtk_widget_set_sensitive(ui->actions, TRUE);
    if (ui->project_page)
        gtk_widget_set_sensitive(ui->project_page, TRUE);
    if(!ready)
        copilot_status(c,gtk_label_get_text(GTK_LABEL(ui->reload_notice)));
    else if(r->schedule_decision&&g_strcmp0(r->id,c->chat_id))
        copilot_status(c,!strcmp(str(r->result,"status"),"completed")?"原聊天已收到定时提醒。":"定时提醒已让出执行。");
    else if(r->goal_id&&!strcmp(str(r->result,"status"),"busy"))
        copilot_status(c,"目标续轮已让出当前聊天。");
    else if (!strcmp(str(r->result, "status"), "completed"))
        copilot_status(c, *str(r->result,"text")?"本轮已结束，请查看上方模型答复与执行摘要。":"本轮已结束，但模型没有返回文字总结。请要求它说明执行结果和剩余工作。");
    else if (!strcmp(str(r->result, "status"), "round_paused"))
        copilot_status(c, "已达到本段模型轮次上限。可继续当前任务，已完成的工具结果会保留。");
    else {
        const char *status=str(r->result,"status"),*detail=str(r->result,"text");const char *label=!strcmp(status,"denied")?"未获授权":!strcmp(status,"unknown")?"效果未知，请勿重复执行":!strcmp(status,"cancelled")?"已停止":!strcmp(status,"timeout")?"超时":!strcmp(status,"budget")?"达到预算":!strcmp(status,"busy")?"等待恢复":"执行失败";
        (void)label;char *summary=dc_agent_run_summary(!strcmp(status,"unknown")?AH_UNKNOWN:!strcmp(status,"denied")?AH_DENIED:!strcmp(status,"cancelled")?AH_CANCELLED:!strcmp(status,"timeout")?AH_TIMEOUT:!strcmp(status,"budget")?AH_BUDGET:AH_FAILED,detail,NULL);
        if (ui->retry_expand_context && !g_strcmp0(ui->retry_chat, r->id))
            copilot_status(c,"本轮达到已设上下文上限。可以仅为本轮使用模型可用上限，继续处理已保存的工具结果。");
        else
            copilot_status(c,summary?summary:"Request did not complete; saved tool results are retained.");
        dc_free(summary);
    }
    if(ready&&!r->next_goal&&!strcmp(str(r->result,"status"),"completed")&&c->application&&copilot_pref_enabled(c,"completion-notice")&&!gtk_window_is_active(c->window)&&(!c->settings_window||!gtk_window_is_active(c->settings_window))&&!c->closing&&!c->pending_identity){
        GNotification *notification=g_notification_new("Dunlin Copilot");g_notification_set_body(notification,"本轮已完成，可返回查看模型答复与执行摘要。");g_application_send_notification(G_APPLICATION(c->application),r->id,notification);g_object_unref(notification);
    }
    if(r->next_goal&&!g_atomic_int_get(&ui->cancelled)&&!c->closing&&!c->pending_identity){
        schedule_goal_wake(ui,r->id,r->next_goal,r->next_revision);
        r->next_goal=NULL;
    }
    dc_free(r->next_goal);
    g_free(r->goal_id);
    json_object_put(r->result);
    g_free(r->id);
    g_free(r->input);
    g_free(r->draft_attachment);
    g_free(r->retry_run);
    g_free(r->native_task);
    g_free(r->model_config);
    g_free(r->phase);
    g_free(r->active_call);
    g_string_free(r->stream, TRUE);
    g_string_free(r->public_reasoning,TRUE);
    g_mutex_clear(&r->progress_lock);
    g_free(r);
    return G_SOURCE_REMOVE;
}
static void release_chat_secret(char *secret) {
    if(!secret)return;
    for(volatile char *p=secret;*p;p++)*p=0;
    g_free(secret);
}
static gpointer work_run(gpointer context) {
    ChatRun *r = context;
    dc_hooks hooks = {r, event, approve, cancel_run};
    LinuxClient *c = r->ui->client;
    char *knowledge=r->prepare_knowledge?copilot_local_prepare_turn(c,r->id,r->input,&hooks):NULL;
    g_mutex_lock(&c->lock);
    dc_owner_root *root=dc_owner_execution_begin(c->store,stop_chat_grant,r);
    if (!root) {
        r->result=json_object_new_object();
        put(r->result,"status","failed");
        put(r->result,"text","无法建立本轮授权取消控制，尚未执行。");
    } else if (r->prepare_knowledge&&cancel_run(r)) {
        r->result=json_object_new_object();
        put(r->result,"status","cancelled");
    } else if (r->native_task && !dc_native_service_progress(c->native_service, r->native_task, "running")) {
        r->result = json_object_new_object();
        put(r->result, "status", "failed");
    } else if (r->retry_run)
        r->result = take_json(
            dc_retry_chat_turn(c->store, r->id, r->model_config, r->retry_run, &hooks, r->credential));
    else if(r->goal_id)
        r->result=take_json(copilot_local_goal(c,r->id,r->model_config,
            r->goal_id,r->goal_revision,&hooks,r->credential));
    else if(r->schedule_decision)
        r->result=take_json(copilot_local_schedule(c,r->id,r->model_config,
            r->schedule_decision,&hooks,r->credential));
    else if(r->native_task)
        r->result =
            take_json(copilot_local_run_native(c,r->id,r->model_config,r->input,&hooks,
                                               r->credential,&r->committed));
    else
        r->result = take_json(copilot_run_message(c,r->id,r->model_config,r->input,&hooks,
                                                 r->credential,r->draft_attachment,&r->committed,cancel_run(r)?NULL:knowledge));
    dc_owner_execution_end(c->store,root);
    dc_free(knowledge);
    if(!r->native_task&&!r->retry_run&&(r->goal_id||r->committed)&&
       !strcmp(str(r->result,"status"),"completed")&&!cancel_run(r))
        r->next_goal=dc_goal_next(c->store,r->id,&r->next_revision);
    if(r->native_task){
        const char *status=str(r->result,"status");
        const char *state=!strcmp(status,"round_paused")?"waiting_budget":
            (!strcmp(status,"completed")||!strcmp(status,"cancelled")||!strcmp(status,"unknown"))?status:"failed";
        char *text=!strcmp(status,"completed")?g_strdup(str(r->result,"text")):
            get(r->result,"turnInputError")?
            g_strdup("Turn selection unavailable. Preview project files again and check original text and model context."):
            g_strdup_printf("Native turn status: %s",status);
        gboolean redacted=FALSE;
        if(r->credential&&*r->credential&&strstr(text,r->credential)){
            char **parts=g_strsplit(text,r->credential,-1);g_free(text);
            text=g_strjoinv("[credential redacted]",parts);g_strfreev(parts);redacted=TRUE;
        }
        /* 先标记收尾再向命令端发布结果。此时关闭窗口仍须等 finish_run，不再询问中止已完成的任务。 */
        g_atomic_int_set(&c->native_finishing,1);
        dc_native_service_finish_with_diagnostic(c->native_service,r->native_task,state,text,strlen(text),
                                                 redacted,str(r->result,"turnDiagnostic"));
        g_free(text);
    }
    if (r->credential) {
        if (!strcmp(str(r->result,"error"),"account_token_expired")) copilot_deepseek_reject(c,r->credential);
        release_chat_secret(r->credential);
        r->credential=NULL;
    }
    (void)dc_index_pending(c->store, 16);
    g_mutex_unlock(&c->lock);
    g_idle_add(finish_run, r);
    return NULL;
}
static gboolean expand_retry_context(Json *settings) {
    Json *policy = get(settings, "desktop_context");
    dc_context_capabilities caps = {
        .model_limit = json_object_get_uint64(get(policy, "modelLimit")),
        .deployment_limit = json_object_get_uint64(get(policy, "deploymentLimit")),
        .selected_limit = json_object_get_uint64(get(policy, "selectedLimit")),
        .client_limit = 4194304,
        .output_limit = json_object_get_uint64(get(policy, "outputLimit")),
        .requested_output = json_object_get_uint64(get(policy, "requestedOutput")),
        .overhead_reserve = json_object_get_uint64(get(policy, "reserve")),
    };
    dc_context_range range;
    if (dc_context_budget_with_input_limit(&caps,json_object_get_uint64(get(policy,"inputLimit")),&range)
        != DC_CONTEXT_VALID || range.selected >= range.maximum)
        return FALSE;
    json_object_object_add(policy, "selectedLimit", json_object_new_uint64(range.maximum));
    return TRUE;
}

static void start_run_goal(ChatUI *ui, gboolean resume, const char *retry, Json *native,
                          const char *goal_id,int64_t goal_revision,const char *scheduled,int64_t decision) {
    LinuxClient *c = ui->client;
    const char *chat=scheduled?scheduled:native?str(native,"chat_id"):c->chat_id;
    Json *row = lookup(ui->chats, chat);
    if (c->busy || !row || resume != flag(row, "active"))
        return;
    if(native&&g_strcmp0(chat,c->chat_id))return;
    if((ui->reload_needed&&!scheduled&&!goal_id)||!save_input(ui))return;
    cancel_goal_wake(ui);
    if (!*str(row, "model") || (!scheduled&&g_strcmp0(c->model_id, str(row, "model")))) {
        if(scheduled||native||goal_id)return;
        if(resume||retry){
            copilot_status(c,"当前聊天的模型配置已变化。请先检查原模型设置，再恢复或重试。");
            return;
        }
        copilot_model_picker_open(GTK_BUTTON(ui->model_picker),c);
        return;
    }
    if (!workspace_ready(row) && (scheduled || native || goal_id)) return;
    char *message = resume || retry || goal_id || scheduled ? NULL : native?g_strdup(str(native,"prompt")):buffer_text(ui->entry);
    if (message) {
        char *check = g_strdup(message);
        g_strstrip(check);
        gboolean empty = !*check;
        g_free(check);
        if (empty && (native || (!ui->pending_attachment && !ui->queued_count))) {
            g_free(message);
            return;
        }
    }
    char *secret = NULL, *config = scheduled?copilot_model_config_for_id(c,str(row,"model"),&secret):
        copilot_model_config(c, &secret);
    Json *settings = config ? json_tokener_parse(config) : NULL;
    if(config&&!settings&&!scheduled)copilot_status(c,"无法读取模型配置，请检查模型参数后重试。");
    g_free(config);
    if((native||scheduled) && (c->closing||c->pending_identity||c->busy)){
        json_object_put(settings);release_chat_secret(secret);g_free(message);return;
    }
    if (!settings) {
        release_chat_secret(secret);
        g_free(message);
        return;
    }
    if (retry && ui->retry_expand_context && !expand_retry_context(settings)) {
        json_object_put(settings);
        release_chat_secret(secret);
        copilot_status(c, "当前模型没有可扩展的上下文空间。请检查模型设置。");
        return;
    }
    if(!scheduled&&!native&&!resume&&!retry&&ui->queue_revision&&*ui->queue_revision)put(settings,"desktop_attachment_queue",ui->queue_revision);
    json_object_object_add(settings,"show_reasoning",json_object_new_boolean(copilot_pref_enabled(c,"show-reasoning")));
    Json *project = lookup(ui->projects, str(row, "project"));
    put(settings, "desktop_tools", native?(!strcmp(str(native,"tools"),"ask")?"ask":"noTools"):(project ? str(project, "policy") : "ask"));
    if((native&&!strcmp(str(native,"ptc_only"),"true"))||
       (project&&!native&&!scheduled&&strcmp(str(project,"policy"),"noTools")&&copilot_pref_enabled(c,"project-ptc-only")))
        json_object_object_add(settings,"desktop_ptc_only",json_object_new_boolean(1));
    if(native&&get(native,"followup_basis"))put(settings,"desktop_followup_basis",str(native,"followup_basis"));
    if(native&&get(native,"delivery"))put(settings,"desktop_delivery",str(native,"delivery"));
    if(native&&get(native,"turn_input"))put(settings,"desktop_turn_input",str(native,"turn_input"));
    if(native&&flag(native,"persistent_shell"))json_object_object_add(settings,"desktop_persistent_shell",json_object_new_boolean(1));
    if(native&&!strcmp(str(native,"approval"),"terminal"))json_object_object_add(settings,"desktop_terminal_review",json_object_new_boolean(1));
    if(native)json_object_object_add(settings,"desktop_native_round_budget",json_object_new_boolean(1));
    if(native&&!strcmp(str(native,"origin"),"command"))
        json_object_object_add(settings,"desktop_command_input",json_object_new_boolean(1));
    if(project&&message&&!resume&&!retry&&!native&&!goal_id&&!scheduled&&
       !flag(settings,"desktop_ptc_only")&&copilot_pref_enabled(c,"project-inbox-auto-turn"))
        put(settings,"desktop_inbox_profile","dsh-rc3");
    if (project && !resume && !native && !goal_id && !scheduled)
        json_object_object_add(settings, "desktop_project_context", reference_selection(ui));
    ChatRun *r = g_new0(ChatRun, 1);
    r->ui = ui;
    r->id = g_strdup(chat);
    r->input = message;
    r->credential = secret;
    r->retry_run = g_strdup(retry);
    r->goal_id=g_strdup(goal_id);
    r->goal_revision=goal_revision;
    r->schedule_decision=decision;
    r->native_task = native?g_strdup(str(native,"id")):NULL;
    /* 已保存模式只把仍需人工决定的动作发到终端，不覆盖当前会话权限。 */
    r->terminal_review=native&&(!strcmp(str(native,"approval"),"terminal")||
                                !strcmp(str(native,"approval"),"saved"));
    r->prepare_knowledge=message&&!resume&&!retry&&!native&&!goal_id&&!scheduled&&
        flag(get(settings,"desktop_knowledge"),"rag");
    r->draft_attachment = resume || retry || native || goal_id || scheduled ? NULL : g_strdup(ui->pending_attachment);
    r->model_config = g_strdup(json_object_to_json_string_ext(settings, JSON_C_TO_STRING_PLAIN));
    json_object_put(settings);
    r->through = r->rendered = -1;
    r->stream = g_string_new(NULL);
    r->public_reasoning=g_string_new(NULL);
    g_mutex_init(&r->progress_lock);
    c->busy = TRUE;
    copilot_settings_chat_state(c,FALSE);
    disable_chat_options(ui);
    g_atomic_int_set(&ui->cancelled, 0);
    gtk_widget_set_sensitive(ui->tree, FALSE);
    gtk_widget_set_sensitive(ui->actions, FALSE);
    gtk_widget_set_sensitive(ui->paste, FALSE);
    gtk_widget_set_sensitive(ui->add_attachment, FALSE);
    gtk_widget_set_sensitive(ui->add_menu, FALSE);
    gtk_widget_set_sensitive(ui->workspace_change, FALSE);
    gtk_widget_set_sensitive(ui->workspace_clear, FALSE);
    gtk_widget_set_sensitive(ui->pending_box, FALSE);
    gtk_widget_set_sensitive(ui->turn_refs, FALSE);
    gtk_widget_set_sensitive(ui->send, FALSE);
    gtk_widget_set_sensitive(ui->entry, FALSE);
    gtk_widget_set_sensitive(ui->manage, FALSE);
    gtk_widget_set_visible(ui->retry, FALSE);
    gtk_widget_set_visible(ui->recover, FALSE);
    gtk_widget_set_visible(ui->end_turn, FALSE);
    gtk_widget_set_visible(ui->stop, TRUE);
    gtk_widget_set_sensitive(ui->stop, TRUE);
    if (ui->project_page)
        gtk_widget_set_sensitive(ui->project_page, FALSE);
    gtk_label_set_text(GTK_LABEL(ui->busy_label), scheduled?"正在处理定时提醒…":"正在运行…");
    r->timer = g_timeout_add(70, poll_run, r);
    g_thread_unref(g_thread_new("chat-model", work_run, r));
}
static void start_run(ChatUI *ui,gboolean resume,const char *retry,Json *native)
{
    start_run_goal(ui,resume,retry,native,NULL,0,NULL,0);
}
static gboolean forget_schedule_attempt(gpointer key,gpointer value,gpointer now)
{
    (void)key;
    return *(gint64 *)now-*(gint64 *)value>=10*G_USEC_PER_SEC;
}
static gboolean schedule_tick(gpointer ptr)
{
    ChatUI *ui=ptr;
    LinuxClient *c=ui->client;
    if(!c->store||c->busy||c->closing||c->pending_identity||c->native_dispatching||ui->capture||ui->goal_timer)
        return G_SOURCE_CONTINUE;
    if(g_strcmp0(ui->schedule_directory,c->data_dir)){
        g_clear_pointer(&ui->schedule_cursor,g_free);
        g_free(ui->schedule_directory);
        ui->schedule_directory=g_strdup(c->data_dir);
        g_hash_table_remove_all(ui->schedule_attempts);
    }
    if(!g_mutex_trylock(&c->lock))return G_SOURCE_CONTINUE;
    gint64 now=g_get_real_time()/1000;
    char *raw=dc_schedule_next_due(c->store,now,ui->schedule_cursor);
    g_mutex_unlock(&c->lock);
    Json *candidate=raw?take_json(raw):NULL;
    if(!candidate)return G_SOURCE_CONTINUE;
    const char *chat=str(candidate,"chat");
    g_free(ui->schedule_cursor);
    ui->schedule_cursor=g_strdup(chat);
    Json *row=lookup(ui->chats,chat);
    gboolean ready=row&&!strcmp(str(candidate,"model"),str(row,"model"));
    if(ready&&!g_strcmp0(chat,c->chat_id)){
        char *draft=buffer_text(ui->entry);
        ready=!*draft&&!ui->preedit&&!ui->pending_attachment&&!ui->queued_count;
        g_free(draft);
    }
    gint64 uptime=g_get_monotonic_time();
    g_hash_table_foreach_remove(ui->schedule_attempts,forget_schedule_attempt,&uptime);
    if(ready&&!g_hash_table_contains(ui->schedule_attempts,chat)){
        gint64 *attempt=g_new(gint64,1);
        *attempt=uptime;
        g_hash_table_insert(ui->schedule_attempts,g_strdup(chat),attempt);
        start_run_goal(ui,FALSE,NULL,NULL,NULL,0,chat,now);
    }
    json_object_put(candidate);
    return G_SOURCE_CONTINUE;
}
static const char *goal_outcome(Json *r)
{
    const char *status=str(r,"status"),*reason=str(r,"reason");
    if(!strcmp(reason,"goal_complete"))return "目标已完成";
    if(!strcmp(reason,"goal_blocked"))return "目标遇到阻塞";
    if(!strcmp(reason,"round_budget"))return "轮次预算用尽";
    if(!strcmp(reason,"goal_changed"))return "目标版本已更新";
    if(!strcmp(status,"interrupted"))return "宿主中断";
    if(!strcmp(status,"unknown"))return "效果未知";
    if(!strcmp(status,"cancelled"))return "已停止";
    return !strcmp(status,"completed")?"已结束":"运行未完成";
}

static void show_schedule(GtkButton *button, ChatUI *ui)
{
    (void)button;
    copilot_schedule_panel(ui->client);
}

static void show_goal(GtkButton *button,ChatUI *ui)
{
    (void)button;
    LinuxClient *c=ui->client;
    if(c->busy||c->closing||c->pending_identity||!c->chat_id)return;
    cancel_goal_wake(ui);
    char *chat=g_strdup(c->chat_id),*directory=g_strdup(c->data_dir);
    Json *request_goal=request("goal.get");
    put(request_goal,"chat",chat);
    gboolean ok=FALSE;
    Json *goal=call(ui,request_goal,&ok);
    GtkWidget *dialog=gtk_dialog_new_with_buttons("聊天目标",c->window,
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"关闭",GTK_RESPONSE_CLOSE,NULL);
    gtk_window_set_default_size(GTK_WINDOW(dialog),470,240);
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(area),16);
    const char *phase=str(goal,"phase");
    gboolean armed=!strcmp(str(goal,"activation"),"armed");
    gboolean pause=!strcmp(phase,"active")&&armed;
    int64_t used=json_object_get_int64(get(goal,"roundsStarted"));
    int64_t budget=json_object_get_int64(get(goal,"maxGoalRounds"));
    gboolean resume=goal&&*phase&&strcmp(phase,"complete")&&!pause&&used<budget;
    if(goal){
        GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);
        gtk_widget_set_size_request(scroll,-1,120);
        GtkWidget *objective=ui_label(str(goal,"objective"));
        gtk_widget_set_name(objective,"goal.objective");
        gtk_label_set_selectable(GTK_LABEL(objective),TRUE);
        gtk_container_add(GTK_CONTAINER(scroll),objective);
        gtk_box_pack_start(GTK_BOX(area),scroll,TRUE,TRUE,6);
        const char *phase_label=pause?"续跑已启用":!strcmp(phase,"paused")?"已暂停":
            !strcmp(phase,"blocked")?"遇到阻塞":!strcmp(phase,"complete")?"已完成":"等待恢复";
        char *progress=g_strdup_printf("%s · 已用 %" G_GINT64_FORMAT " / %" G_GINT64_FORMAT " 轮",
            phase_label,(gint64)used,(gint64)budget);
        gtk_box_pack_start(GTK_BOX(area),ui_label(progress),FALSE,FALSE,2);
        g_free(progress);
        Json *blocker=get(goal,"blockedReason");
        if(*str(blocker,"message"))
            gtk_box_pack_start(GTK_BOX(area),ui_label(str(blocker,"message")),FALSE,FALSE,2);
        Json *q=request("goal.rounds");put(q,"chat",chat);
        Json *history=call(ui,q,NULL);
        for(size_t i=0;json_object_is_type(history,json_type_array)&&i<json_object_array_length(history);i++){
            Json *last=json_object_array_get_idx(history,i);
            if(strcmp(str(last,"goalId"),str(goal,"id")))continue;
            char *outcome=g_strdup_printf("第 %" G_GINT64_FORMAT " 轮 · %s",
                (gint64)json_object_get_int64(get(last,"round")),goal_outcome(last));
            GtkWidget *summary=ui_label(outcome);
            gtk_widget_set_name(summary,"goal.lastRound");
            gtk_box_pack_start(GTK_BOX(area),summary,FALSE,FALSE,2);
            g_free(outcome);
            break;
        }
        json_object_put(history);
    }else gtk_box_pack_start(GTK_BOX(area),ui_label(ok?"当前聊天还没有目标。":"无法读取当前聊天的目标。"),FALSE,FALSE,6);
    if(pause||resume)
        gtk_dialog_add_button(GTK_DIALOG(dialog),pause?"暂停续跑":"恢复续跑",GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(dialog);
    int answer=gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    gboolean same=!c->busy&&!c->closing&&!c->pending_identity&&!g_strcmp0(chat,c->chat_id)&&!g_strcmp0(directory,c->data_dir);
    if(same&&answer==GTK_RESPONSE_ACCEPT&&(pause||resume)){
        Json *q=request(pause?"goal.pause":"goal.resume");
        put(q,"chat",chat);put(q,"id",str(goal,"id"));
        json_object_object_add(q,"revision",json_object_get(get(goal,"revision")));
        Json *result=call(ui,q,&ok);
        if(!ok)copilot_status(c,"目标已变化，请核对当前版本。");
        json_object_put(result);
    }
    if(same){
        int64_t revision=0;
        g_mutex_lock(&c->lock);
        char *id=dc_goal_next(c->store,chat,&revision);
        g_mutex_unlock(&c->lock);
        if(id)schedule_goal_wake(ui,chat,id,revision);
    }
    json_object_put(goal);
    g_free(chat);
    g_free(directory);
}
static void retry_clicked(GtkButton *b, ChatUI *ui) {
    (void)b;
    if (ui->retry_run && !g_strcmp0(ui->client->chat_id, ui->retry_chat) &&
        !g_strcmp0(ui->client->data_dir, ui->retry_directory))
        start_run(ui, FALSE, ui->retry_run, NULL);
}
static void send_clicked(GtkButton *button, ChatUI *ui) {
    (void)button;
    start_run(ui, FALSE, NULL, NULL);
}
void copilot_chat_stop(LinuxClient *c) {
    ChatUI *ui = state(c);
    cancel_goal_wake(ui);
    if (c->busy) {
        g_atomic_int_set(&ui->cancelled, 1);
        if (ui->stop)
            gtk_widget_set_sensitive(ui->stop, FALSE);
        copilot_status(c, "正在停止回合…");
    }
}
static void stop_clicked(GtkButton *b, ChatUI *ui) {
    (void)b;
    copilot_chat_stop(ui->client);
}
static void recover_clicked(GtkButton *b, ChatUI *ui) {
    if (ui->client->busy || !ui->client->chat_id)
        return;
    Json *r = request("recovery.inspect");
    put(r, "chat", ui->client->chat_id);
    Json *view = call(ui, r, NULL);
    if (!view)
        return;
    gboolean unknown = *str(view, "pending") != 0;
    if (GTK_WIDGET(b) == ui->end_turn) {
        if (ui_confirm(ui->client, "结束未完成的回合？",
                       unknown ? "已经发出的工具可能产生了效果。结束将保留未知状态和原始聊天。"
                               : "保留原始聊天，结束这次回合。",
                       "结束回合")) {
            Json *op = request("recovery.abandon");
            put(op, "chat", ui->client->chat_id);
            put(op, "stateHash", str(view, "stateHash"));
            json_object_object_add(op, "acknowledgeUnknown", json_object_new_boolean(unknown));
            json_object_put(call(ui, op, NULL));
            copilot_chat_refresh(ui->client);
        }
    } else if (unknown)
        copilot_status(ui->client, "存在结果未确认的工具，请检查工作目录和工具记录后结束旧回合。");
    else if (ui_confirm(ui->client, "继续当前回合？", "将使用原会话和模型继续待处理的请求。", "继续回合"))
        start_run(ui, TRUE, NULL, NULL);
    json_object_put(view);
}
static void entry_preedit(GtkTextView *view,const gchar *text,ChatUI *ui){(void)view;ui->preedit=text&&*text;}
static gboolean entry_key(GtkWidget *w, GdkEventKey *e, ChatUI *ui) {
    (void)w;
    if (e->keyval == GDK_KEY_v && (e->state & gtk_accelerator_get_default_mod_mask()) == GDK_CONTROL_MASK &&
        clipboard_attachment(ui))
        return TRUE;
    if ((e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter)&&!ui->preedit) {
        guint modifiers=e->state&gtk_accelerator_get_default_mod_mask();gchar *key=copilot_pref_read(ui->client,"send-key");gboolean send=!g_strcmp0(key,"control-return")?modifiers==GDK_CONTROL_MASK:modifiers==0;g_free(key);
        if(send){start_run(ui,FALSE,NULL,NULL);return TRUE;}
    }
    return FALSE;
}
static void create_chat(ChatUI *ui, const char *project_id) {
    LinuxClient *c = ui->client;
    if (c->busy)
        return;
    Json *p = lookup(ui->projects, project_id);
    if (project_id && *project_id && (!p || !flag(p, "available"))) {
        copilot_status(c, "项目路径不可用。");
        return;
    }
    if(!save_input(ui))return;
    char *id = g_uuid_string_random();
    g_mutex_lock(&c->lock);
    gboolean ok = dc_add_chat_with_local_default(c->store, id, p ? "项目聊天" : "新聊天", p ? str(p, "path") : "");
    g_mutex_unlock(&c->lock);
    if (ok) {
        gchar *preferred = copilot_settings_default_model(c);
        Json *registry=call(ui,request("config.list"),NULL),*project_model=lookup(get(registry,"models"),str(p,"model"));
        gboolean project_visible=project_model&&(!get(project_model,"chatVisible")||flag(project_model,"chatVisible"));
        const char *model = project_visible ? str(p,"model") : preferred;
        chat_prop(ui, id, "model", json_object_new_string(model ? model : ""));
        json_object_put(registry);g_free(preferred);
        if(refresh_chat(ui))select_chat(ui,id);
    } else
        copilot_status(c, "创建聊天失败，请确认目录仍可用。");
    g_free(id);
}
static void ordinary_new(GtkButton *b, ChatUI *ui) {
    (void)b;
    create_chat(ui, NULL);
}
/* The service thread only admits durable requests. Dispatch, model selection
 * and credential access remain on this native owner's existing execution path. */
typedef struct {
    LinuxClient *client;
    gint64 revision;
    Json *projects;
    Json *observed;
    gint64 check_after;
    gboolean retrying;
} NativePoll;

static void native_poll_free(gpointer data) {
    NativePoll *poll=data;
    json_object_put(poll->projects);
    json_object_put(poll->observed);
    g_free(poll);
}

/* 逐字段投影后才编码，特别是不能把模型私有提示和项目路径计入在线目录。 */
static gboolean native_catalog_rows(Json *catalog,const char *key,Json *source,const char *const *fields) {
    if(!json_object_is_type(source,json_type_array))return FALSE;
    Json *rows=json_object_new_array();
    if(!rows||json_object_object_add(catalog,key,rows)){json_object_put(rows);return FALSE;}
    for(size_t i=0;i<(size_t)json_object_array_length(source);i++){
        Json *item=json_object_array_get_idx(source,i);
        if(!json_object_is_type(item,json_type_object))return FALSE;
        Json *row=json_object_new_object();
        if(!row||json_object_array_add(rows,row)){json_object_put(row);return FALSE;}
        for(size_t f=0;fields[f];f++){
            const char *name=fields[f];
            Json *value=get(item,name);
            if(!value)continue;
            if(!json_object_is_type(value,!strcmp(name,"available")?json_type_boolean:json_type_string))return FALSE;
            if(!strcmp(name,"providerID")&&!json_object_get_string_len(value))continue;
            Json *owned=json_object_get(value);
            if(json_object_object_add(row,name,owned)){json_object_put(owned);return FALSE;}
        }
    }
    return TRUE;
}

static const char *const native_project_fields[]={"id","name","available",NULL};
static gboolean same_native_projects(Json *view,Json *projects) {
    if(!json_object_is_type(view,json_type_array)||!json_object_is_type(projects,json_type_array)||
       json_object_array_length(view)!=json_object_array_length(projects))return FALSE;
    for(size_t i=0;i<(size_t)json_object_array_length(view);i++){
        Json *left=json_object_array_get_idx(view,i),*right=json_object_array_get_idx(projects,i);
        for(size_t k=0;native_project_fields[k];k++){
            const char *key=native_project_fields[k];
            if(!json_object_equal(get(left,key),get(right,key)))return FALSE;
        }
    }
    return TRUE;
}
static gboolean native_publish(NativePoll *poll,Json *registry,Json *projects) {
    static const char *const providers[]={"id","name","routeID",NULL};
    static const char *const models[]={"id","name","providerID","model",NULL};
    Json *revision=get(registry,"revision");
    gboolean valid=json_object_is_type(revision,json_type_int)&&json_object_get_int64(revision)>=0;
    Json *catalog=valid?json_object_new_object():NULL;
    valid=catalog&&native_catalog_rows(catalog,"projects",projects,native_project_fields);
    /* 配置版本只覆盖供应商和模型。项目可单独改名或失效，定时器只保留其公开行。 */
    if(valid&&poll->projects&&poll->revision==json_object_get_int64(revision)&&
       json_object_equal(poll->projects,get(catalog,"projects"))){
        json_object_put(catalog);
        return TRUE;
    }
    valid=valid&&native_catalog_rows(catalog,"providers",get(registry,"providers"),providers)&&
        native_catalog_rows(catalog,"models",get(registry,"models"),models);
    const char *wire=valid?json_object_to_json_string_ext(catalog,JSON_C_TO_STRING_PLAIN):NULL;
    /* 本地读取或投影失败也提交空指针，撤销旧目录。只有成功发布才能命中下次缓存。 */
    gboolean published=dc_native_service_catalog(poll->client->native_service,wire,wire!=NULL)&&wire;
    json_object_put(poll->projects);
    poll->projects=published?json_object_get(get(catalog,"projects")):NULL;
    if(published)poll->revision=json_object_get_int64(revision);
    json_object_put(catalog);
    return published;
}

/* 空闲轮询只看配置版本和界面已有的项目摘要。外部移走目录不会改变版本，
 * 所以还需定期核对项目，且实际取任务时始终以本次读取的配置和目录为准。
 * 两份缓存只持有公开字段，不延长私有模型配置、项目路径和指令的借用期。 */
static gboolean native_refresh_catalog(NativePoll *poll,ChatUI *ui,Json **registry,Json **projects) {
    Json *stamp=call(ui,request("config.revision"),NULL),*version=get(stamp,"revision");
    gint64 latest=json_object_is_type(version,json_type_int)?json_object_get_int64(version):-1;
    json_object_put(stamp);
    if(latest<0){poll->retrying=FALSE;return native_publish(poll,NULL,NULL);}
    gboolean unchanged=poll->projects&&poll->revision==latest;
    gint64 now=g_get_monotonic_time();
    gboolean same=poll->revision==latest&&same_native_projects(poll->observed,ui->projects);
    gboolean retry=poll->retrying&&same;
    /* 第一次发布失败后立即重试一次。反复被拒绝时不再每 150 毫秒读取完整配置。
     * 失败不会保留上次已发布的项目，等待期也不允许从旧目录接收新任务。 */
    if(retry&&now<poll->check_after)return FALSE;
    if(unchanged&&same&&now<poll->check_after)return TRUE;
    *projects=call(ui,request("projects.list"),NULL);
    if(!json_object_is_type(*projects,json_type_array)){poll->retrying=FALSE;return native_publish(poll,NULL,NULL);}
    gboolean ready=TRUE;
    if(!unchanged||!same_native_projects(poll->projects,*projects)){
        *registry=call(ui,request("config.list"),NULL);
        ready=native_publish(poll,*registry,*projects);
        if(!ready)poll->revision=latest;
    }
    Json *seen=json_object_new_object();
    gboolean ok=seen&&native_catalog_rows(seen,"projects",ui->projects,native_project_fields);
    json_object_put(poll->observed);
    poll->observed=ok?json_object_get(get(seen,"projects")):NULL;
    json_object_put(seen);
    poll->retrying=!ready;
    poll->check_after=(ready||retry)?now+2*G_USEC_PER_SEC:now;
    return ready;
}

static gboolean native_tick(gpointer context) {
    NativePoll *poll=context;
    LinuxClient *c=poll->client;
    if(!c->native_service||!c->window||c->busy||c->closing||c->pending_identity||c->native_dispatching)
        return G_SOURCE_CONTINUE;
    ChatUI *ui=state(c);
    if(ui->capture)return G_SOURCE_CONTINUE;
    c->native_dispatching=TRUE;
    Json *registry=NULL,*projects=NULL;
    char *raw=native_refresh_catalog(poll,ui,&registry,&projects)?dc_native_service_take(c->native_service):NULL;
    Json *work=raw?take_json(raw):NULL;
    if(!work){json_object_put(projects);json_object_put(registry);c->native_dispatching=FALSE;return G_SOURCE_CONTINUE;}
    const char *task=str(work,"id");
    if(!projects)projects=call(ui,request("projects.list"),NULL);
    if(!registry)registry=call(ui,request("config.list"),NULL);
    if(!native_publish(poll,registry,projects)){
        const char *why="Native catalog unavailable";
        dc_native_service_finish(c->native_service,task,"failed",why,strlen(why),0);
        json_object_put(projects);json_object_put(registry);json_object_put(work);
        c->native_dispatching=FALSE;return G_SOURCE_CONTINUE;
    }
    gboolean continuing=!strcmp(str(work,"operation"),"continue");
    gboolean followup=!strcmp(str(work,"operation"),"followup");
    const char *model=str(work,continuing?"bound_model_id":"model_id");
    const char *project=str(work,continuing?"bound_project_id":"project_id");
    const char *error=NULL;
    Json *binding=NULL;
    if(followup){
        Json *query=request("native.followup.basis");put(query,"chat",str(work,"target_chat_id"));
        binding=call(ui,query,NULL);
        if(!binding)error="Native chat is unavailable or needs review";
        else {
            model=str(binding,"model");project=str(binding,"project");
            put(work,"followup_basis",str(binding,"basis"));
        }
    }
    char *preferred=NULL;
    if(!continuing&&!followup&&!*model){preferred=copilot_settings_default_model(c);model=preferred?preferred:"";}
    Json *profile=lookup(get(registry,"models"),model),*p=lookup(projects,project);
    gboolean ask=!strcmp(str(work,"tools"),"ask");
    if(!error&&(!profile||(*project&&(!p||!flag(p,"available")))||(!p&&!strcmp(str(work,"ptc_only"),"true"))||
       (ask&&((p&&!strcmp(str(p,"policy"),"noTools"))||(!p&&strcmp(str(work,"origin"),"command"))))))
        error="Registered model or project unavailable";
    char *chat=NULL;
    if(!error&&!save_input(ui))error="Current draft could not be saved; review in GUI";
    if(!error&&(continuing||followup)){
        chat=g_strdup(str(work,followup?"target_chat_id":"chat_id"));
    }else if(!error){
        char *directory=p?g_strdup(str(p,"path")):g_build_filename(c->data_dir,"Chat Workspace",NULL);
        chat=g_uuid_string_random();
        g_mutex_lock(&c->lock);
        gboolean added=(p||g_mkdir_with_parents(directory,0700)==0)&&dc_add_chat_with_request_mode(c->store,chat,"外部任务",directory);
        g_mutex_unlock(&c->lock);
        g_free(directory);
        if(!added||!chat_prop(ui,chat,"model",json_object_new_string(model)))error="Native chat creation failed";
    }
    /* 任务绑定必须以本次读取为准。刷新或选择失败时禁止沿用窗口原先选中的聊天。 */
    if(!error&&!refresh_chat(ui))error="Could not refresh conversations; reload in GUI";
    if(!error){
        Json *row=lookup(ui->chats,chat);
        if(!row||strcmp(str(row,"model"),model)||strcmp(str(row,"project"),project)||
           continuing!=flag(row,"active")||!select_chat(ui,chat))
            error="Bound native chat unavailable; review in GUI";
    }
    if(!error && !dc_native_service_bind(c->native_service,task,chat,model,project))
        error="Native durable task binding failed";
    if(!error){
        put(work,"chat_id",chat);
        dc_native_service_progress(c->native_service,task,"waiting_credential");
        start_run(ui,continuing,NULL,work);
        if(!c->busy)error="Native run was not admitted; review model and credentials in GUI";
    }
    if(error)dc_native_service_finish(c->native_service,task,"failed",error,strlen(error),0);
    g_free(preferred);g_free(chat);json_object_put(binding);json_object_put(work);
    json_object_put(projects);json_object_put(registry);c->native_dispatching=FALSE;
    return G_SOURCE_CONTINUE;
}
/* 只在 GTK 主线程读取当前聊天和界面状态。任务占用写连接时直接拒绝，不能推迟到下一轮。 */
static gboolean native_owner_tick(gpointer context){
    NativePoll *poll=context;
    LinuxClient *c=poll->client;
    ChatUI *ui=c->window?state(c):NULL;
    gboolean idle=ui&&c->chat_id&&!ui->capture&&!c->busy&&!c->closing&&!c->transition&&
        !c->pending_identity&&!c->native_dispatching&&!c->approval&&!g_atomic_int_get(&c->native_finishing);
    gboolean locked=idle&&g_mutex_trylock(&c->lock);
    int cleared=dc_owner_shell_poll(c->native_service,c->store,c->identity_id,locked?c->chat_id:"");
    if(locked)g_mutex_unlock(&c->lock);
    if(cleared)sync_shell_preference(ui,lookup(ui->chats,c->chat_id));
    return native_tick(context);
}
void copilot_native_start(LinuxClient *c) {
    if(c->native_service)return;
    c->native_service=dc_native_service_open_modes(c->data_dir,c->enable_mcp,1);
    if(c->native_service&&!dc_native_service_set_inbox(c->native_service,c->store,dc_desktop_command_inbox)){
        dc_native_service_close(c->native_service);c->native_service=NULL;
    }
    if(!c->native_service){copilot_status(c,"无法启动本机 Command 服务，请检查身份目录权限与服务占用。");return;}
    NativePoll *poll=g_new0(NativePoll,1);
    poll->client=c;
    c->native_timer=g_timeout_add_full(G_PRIORITY_DEFAULT,150,native_owner_tick,poll,native_poll_free);
}
void copilot_native_stop(LinuxClient *c) {
    if(c->native_timer){g_source_remove(c->native_timer);c->native_timer=0;}
    if(c->native_service){dc_native_service_close(c->native_service);c->native_service=NULL;}
}
static void project_new_chat(GtkButton *b, ChatUI *ui) {
    (void)b;
    create_chat(ui, ui->client->project_id);
}
static void go_tools(GtkButton *b, ChatUI *ui) {
    (void)b;
    copilot_show(ui->client, "tools");
}
static char *choose_dir(ChatUI *ui, const char *purpose, const char *current) {
    GtkWidget *d =
        gtk_file_chooser_dialog_new(purpose, ui->client->window, GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
                                    "取消", GTK_RESPONSE_CANCEL, "选择目录", GTK_RESPONSE_ACCEPT, NULL);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(d), TRUE);
    if (current && *current)
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), current);
    char *path = NULL;
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT)
        path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
    gtk_widget_destroy(d);
    return path;
}
static gboolean chat_dialog_current(LinuxClient *c, GtkWindow *owner, const char *id) {
    return c->window == owner && !c->busy && !c->closing && !c->transition && !g_strcmp0(c->chat_id, id);
}
static void rebind(ChatUI *ui, gboolean clear) {
    LinuxClient *c = ui->client;
    Json *row = lookup(ui->chats, c->chat_id);
    if (!row || c->busy || flag(row, "active") ||
        (clear && (*str(row, "project") || !*str(row, "workspace"))))
        return;
    if(!save_input(ui))return;
    g_autofree char *id = g_strdup(c->chat_id);
    g_autoptr(GtkWindow) owner = g_object_ref(c->window);
    g_autofree char *path = clear ? g_strdup("") :
        choose_dir(ui, "选择本对话的工作目录", str(row, "workspace"));
    if (!path || !chat_dialog_current(c, owner, id))
        return;
    Json *q = request("chats.workspace.preview");
    put(q, "chat", id);
    put(q, "path", path);
    Json *plan = call(ui, q, NULL);
    if (!plan)
        return;
    if (!flag(plan, "canApply"))
        copilot_status(ui->client, "当前目录绑定不能变更。请检查是否仍有待恢复回合。");
    else if (ui_confirm(c, clear ? "清除这段对话的工作区？" : "关联这段对话的工作目录？",
                        clear ? "清除后可以继续聊天，目录文件与聊天记录会保留。" : str(plan, "path"),
                        clear ? "确认清除" : "确认关联") &&
             chat_dialog_current(c, owner, id)) {
        const char *keys[] = {
            "chat",        "path", "device", "inode", "project", "bindingRevision", "projectRevision",
            "historyHash", NULL};
        Json *apply = request("chats.workspace.apply");
        for (int i = 0; keys[i]; i++)
            json_object_object_add(apply, keys[i], json_object_get(get(plan, keys[i])));
        gboolean ok = FALSE;
        json_object_put(call(ui, apply, &ok));
        if (ok)
            copilot_chat_refresh(c);
    }
    json_object_put(plan);
}
static void workspace_change(GtkButton *b, ChatUI *ui) {
    (void)b;
    rebind(ui, FALSE);
}
static void workspace_clear(GtkButton *b, ChatUI *ui) {
    (void)b;
    rebind(ui, TRUE);
}
static void chat_manage(GtkButton *b, ChatUI *ui) {
    (void)b;
    LinuxClient *c = ui->client;
    if (c->busy)
        return;
    Json *row = lookup(ui->chats, c->chat_id);
    if (!row)
        return;
    g_autofree char *id = g_strdup(c->chat_id);
    g_autoptr(GtkWindow) owner = g_object_ref(c->window);
    GtkWidget *d = gtk_dialog_new_with_buttons("对话设置", c->window,
                                               GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "关闭",
                                               GTK_RESPONSE_CANCEL, "保存名称", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d)), *name = gtk_entry_new();
    set_margins(area, 16);
    gtk_entry_set_text(GTK_ENTRY(name), str(row, "title"));
    gtk_box_pack_start(GTK_BOX(area), name, FALSE, FALSE, 5);
    gtk_box_pack_start(GTK_BOX(area), ui_label(workspace_unbound(row) ? "未设置工作区" : str(row, "workspace")),
                       FALSE, FALSE, 5);
    gtk_dialog_add_button(GTK_DIALOG(d), flag(row, "archived") ? "取消归档" : "归档", 1);
    gtk_dialog_add_button(GTK_DIALOG(d), flag(row, "pinned") ? "取消置顶" : "置顶", 2);
    gtk_dialog_add_button(GTK_DIALOG(d), "重新关联目录…", 3);
    gtk_dialog_add_button(GTK_DIALOG(d), "删除…", 4);
    gtk_widget_show_all(d);
    int answer = gtk_dialog_run(GTK_DIALOG(d));
    char *title = g_strdup(gtk_entry_get_text(GTK_ENTRY(name)));
    gtk_widget_destroy(d);
    if (!chat_dialog_current(c, owner, id) || !(row = lookup(ui->chats, id))) {
        g_free(title);
        return;
    }
    if (answer == GTK_RESPONSE_ACCEPT) {
        g_mutex_lock(&c->lock);
        int ok = dc_rename_chat(c->store, c->chat_id, title);
        g_mutex_unlock(&c->lock);
        if (!ok)
            copilot_status(c, "名称无效或保存失败。");
    }
    if (answer == 1 || answer == 2) {
        const char *f = answer == 1 ? "archived" : "pinned";
        chat_prop(ui, c->chat_id, f, json_object_new_boolean(!flag(row, f)));
    }
    if (answer == 3) {
        g_free(title);
        rebind(ui, FALSE);
        return;
    }
    if (answer == 4 && ui_confirm(ui->client, "删除这段聊天及其缓存？",
                                  "对话、工具记录与检索缓存将清理。项目文件保留。", "删除并清理") &&
        chat_dialog_current(c, owner, id)) {
        if(!save_input(ui)){g_free(title);return;}
        g_mutex_lock(&c->lock);
        int ok = dc_delete_chat(c->store, c->chat_id);
        g_mutex_unlock(&c->lock);
        if (ok) {
            replace(&c->chat_id, "");
            replace(&ui->draft_for, "");
        } else
            copilot_status(c, "聊天无法删除。请先处理未完成回合。");
    }
    g_free(title);
    if (chat_dialog_current(c, owner, c->chat_id))
        copilot_chat_refresh(c);
}
static void choose_project(GtkButton *b, ChatUI *ui) {
    const char *id = g_object_get_data(G_OBJECT(b), "item-id");
    replace(&ui->client->project_id, id);
    replace(&ui->file_dir, "");
    render_project(ui);gtk_stack_set_visible_child_name(GTK_STACK(ui->project_page),"home");
}
static void choose_project_chat(GtkButton *b, ChatUI *ui) {
    const char *id = g_object_get_data(G_OBJECT(b), "item-id");
    select_chat(ui, id);
}
static void named_item(GtkWidget *list, const char *title, const char *id, GCallback cb, ChatUI *ui) {
    GtkWidget *b = ui_button(list, title, cb, ui);
    gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
    gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(b)), GTK_ALIGN_START);
    g_object_set_data_full(G_OBJECT(b), "item-id", g_strdup(id), g_free);
}
static void file_clicked(GtkButton *b, ChatUI *ui);
static gboolean pinned(Json *project, const char *path) {
    Json *items = get(project, "context");
    if (!json_object_is_type(items, json_type_array))
        return FALSE;
    for (size_t i = 0; i < (size_t)json_object_array_length(items); i++)
        if (!g_strcmp0(json_object_get_string(json_object_array_get_idx(items, i)), path))
            return TRUE;
    return FALSE;
}
static void save_reference(ChatUI *ui, Json *project, const char *path, const char *hash) {
    Json *r = request("projects.update"), *paths = json_object_new_array(),
         *existing = get(project, "context");
    const char *fields[] = {"id", "name", "path", "revision", "instructions", "model", "policy", NULL};
    for (guint i = 0; fields[i]; i++)
        json_object_object_add(r, fields[i], json_object_get(get(project, fields[i])));
    for (size_t i = 0; i < (size_t)json_object_array_length(existing); i++) {
        Json *v = json_object_array_get_idx(existing, i);
        if (hash || strcmp(path, json_object_get_string(v)))
            json_object_array_add(paths, json_object_get(v));
    }
    if (hash) {
        if (!pinned(project, path))
            json_object_array_add(paths, json_object_new_string(path));
        Json *versions = json_object_new_object();
        put(versions, path, hash);
        json_object_object_add(r, "contextVersions", versions);
    }
    json_object_object_add(r, "context", paths);
    gboolean ok;
    json_object_put(call(ui, r, &ok));
    if (ok) {
        g_hash_table_remove(ui->references, path);
        copilot_chat_refresh(ui->client);
    }
}
static void reference_remove(GtkButton *b, ChatUI *ui) {
    const char *path = g_object_get_data(G_OBJECT(b), "item-id");
    Json *p = lookup(ui->projects, ui->client->project_id);
    if (p && !ui->client->busy)
        save_reference(ui, p, path, NULL);
}
static void refresh_project(GtkButton *b, ChatUI *ui) {
    (void)b;
    render_project(ui);
}
static void list_references(ChatUI *ui, Json *p) {
    ui_clear(ui->project_references);
    if (!p)
        return;
    Json *req = request("files.references");
    put(req, "project", str(p, "id"));
    Json *items = call(ui, req, NULL);
    for (size_t i = 0;
         json_object_is_type(items, json_type_array) && i < (size_t)json_object_array_length(items); i++) {
        Json *f = json_object_array_get_idx(items, i);
        const char *path = str(f, "path"), *status = str(f, "state");
        const char *hint = !strcmp(status, "current")       ? "已确认版本"
                           : !strcmp(status, "changed")     ? "文件已变更，预览后确认新版本"
                           : !strcmp(status, "unavailable") ? "文件不可用"
                                                            : "尚未确认当前版本";
        GtkWidget *row = ui_row(ui->project_references, path, hint);
        GtkWidget *open = ui_button(row, "预览", G_CALLBACK(file_clicked), ui);
        g_object_set_data_full(G_OBJECT(open), "item-id", g_strdup(path), g_free);
        gtk_widget_set_sensitive(open, *str(f, "currentSHA") != 0);
        GtkWidget *remove = ui_button(row, "移除固定", G_CALLBACK(reference_remove), ui);
        g_object_set_data_full(G_OBJECT(remove), "item-id", g_strdup(path), g_free);
    }
    if (json_object_is_type(items, json_type_array) && !json_object_array_length(items))
        gtk_box_pack_start(GTK_BOX(ui->project_references),
                           ui_label("还没有固定资料。可以从项目文件的预览中固定资料。"), FALSE, FALSE, 0);
    json_object_put(items);
    gtk_widget_show_all(ui->project_references);
}
static void turn_references(GtkButton *b, ChatUI *ui) {
    (void)b;
    LinuxClient *c = ui->client;
    if (c->busy)
        return;
    Json *p = lookup(ui->projects, c->project_id);
    if (!p)
        return;
    Json *r = request("files.references");
    put(r, "project", c->project_id);
    put(r, "chat", c->chat_id);
    Json *items = call(ui, r, NULL);
    if (!items)
        return;
    GtkWidget *d = gtk_dialog_new_with_buttons("本轮项目资料", c->window,
                                               GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "取消",
                                               GTK_RESPONSE_CANCEL, "应用选择", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d)),
              *rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(area), 12);
    gtk_box_pack_start(GTK_BOX(area), ui_label("选择本轮使用的文件。发送时将检查文件版本。"), FALSE, FALSE,
                       4);
    GtkWidget *view = scroll(rows);
    gtk_widget_set_size_request(view, 350, 180);
    gtk_box_pack_start(GTK_BOX(area), view, TRUE, TRUE, 0);
    for (size_t i = 0; i < (size_t)json_object_array_length(items); i++) {
        Json *f = json_object_array_get_idx(items, i);
        const char *path = str(f, "path"), *sha = str(f, "currentSHA");
        GtkWidget *toggle = gtk_check_button_new_with_label(path);
        gboolean available = !strcmp(str(f, "state"), "current") && *sha;
        gtk_widget_set_sensitive(toggle, available);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(toggle),
                                     available &&
                                         !g_strcmp0(g_hash_table_lookup(ui->references, path), sha));
        gtk_widget_set_tooltip_text(toggle, available ? NULL : "请在项目的上下文页预览并确认文件版本。");
        gtk_box_pack_start(GTK_BOX(rows), toggle, FALSE, FALSE, 0);
    }
    if (!json_object_array_length(items))
        gtk_box_pack_start(GTK_BOX(rows), ui_label("请先在项目文件预览中固定资料。"), FALSE, FALSE, 0);
    gtk_widget_show_all(d);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        GList *children = gtk_container_get_children(GTK_CONTAINER(rows)), *node = children;
        g_hash_table_remove_all(ui->references);
        for (size_t i = 0; i < (size_t)json_object_array_length(items); i++, node = node->next) {
            Json *f = json_object_array_get_idx(items, i);
            if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(node->data)))
                g_hash_table_insert(ui->references, g_strdup(str(f, "path")),
                                    g_strdup(str(f, "currentSHA")));
        }
        g_list_free(children);
    }
    gtk_widget_destroy(d);
    json_object_put(items);
}
static Json *reference_selection(ChatUI *ui) {
    Json *selection = json_object_new_array();
    GList *names = g_hash_table_get_keys(ui->references);
    names = g_list_sort(names, (GCompareFunc)g_strcmp0);
    for (GList *it = names; it; it = it->next) {
        Json *item = json_object_new_object();
        put(item, "path", it->data);
        put(item, "sha256", g_hash_table_lookup(ui->references, it->data));
        json_object_array_add(selection, item);
    }
    g_list_free(names);
    return selection;
}

static void render_files(ChatUI *ui, Json *p) {
    ui_clear(ui->project_files);
    gtk_label_set_text(GTK_LABEL(ui->file_path),
                       ui->file_dir && *ui->file_dir ? ui->file_dir : "项目根目录");
    if (!p || !flag(p, "available"))
        return;
    if (ui->file_dir && *ui->file_dir) {
        char *parent = g_path_get_dirname(ui->file_dir);
        named_item(ui->project_files, "↑ 上一级", !strcmp(parent, ".") ? "" : parent,
                   G_CALLBACK(file_clicked), ui);
        GList *children = gtk_container_get_children(GTK_CONTAINER(ui->project_files));
        g_object_set_data(G_OBJECT(children->data), "is-directory", GINT_TO_POINTER(1));
        g_list_free(children);
        g_free(parent);
    }
    Json *r = request("files.list");
    put(r, "project", str(p, "id"));
    put(r, "path", ui->file_dir);
    Json *entries = call(ui, r, NULL);
    if (!json_object_is_type(entries, json_type_array)) {
        json_object_put(entries);
        return;
    }
    for (size_t i = 0; i < (size_t)json_object_array_length(entries); i++) {
        Json *f = json_object_array_get_idx(entries, i);
        gboolean directory = flag(f, "directory");
        char *name = g_strdup_printf("%s%s", directory ? "▸ " : "", str(f, "name"));
        GtkWidget *b = ui_button(ui->project_files, name, G_CALLBACK(file_clicked), ui);
        g_free(name);
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(b)), GTK_ALIGN_START);
        g_object_set_data_full(G_OBJECT(b), "item-id", g_strdup(str(f, "path")), g_free);
        g_object_set_data(G_OBJECT(b), "is-directory", GINT_TO_POINTER(directory));
    }
    json_object_put(entries);
    gtk_widget_show_all(ui->project_files);
}
static void file_clicked(GtkButton *b, ChatUI *ui) {
    if (ui->client->busy)
        return;
    const char *path = g_object_get_data(G_OBJECT(b), "item-id");
    Json *p = lookup(ui->projects, ui->client->project_id);
    if (!p)
        return;
    if (g_object_get_data(G_OBJECT(b), "is-directory")) {
        replace(&ui->file_dir, path);
        render_files(ui, p);
        return;
    }
    Json *r = request("files.read");
    put(r, "project", str(p, "id"));
    put(r, "path", path);
    Json *doc = call(ui, r, NULL);
    if (!doc)
        return;
    GtkWidget *d = gtk_dialog_new_with_buttons(path, ui->client->window,
                                               GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "关闭",
                                               GTK_RESPONSE_CLOSE, NULL);
    gtk_window_set_default_size(GTK_WINDOW(d), 680, 500);
    GtkWidget *v = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(v), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(v), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(v), TRUE);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(v)), str(doc, "text"), -1);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))), scroll(v), TRUE, TRUE, 0);
    gtk_dialog_add_button(GTK_DIALOG(d), pinned(p, path) ? "确认当前版本" : "固定到项目上下文",
                          GTK_RESPONSE_APPLY);
    gtk_widget_show_all(d);
    int selected = gtk_dialog_run(GTK_DIALOG(d));
    if (selected == GTK_RESPONSE_APPLY) {
        char *chosen = g_strdup(path);
        save_reference(ui, p, chosen, str(doc, "sha256"));
        g_free(chosen);
    }
    gtk_widget_destroy(d);
    json_object_put(doc);
}
static void render_project(ChatUI *ui) {
    if (!ui->project_page || ui->client->busy)
        return;
    ui_clear(ui->project_list);
    ui_clear(ui->project_chats);
    Json *p = lookup(ui->projects, ui->client->project_id);
    if (json_object_is_type(ui->projects, json_type_array))
        for (size_t i = 0; i < (size_t)json_object_array_length(ui->projects); i++) {
            Json *v = json_object_array_get_idx(ui->projects, i);
            GtkWidget *button=gtk_button_new(),*card=gtk_box_new(GTK_ORIENTATION_VERTICAL,14),*heading=ui_label(str(v,"name")),*path=ui_label(str(v,"path"));gtk_widget_set_name(button,str(v,"name"));atk_object_set_name(gtk_widget_get_accessible(button),str(v,"name"));gtk_style_context_add_class(gtk_widget_get_style_context(button),"mac-project-card");gtk_style_context_add_class(gtk_widget_get_style_context(heading),"mac-section-heading");gtk_style_context_add_class(gtk_widget_get_style_context(path),"dim-label");gtk_label_set_line_wrap(GTK_LABEL(path),TRUE);gtk_label_set_max_width_chars(GTK_LABEL(path),42);gtk_label_set_lines(GTK_LABEL(path),2);gtk_label_set_ellipsize(GTK_LABEL(path),PANGO_ELLIPSIZE_MIDDLE);gtk_box_pack_start(GTK_BOX(card),gtk_image_new_from_icon_name("folder-symbolic",GTK_ICON_SIZE_LARGE_TOOLBAR),FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(card),heading,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(card),path,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(card),ui_label("打开项目  →"),FALSE,FALSE,0);gtk_container_add(GTK_CONTAINER(button),card);gtk_widget_set_size_request(button,350,155);g_object_set_data_full(G_OBJECT(button),"item-id",g_strdup(str(v,"id")),g_free);char *search=g_strconcat(str(v,"name")," ",str(v,"path"),NULL);g_object_set_data_full(G_OBJECT(button),"presentation.project.search",g_utf8_casefold(search,-1),g_free);g_free(search);g_signal_connect(button,"clicked",G_CALLBACK(choose_project),ui);gtk_flow_box_insert(GTK_FLOW_BOX(ui->project_list),button,-1);
        }
    gtk_label_set_text(GTK_LABEL(ui->project_name), p ? str(p, "name") : "项目");
    gtk_label_set_text(GTK_LABEL(ui->project_path),
                       p ? str(p, "path") : "选择项目或添加一个已有的本地目录。");
    gtk_widget_set_sensitive(ui->project_actions, p != NULL);
    int count = 0;
    if (p && json_object_is_type(ui->chats, json_type_array))
        for (size_t i = 0; i < (size_t)json_object_array_length(ui->chats); i++) {
            Json *c = json_object_array_get_idx(ui->chats, i);
            if (!strcmp(str(c, "project"), str(p, "id")) && !flag(c, "archived")) {
                named_item(ui->project_chats, str(c, "title"), str(c, "id"),
                           G_CALLBACK(choose_project_chat), ui);
                count++;
            }
        }
    if (!count)
        gtk_box_pack_start(GTK_BOX(ui->project_chats), ui_label("这个项目还没有聊天。"), FALSE, FALSE, 8);
    render_files(ui, p);
    list_references(ui, p);
    gtk_widget_show_all(ui->project_list);
    gtk_widget_show_all(ui->project_chats);
}
static void project_browse(GtkButton *b, ChatUI *ui) {
    GtkWidget *entry = g_object_get_data(G_OBJECT(b), "path-entry");
    char *path = choose_dir(ui, "选择项目文件夹", gtk_entry_get_text(GTK_ENTRY(entry)));
    if (path) {
        gtk_entry_set_text(GTK_ENTRY(entry), path);
        g_free(path);
    }
}
static GtkWidget *edit_field(GtkWidget *area, const char *caption, const char *value) {
    gtk_box_pack_start(GTK_BOX(area), ui_label(caption), FALSE, FALSE, 3);
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(e), value ? value : "");
    gtk_box_pack_start(GTK_BOX(area), e, FALSE, FALSE, 2);
    return e;
}
static void project_editor(GtkButton *source, ChatUI *ui) {
    LinuxClient *c = ui->client;
    if (c->busy)
        return;
    Json *p = g_object_get_data(G_OBJECT(source), "existing") ? lookup(ui->projects, c->project_id) : NULL;
    char *new_dir = p ? NULL : choose_dir(ui, "添加本地项目", NULL);
    if (!p && !new_dir)
        return;
    char *name = p ? g_strdup(str(p, "name")) : g_path_get_basename(new_dir);
    GtkWidget *d = gtk_dialog_new_with_buttons(p ? "项目属性" : "添加项目", c->window,
                                               GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "取消",
                                               GTK_RESPONSE_CANCEL, "保存", GTK_RESPONSE_ACCEPT, NULL);
    gtk_window_set_default_size(GTK_WINDOW(d), 520, -1);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
    set_margins(area, 16);
    GtkWidget *title = edit_field(area, "项目名称", name),
              *dir = edit_field(area, "工作目录", p ? str(p, "path") : new_dir);
    GtkWidget *browse = ui_button(area, "选择目录…", G_CALLBACK(project_browse), ui);
    g_object_set_data(G_OBJECT(browse), "path-entry", dir);
    gtk_box_pack_start(GTK_BOX(area), ui_label("项目指令"), FALSE, FALSE, 4);
    GtkWidget *ins = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(ins), GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(ins)), str(p, "instructions"), -1);
    GtkWidget *sw = scroll(ins);
    gtk_widget_set_size_request(sw, -1, 72);
    gtk_box_pack_start(GTK_BOX(area), sw, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(area), ui_label("工具权限"), FALSE, FALSE, 4);
    GtkWidget *policy = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(policy), "ask", "修改文件和执行命令时请求授权");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(policy), "readOnly", "只读工具");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(policy), "noTools", "关闭项目工具");
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(policy), p ? str(p, "policy") : "ask");
    gtk_box_pack_start(GTK_BOX(area), policy, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(area), ui_label("新建项目聊天的默认模型"), FALSE, FALSE, 4);
    GtkWidget *models = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(models), "", "使用默认模型");
    Json *registry = call(ui, request("config.list"), NULL), *list = get(registry, "models");
    if (json_object_is_type(list, json_type_array))
        for (size_t i = 0; i < (size_t)json_object_array_length(list); i++) {
            Json *m = json_object_array_get_idx(list, i);
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(models), str(m, "id"), str(m, "name"));
        }
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(models), str(p, "model"));
    gtk_box_pack_start(GTK_BOX(area), models, FALSE, FALSE, 4);
    json_object_put(registry);
    gtk_widget_show_all(d);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        char *id = p ? g_strdup(str(p, "id")) : g_uuid_string_random(), *instructions = buffer_text(ins);
        const char *path = gtk_entry_get_text(GTK_ENTRY(dir));
        gboolean moved = p && (strcmp(path, str(p, "path")) || !flag(p, "available"));
        if (!moved || ui_confirm(ui->client, "确认更新项目目录绑定？", path, "关联目录")) {
            Json *r = request(p ? "projects.update" : "projects.create");
            put(r, "id", id);
            put(r, "name", gtk_entry_get_text(GTK_ENTRY(title)));
            put(r, "instructions", instructions);
            put(r, "path", path);
            put(r, "model", gtk_combo_box_get_active_id(GTK_COMBO_BOX(models)));
            put(r, "policy", gtk_combo_box_get_active_id(GTK_COMBO_BOX(policy)));
            json_object_object_add(r, "context",
                                   p ? json_object_get(get(p, "context")) : json_object_new_array());
            if (p)
                json_object_object_add(r, "revision", json_object_get(get(p, "revision")));
            if (moved)
                json_object_object_add(r, "relink", json_object_new_boolean(TRUE));
            gboolean ok;
            json_object_put(call(ui, r, &ok));
            if (ok) {
                replace(&c->project_id, id);
                replace(&ui->file_dir, "");
            }
        }
        g_free(id);
        g_free(instructions);
    }
    gtk_widget_destroy(d);
    g_free(new_dir);
    g_free(name);
    copilot_chat_refresh(c);
}
static void project_remove(GtkButton *b, ChatUI *ui) {
    (void)b;
    Json *p = lookup(ui->projects, ui->client->project_id);
    if (!p || ui->client->busy)
        return;
    if (!ui_confirm(ui->client, "从项目列表中移除？", "已有对话保留在普通聊天。磁盘中的项目文件不变。",
                    "移除项目"))
        return;
    Json *r = request("projects.remove");
    put(r, "id", str(p, "id"));
    put(r, "mode", "keep");
    json_object_object_add(r, "revision", json_object_get(get(p, "revision")));
    gboolean ok;
    json_object_put(call(ui, r, &ok));
    if (ok) {
        replace(&ui->client->project_id, "");
        replace(&ui->file_dir, "");
    }
    copilot_chat_refresh(ui->client);
}
/* Menu actions resolve their captured identity/id again; never mutate the row
 * currently selected after a different row was right-clicked. */
static void context_activate(GtkMenuItem *item,ChatUI *ui){
 LinuxClient *c=ui->client;const char *directory=g_object_get_data(G_OBJECT(item),"directory"),*id=g_object_get_data(G_OBJECT(item),"id"),*op=g_object_get_data(G_OBJECT(item),"op"),*arg=g_object_get_data(G_OBJECT(item),"arg");
 gboolean revoke=!strcmp(op,"permissions.paths.revoke");
 if((c->busy&&!revoke)||g_strcmp0(directory,c->data_dir))return;
 Json *row=lookup(!strncmp(op,"project.",8)?ui->projects:ui->chats,id);if(!row)return;
 if(revoke){
  copilot_status(c,dc_revoke_temporary_paths(c->store,id)?"已撤销临时路径授权。":"无法撤销临时路径授权。");
  return;
 }
 if(!strncmp(op,"project.",8)){
  char *previous_project=g_strdup(c->project_id);
  replace(&c->project_id,id);replace(&ui->file_dir,"");
  if(!strcmp(op,"project.home")){copilot_show(c,"projects");render_project(ui);}
  else if(!strcmp(op,"project.edit")){GtkWidget *proxy=gtk_button_new();g_object_ref_sink(proxy);g_object_set_data(G_OBJECT(proxy),"existing",GINT_TO_POINTER(1));project_editor(GTK_BUTTON(proxy),ui);gtk_widget_destroy(proxy);g_object_unref(proxy);}
  else if(!strcmp(op,"project.remove"))project_remove(NULL,ui);
  else if(!strcmp(op,"project.reveal")){gchar *uri=g_filename_to_uri(str(row,"path"),NULL,NULL);if(uri){GError *error=NULL;if(!g_app_info_launch_default_for_uri(uri,NULL,&error)){copilot_status(c,"无法打开文件管理器，请检查系统关联。");g_clear_error(&error);}g_free(uri);}}
  if(strcmp(op,"project.home")){replace(&c->project_id,!strcmp(op,"project.remove")&&!g_strcmp0(previous_project,id)&&!lookup(ui->projects,id)?"":previous_project);render_project(ui);}
  g_free(previous_project);
 }else if(!strcmp(op,"rename")){char *title=ui_prompt(c,"重命名聊天",str(row,"title"),FALSE);if(title){g_mutex_lock(&c->lock);int ok=dc_rename_chat(c->store,id,title);g_mutex_unlock(&c->lock);if(!ok)copilot_status(c,"名称无效或聊天正在使用。");g_free(title);copilot_chat_refresh(c);}}
 else if(!strcmp(op,"pinned")||!strcmp(op,"archived")) {chat_prop(ui,id,op,json_object_new_boolean(!flag(row,op)));copilot_chat_refresh(c);}
 else if(!strcmp(op,"move")){chat_prop(ui,id,"project",json_object_new_string(arg?arg:""));copilot_chat_refresh(c);}
 else if(!strcmp(op,"delete")&&ui_confirm(c,"删除聊天？","删除正文与本机记录；项目文件保留。","删除聊天")){if(!save_input(ui))return;g_mutex_lock(&c->lock);int ok=dc_delete_chat(c->store,id);g_mutex_unlock(&c->lock);if(ok&&!g_strcmp0(c->chat_id,id)){replace(&c->chat_id,"");replace(&ui->draft_for,"");}if(!ok)copilot_status(c,"聊天无法删除，请先处理未完成回合。");copilot_chat_refresh(c);}
}
static GtkWidget *context_item(GtkWidget *menu,ChatUI *ui,const char *title,const char *id,const char *op,const char *arg){
 GtkWidget *item=gtk_menu_item_new_with_label(title);gtk_menu_shell_append(GTK_MENU_SHELL(menu),item);g_object_set_data_full(G_OBJECT(item),"directory",g_strdup(ui->client->data_dir),g_free);g_object_set_data_full(G_OBJECT(item),"id",g_strdup(id),g_free);g_object_set_data_full(G_OBJECT(item),"op",g_strdup(op),g_free);g_object_set_data_full(G_OBJECT(item),"arg",g_strdup(arg),g_free);gtk_widget_set_sensitive(item,!ui->client->busy);g_signal_connect(item,"activate",G_CALLBACK(context_activate),ui);return item;
}
static gboolean tree_context(GtkWidget *tree,GdkEventButton *event,ChatUI *ui){
 if(event->type!=GDK_BUTTON_PRESS||event->button!=3)return FALSE;
 GtkTreePath *path=NULL;if(!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(tree),(gint)event->x,(gint)event->y,&path,NULL,NULL,NULL))return FALSE;
 GtkTreeModel *model=gtk_tree_view_get_model(GTK_TREE_VIEW(tree));GtkTreeIter iter;gint kind;gchar *id=NULL;
 if(!gtk_tree_model_get_iter(model,&iter,path)){gtk_tree_path_free(path);return FALSE;}gtk_tree_path_free(path);gtk_tree_model_get(model,&iter,KIND,&kind,ID,&id,-1);
 Json *row=lookup(kind==PROJECT?ui->projects:ui->chats,id);if(!row||(kind!=PROJECT&&kind!=CHAT)){g_free(id);return FALSE;}
 GtkWidget *menu=gtk_menu_new();gtk_menu_attach_to_widget(GTK_MENU(menu),tree,NULL);
 if(kind==PROJECT){context_item(menu,ui,"项目主页",id,"project.home",NULL);context_item(menu,ui,"项目属性…",id,"project.edit",NULL);context_item(menu,ui,"在文件管理器中显示",id,"project.reveal",NULL);context_item(menu,ui,"移除项目…",id,"project.remove",NULL);}
 else{context_item(menu,ui,"重命名…",id,"rename",NULL);context_item(menu,ui,flag(row,"pinned")?"取消置顶":"置顶",id,"pinned",NULL);context_item(menu,ui,flag(row,"archived")?"取消归档":"归档",id,"archived",NULL);GtkWidget *move=gtk_menu_item_new_with_label("移动到"),*dest=gtk_menu_new();gtk_menu_item_set_submenu(GTK_MENU_ITEM(move),dest);gtk_menu_shell_append(GTK_MENU_SHELL(menu),move);context_item(dest,ui,"普通聊天",id,"move","");for(size_t i=0;i<json_object_array_length(ui->projects);i++){Json *p=json_object_array_get_idx(ui->projects,i);GtkWidget *entry=context_item(dest,ui,str(p,"name"),id,"move",str(p,"id"));gtk_widget_set_sensitive(entry,!ui->client->busy&&flag(p,"available")&&strcmp(str(row,"project"),str(p,"id")));}context_item(menu,ui,"删除聊天…",id,"delete",NULL);}
 if(kind==CHAT&&workspace_unbound(row)){
  GtkWidget *revoke=context_item(menu,ui,"撤销临时路径授权",id,"permissions.paths.revoke",NULL);
  gtk_widget_set_sensitive(revoke,TRUE);
 }
 g_free(id);g_signal_connect_swapped(menu,"selection-done",G_CALLBACK(gtk_widget_destroy),menu);gtk_widget_show_all(menu);gtk_menu_popup_at_pointer(GTK_MENU(menu),(GdkEvent*)event);return TRUE;
}

static void go_projects(GtkButton *b, ChatUI *ui) {
    (void)b;
    if (!ui->client->busy)
        copilot_show(ui->client, "project-list");
}

static gboolean section_hover(GtkWidget *source,GdkEventCrossing *e,gpointer raw){
    (void)source;GtkWidget *header=GTK_WIDGET(raw),*actions=g_object_get_data(G_OBJECT(header),"actions"),*top=gtk_widget_get_toplevel(header);
    gint x=0,y=0,origin_x=0,origin_y=0;
    if(!gtk_widget_get_window(top)||!gtk_widget_translate_coordinates(header,top,0,0,&x,&y))return FALSE;
    gdk_window_get_origin(gtk_widget_get_window(top),&origin_x,&origin_y);
    gboolean in=e->x_root>=origin_x+x&&e->x_root<origin_x+x+gtk_widget_get_allocated_width(header)&&e->y_root>=origin_y+y&&e->y_root<origin_y+y+gtk_widget_get_allocated_height(header);
    g_object_set_data(G_OBJECT(header),"hovering",GINT_TO_POINTER(in));
    GtkWidget *focus=gtk_container_get_focus_child(GTK_CONTAINER(actions));gtk_widget_set_opacity(actions,in||focus?1.0:0.0);return FALSE;
}
static gboolean section_focus(GtkWidget *button,GdkEventFocus *e,gpointer header){
    (void)button;GtkWidget *actions=g_object_get_data(G_OBJECT(header),"actions");gboolean hovered=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(header),"hovering"));gtk_widget_set_opacity(actions,e->in||hovered?1.0:0.0);return FALSE;
}
/* 面向普通用户的上下文数量缩写：1.2k / 65.5k / 1.0M，便于信息窗阅读。 */
static gchar *context_short(int64_t value){
    if(value>=1000000){
        char buf[32];snprintf(buf,sizeof buf,"%.1f",(double)value/1000000.0);
        size_t n=strlen(buf);if(n>2&&!strcmp(buf+n-2,".0"))buf[n-2]=0;
        return g_strdup_printf("%sM",buf);
    }
    if(value>=1000){
        char buf[32];snprintf(buf,sizeof buf,"%.1f",(double)value/1000.0);
        size_t n=strlen(buf);if(n>2&&!strcmp(buf+n-2,".0"))buf[n-2]=0;
        return g_strdup_printf("%sk",buf);
    }
    return g_strdup_printf("%" G_GINT64_FORMAT,(gint64)value);
}
static void context_usage_clicked(GtkButton *button,ChatUI *ui){
    (void)button;
    if(!ui->client->chat_id||!*ui->client->chat_id){
        ui_detail(ui->client,"上下文占用","请先选择或开始一个对话。");return;
    }
    Json *q=request("context.usage");put(q,"chat",ui->client->chat_id);
    Json *data=ui_call(ui->client,UI_READ,q);
    if(!data)return;
    GString *text=g_string_new(NULL);
    if(!flag(data,"available")){
        const char *reason=str(data,"reason");
        g_string_append(text,reason&&*reason?reason:"当前对话暂不可计量。");
    }else{
        gchar *window=context_short(json_object_get_int64(get(data,"window")));
        g_string_append_printf(text,"当前窗口：%s tokens\n",window);
        g_free(window);
        Json *maximum=get(data,"maximum"),*w=get(data,"window");
        if(json_object_is_type(maximum,json_type_int)&&json_object_is_type(w,json_type_int)&&
           json_object_get_int64(maximum)!=json_object_get_int64(w)){
            gchar *m=context_short(json_object_get_int64(maximum));
            g_string_append_printf(text,"模型最大窗口：%s tokens\n",m);g_free(m);
        }
        if(json_object_is_type(get(data,"usedTokens"),json_type_int)){
            int64_t used=json_object_get_int64(get(data,"usedTokens"));
            gchar *u=context_short(used);
            g_string_append_printf(text,"当前占用（最近一次请求输入）：%s tokens\n",u);g_free(u);
            if(json_object_is_type(get(data,"usedPercent"),json_type_int))
                g_string_append_printf(text,"占比：%.1f%%\n",
                    (double)json_object_get_int64(get(data,"usedPercent"))/100.0);
            if(json_object_is_type(get(data,"remainingTokens"),json_type_int)){
                gchar *r=context_short(json_object_get_int64(get(data,"remainingTokens")));
                g_string_append_printf(text,"剩余：%s tokens\n",r);g_free(r);
            }
        }else g_string_append(text,"当前占用（最近一次请求输入）：尚无请求用量\n");
        if(json_object_is_type(get(data,"compaction"),json_type_object)&&flag(get(data,"compaction"),"active")){
            Json *c=get(data,"compaction");
            int64_t tokens=json_object_is_type(get(c,"tokens"),json_type_int)?json_object_get_int64(get(c,"tokens")):0;
            int64_t messages=json_object_is_type(get(c,"sourceMessages"),json_type_int)?json_object_get_int64(get(c,"sourceMessages")):0;
            gchar *t=context_short(tokens);
            if(messages>0)g_string_append_printf(text,"历史压缩：%s tokens（压缩 %" G_GINT64_FORMAT " 条消息）\n",t,(gint64)messages);
            else g_string_append_printf(text,"历史压缩：%s tokens\n",t);
            g_free(t);
        }else g_string_append(text,"历史压缩：无\n");
        if(json_object_is_type(get(data,"fullTokens"),json_type_int)){
            gchar *f=context_short(json_object_get_int64(get(data,"fullTokens")));
            g_string_append_printf(text,"完整会话：%s tokens\n",f);g_free(f);
        }
        const char *keys[]={"outputReserve","overheadReserve","inputBudget"};
        const char *labels[]={"输出预留","协议预留","可用输入预算"};
        for(size_t i=0;i<3;i++)if(json_object_is_type(get(data,keys[i]),json_type_int)){
            gchar *v=context_short(json_object_get_int64(get(data,keys[i])));
            g_string_append_printf(text,"%s：%s tokens\n",labels[i],v);g_free(v);
        }
        g_string_append(text,"\n用量来自服务商最近一次请求统计；草稿与尚未发送的内容不计入。窗口按模型设置计算。");
    }
    ui_detail(ui->client,"上下文占用",text->str);
    g_string_free(text,TRUE);
    json_object_put(data);
}
GtkWidget *copilot_chat_new(LinuxClient *client) {
    ChatUI *ui = state(client);
    if (ui->chat)
        return ui->chat;
    ui->chat = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    copilot_chat_style(ui->chat);
    GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    set_margins(side, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(side),"mac-sidebar");
    g_object_set_data(G_OBJECT(ui->chat),"presentation.sidebar",side);
    ui->actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    gtk_box_pack_start(GTK_BOX(side), ui->actions, FALSE, FALSE, 3);
    GtkWidget *new_chat=ui_button(ui->actions, "新聊天", G_CALLBACK(ordinary_new), ui);gtk_button_set_image(GTK_BUTTON(new_chat),gtk_image_new_from_icon_name("list-add-symbolic",GTK_ICON_SIZE_MENU));gtk_button_set_always_show_image(GTK_BUTTON(new_chat),TRUE);gtk_widget_set_halign(gtk_bin_get_child(GTK_BIN(new_chat)),GTK_ALIGN_START);gtk_widget_set_hexpand(new_chat,TRUE);gtk_box_set_child_packing(GTK_BOX(ui->actions),new_chat,TRUE,TRUE,0,GTK_PACK_START);
    GtkWidget *header=gtk_event_box_new(),*row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6),*actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,4);
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(header),FALSE);gtk_widget_set_margin_start(header,24);gtk_widget_set_margin_end(header,12);gtk_widget_set_margin_top(header,10);gtk_container_add(GTK_CONTAINER(header),row);gtk_box_pack_start(GTK_BOX(row),ui_label("项目"),TRUE,TRUE,0);gtk_box_pack_end(GTK_BOX(row),actions,FALSE,FALSE,0);
    GtkWidget *manage=ui_button(actions,"⋯",G_CALLBACK(go_projects),ui),*add=ui_button(actions,"+",G_CALLBACK(project_editor),ui);
    gtk_widget_set_tooltip_text(manage,"管理项目");gtk_widget_set_tooltip_text(add,"新建项目");atk_object_set_name(gtk_widget_get_accessible(manage),"管理项目");atk_object_set_name(gtk_widget_get_accessible(add),"新建项目");gtk_button_set_relief(GTK_BUTTON(manage),GTK_RELIEF_NONE);gtk_button_set_relief(GTK_BUTTON(add),GTK_RELIEF_NONE);gtk_widget_set_size_request(manage,26,26);gtk_widget_set_size_request(add,26,26);
    g_object_set_data(G_OBJECT(header),"actions",actions);
    GtkWidget *tracked[]={header,manage,add};for(gsize i=0;i<G_N_ELEMENTS(tracked);i++){gtk_widget_add_events(tracked[i],GDK_ENTER_NOTIFY_MASK|GDK_LEAVE_NOTIFY_MASK);g_signal_connect(tracked[i],"enter-notify-event",G_CALLBACK(section_hover),header);g_signal_connect(tracked[i],"leave-notify-event",G_CALLBACK(section_hover),header);}
    g_signal_connect(manage,"focus-in-event",G_CALLBACK(section_focus),header);g_signal_connect(manage,"focus-out-event",G_CALLBACK(section_focus),header);g_signal_connect(add,"focus-in-event",G_CALLBACK(section_focus),header);g_signal_connect(add,"focus-out-event",G_CALLBACK(section_focus),header);
    gtk_widget_set_opacity(actions,0);gtk_box_pack_start(GTK_BOX(side),header,FALSE,FALSE,0);
    ui->rows = gtk_tree_store_new(COLS, G_TYPE_INT, G_TYPE_STRING, G_TYPE_STRING);
    ui->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(ui->rows));
    g_signal_connect(ui->tree,"button-press-event",G_CALLBACK(tree_context),ui);
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(ui->tree), FALSE);
    GtkCellRenderer *cell = gtk_cell_renderer_text_new();
    g_object_set(cell, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(ui->tree), -1, "会话", cell, "text", TITLE,
                                                NULL);
    g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(ui->tree)), "changed",
                     G_CALLBACK(row_pressed), ui);
    g_signal_connect(ui->tree, "row-expanded", G_CALLBACK(expanded), ui);
    g_signal_connect(ui->tree, "row-collapsed", G_CALLBACK(expanded), ui);
    gtk_widget_set_size_request(side, 220, -1);
    gtk_box_pack_start(GTK_BOX(side), scroll(ui->tree), TRUE, TRUE, 0);
    GtkWidget *archive_button=gtk_menu_button_new();gtk_button_set_label(GTK_BUTTON(archive_button),"已归档");gtk_label_set_xalign(GTK_LABEL(gtk_bin_get_child(GTK_BIN(archive_button))),0);gtk_box_pack_start(GTK_BOX(side),archive_button,FALSE,FALSE,0);ui->archive_popover=gtk_popover_new(archive_button);gtk_menu_button_set_popover(GTK_MENU_BUTTON(archive_button),ui->archive_popover);
    ui->archive_rows=gtk_tree_store_new(COLS,G_TYPE_INT,G_TYPE_STRING,G_TYPE_STRING);GtkWidget *archive_tree=gtk_tree_view_new_with_model(GTK_TREE_MODEL(ui->archive_rows));gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(archive_tree),FALSE);g_signal_connect(archive_tree,"button-press-event",G_CALLBACK(tree_context),ui);GtkCellRenderer *archive_cell=gtk_cell_renderer_text_new();g_object_set(archive_cell,"ellipsize",PANGO_ELLIPSIZE_END,NULL);gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(archive_tree),-1,"已归档",archive_cell,"text",TITLE,NULL);GtkWidget *archive_scroll=scroll(archive_tree);gtk_widget_set_size_request(archive_scroll,300,260);gtk_container_add(GTK_CONTAINER(ui->archive_popover),archive_scroll);g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(archive_tree)),"changed",G_CALLBACK(archive_selected),ui);gtk_widget_show_all(archive_scroll);

    gtk_paned_pack1(GTK_PANED(ui->chat), side, FALSE, TRUE);
    gtk_paned_set_position(GTK_PANED(ui->chat), 246);
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);gtk_style_context_add_class(gtk_widget_get_style_context(body),"chat-workspace");
    set_margins(body, 0);
    ui->title = ui_label("普通聊天");
    gtk_style_context_add_class(gtk_widget_get_style_context(ui->title), "chat-title");
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(bar),"mac-toolbar");g_object_set_data(G_OBJECT(ui->chat),"presentation.chat.toolbar",bar);
    gtk_box_pack_start(GTK_BOX(body), bar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), ui->title, TRUE, TRUE, 0);
    ui->model_picker=gtk_button_new_with_label("选择模型");atk_object_set_name(gtk_widget_get_accessible(ui->model_picker),"切换模型…");
    g_signal_connect(ui->model_picker,"clicked",G_CALLBACK(copilot_model_picker_open),client);
    ui_button(bar, "工具记录", G_CALLBACK(go_tools), ui);
    ui->manage = ui_button(bar, "对话设置…", G_CALLBACK(chat_manage), ui);
    ui->messages = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    set_margins(ui->messages, 8);
    /* Both durable messages and the current model stream belong to the same
     * scrollable document. A growing stream must never request window height
     * from the fixed composer/status area. Keep it outside messages so committed
     * prefix refreshes cannot destroy the live label. */
    GtkWidget *transcript_content=gtk_box_new(GTK_ORIENTATION_VERTICAL,12);
    gtk_box_pack_start(GTK_BOX(transcript_content),ui->messages,FALSE,FALSE,0);
    ui->live_reasoning=reasoning_view("","reasoning",FALSE);gtk_widget_set_name(ui->live_reasoning,"chat.live-public-reasoning");ui->live_reasoning_text=g_object_get_data(G_OBJECT(ui->live_reasoning),"public.body");gtk_widget_set_no_show_all(ui->live_reasoning,TRUE);gtk_box_pack_start(GTK_BOX(transcript_content),ui->live_reasoning,FALSE,FALSE,0);gtk_widget_show_all(gtk_bin_get_child(GTK_BIN(ui->live_reasoning)));gtk_widget_hide(ui->live_reasoning);
    ui->busy_label=ui_label("");gtk_label_set_selectable(GTK_LABEL(ui->busy_label),TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(ui->busy_label),72);
    gtk_widget_set_margin_start(ui->busy_label,16);gtk_widget_set_margin_end(ui->busy_label,16);
    gtk_style_context_add_class(gtk_widget_get_style_context(ui->busy_label),"chat-body");
    gtk_box_pack_start(GTK_BOX(transcript_content),ui->busy_label,FALSE,FALSE,8);
    ui->transcript = scroll(ui_centered(transcript_content,800));
    ui->follow_tail = TRUE;
    GtkAdjustment *position = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(ui->transcript));
    g_signal_connect(position, "value-changed", G_CALLBACK(track_scroll), ui);
    g_signal_connect(position, "changed", G_CALLBACK(scroll_new_messages), ui);
    gtk_box_pack_start(GTK_BOX(body), ui->transcript, TRUE, TRUE, 0);
    ui->reload_bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    ui->reload_notice=ui_label("");
    gtk_label_set_line_wrap(GTK_LABEL(ui->reload_notice),TRUE);
    gtk_box_pack_start(GTK_BOX(ui->reload_bar),ui->reload_notice,TRUE,TRUE,0);
    GtkWidget *reload=ui_button(ui->reload_bar,"重新加载对话",G_CALLBACK(reload_clicked),ui);
    gtk_widget_set_tooltip_text(reload,"重试保存未写入的草稿并读取对话，不重新发送消息或执行工具。");
    set_margins(ui->reload_bar,8);
    gtk_box_pack_start(GTK_BOX(body),ui->reload_bar,FALSE,FALSE,0);
    gtk_widget_show_all(ui->reload_bar);
    gtk_widget_set_no_show_all(ui->reload_bar,TRUE);
    gtk_widget_hide(ui->reload_bar);
    ui->progress=gtk_expander_new("任务进度");gtk_expander_set_expanded(GTK_EXPANDER(ui->progress),TRUE);gtk_widget_set_no_show_all(ui->progress,TRUE);
    ui->progress_rows=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);set_margins(ui->progress_rows,8);
    GtkWidget *progress_scroll=gtk_scrolled_window_new(NULL,NULL);gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(progress_scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(progress_scroll),180);gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(progress_scroll),TRUE);
    gtk_container_add(GTK_CONTAINER(progress_scroll),ui->progress_rows);gtk_container_add(GTK_CONTAINER(ui->progress),progress_scroll);gtk_widget_show(progress_scroll);
    set_margins(ui->progress,8);gtk_box_pack_start(GTK_BOX(body),ui->progress,FALSE,FALSE,0);
    ui->pending_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *pending_scroll = gtk_scrolled_window_new(NULL, NULL);ui->pending_scroll=pending_scroll;gtk_widget_set_no_show_all(pending_scroll,TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(pending_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(pending_scroll),210);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(pending_scroll), TRUE);
    gtk_container_add(GTK_CONTAINER(pending_scroll), ui->pending_box);
    GtkWidget *frame = gtk_frame_new(NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(frame), "composer");
    ui->entry = gtk_text_view_new();
    gtk_widget_set_name(ui->entry, "chat-input");
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(ui->entry), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(ui->entry), 9);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(ui->entry), 9);
    GtkWidget *input = scroll(ui->entry);
    gtk_widget_set_size_request(input, -1, 96);
    GtkWidget *composer=gtk_box_new(GTK_ORIENTATION_VERTICAL,10),*addbar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,6);
    gtk_container_set_border_width(GTK_CONTAINER(composer),14);gtk_container_add(GTK_CONTAINER(frame),composer);
    gtk_box_pack_start(GTK_BOX(composer),addbar,FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(composer),pending_scroll,FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(composer),gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(composer),input,FALSE,FALSE,0);
    gtk_box_pack_start(GTK_BOX(composer),gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),FALSE,FALSE,0);
    GtkWidget *centered=ui_centered(frame,800);gtk_widget_set_margin_bottom(centered,24);gtk_widget_set_margin_top(centered,8);
    gtk_box_pack_end(GTK_BOX(body),centered,FALSE,FALSE,0);
    GtkWidget *sendbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(composer), sendbar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sendbar),ui->model_picker,FALSE,FALSE,0);
    GtkWidget *spacer=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,0);gtk_box_pack_start(GTK_BOX(sendbar),spacer,TRUE,TRUE,0);
    ui->add_menu = gtk_menu_button_new();
    gtk_button_set_label(GTK_BUTTON(ui->add_menu), "+");
    atk_object_set_name(gtk_widget_get_accessible(ui->add_menu), "添加附件与上下文");
    gtk_box_pack_start(GTK_BOX(addbar), ui->add_menu, FALSE, FALSE, 0);
    ui->workspace_change = ui_button(addbar, "设置工作区…", G_CALLBACK(workspace_change), ui);
    ui->workspace_clear = ui_button(addbar, "清除工作区…", G_CALLBACK(workspace_clear), ui);
    GtkWidget *context_button=ui_button(addbar,"上下文",G_CALLBACK(context_usage_clicked),ui);
    gtk_widget_set_name(context_button,"context.info");
    atk_object_set_name(gtk_widget_get_accessible(context_button),"上下文占用");
    gtk_widget_set_tooltip_text(context_button,"查看当前对话上下文窗口与最近一次请求用量。");
    gtk_widget_set_no_show_all(ui->workspace_change, TRUE);
    gtk_widget_set_no_show_all(ui->workspace_clear, TRUE);
    gtk_widget_hide(ui->workspace_change);
    gtk_widget_hide(ui->workspace_clear);
    GtkWidget *popover = gtk_popover_new(ui->add_menu), *add_options = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(add_options), 12);
    gtk_container_add(GTK_CONTAINER(popover), add_options);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(ui->add_menu), popover);
    ui->add_attachment = ui_button(add_options, "添加附件…", G_CALLBACK(add_attachment), ui);
    ui->capture_button = ui_button(add_options,"截图…",G_CALLBACK(screenshot),ui);
    ui->capture_fullscreen=ui_button(add_options,"整屏截图…",G_CALLBACK(screenshot_fullscreen),ui);
    gtk_widget_set_tooltip_text(ui->capture_fullscreen,"系统整屏截图；按比例缩小至最长边 1024 像素、1 MiB 以内。");
    ui->capture_inline_cancel=ui_button(addbar,"取消截图",G_CALLBACK(screenshot_inline_cancel),ui);gtk_widget_set_no_show_all(ui->capture_inline_cancel,TRUE);gtk_widget_hide(ui->capture_inline_cancel);
    ui->paste = ui_button(add_options, "粘贴图片", G_CALLBACK(paste_attachment), ui);
    gtk_box_pack_start(GTK_BOX(add_options),gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),FALSE,FALSE,3);
    GtkWidget *skills=ui_button(add_options,"选择 Skills…",G_CALLBACK(composer_extra),ui);g_object_set_data(G_OBJECT(skills),"composer.page","chat-skills");
    GtkWidget *grants=ui_button(add_options,"查看工具授权…",G_CALLBACK(composer_extra),ui);g_object_set_data(G_OBJECT(grants),"composer.page","permissions");
    ui->persistent_shell=gtk_check_button_new_with_label("为当前聊天启用持久 Bash");
    gtk_widget_set_name(ui->persistent_shell,"permissions.persistent-shell");
    gtk_widget_set_tooltip_text(ui->persistent_shell,"保留 Bash 目录和变量。每条命令和关闭会话仍需逐次批准。");
    gtk_box_pack_start(GTK_BOX(add_options),ui->persistent_shell,FALSE,FALSE,0);
    g_signal_connect(ui->persistent_shell,"toggled",G_CALLBACK(persistent_shell_changed),ui);
    ui->turn_refs = ui_button(add_options, "本轮项目资料…", G_CALLBACK(turn_references), ui);
    gtk_widget_show_all(add_options);
    gtk_widget_set_no_show_all(ui->turn_refs, TRUE);
    ui->retry = ui_button(sendbar, "重试未答复的回合", G_CALLBACK(retry_clicked), ui);
    gtk_widget_set_no_show_all(ui->retry, TRUE);
    ui->recover = ui_button(sendbar, "检查并恢复", G_CALLBACK(recover_clicked), ui);
    ui->end_turn = ui_button(sendbar, "结束旧回合…", G_CALLBACK(recover_clicked), ui);
    ui->permission_mode=gtk_combo_box_text_new();
    gtk_widget_set_name(ui->permission_mode,"permissions.mode");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(ui->permission_mode),"request","请求批准");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(ui->permission_mode),"agent","帮我批准");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(ui->permission_mode),"full-access","完全访问");
    gtk_widget_set_tooltip_text(ui->permission_mode,"更改当前聊天和新聊天的权限。帮我批准允许工作区内的常规读写，完全访问跳过普通审批，保留系统保护。可在通用设置中恢复新聊天默认值。");
    gtk_box_pack_start(GTK_BOX(sendbar),ui->permission_mode,FALSE,FALSE,0);
    g_signal_connect(ui->permission_mode,"changed",G_CALLBACK(permission_changed),ui);
    ui->plan_mode=gtk_toggle_button_new_with_label("计划模式");
    gtk_widget_set_name(ui->plan_mode,"plan.mode");
    gtk_widget_set_tooltip_text(ui->plan_mode,"回合进行时从下一模型步骤生效。工具操作继续遵循当前权限设置。");
    gtk_box_pack_start(GTK_BOX(sendbar),ui->plan_mode,FALSE,FALSE,0);
    g_signal_connect(ui->plan_mode,"toggled",G_CALLBACK(plan_changed),ui);
    ui->plan_draft=ui_button(sendbar,"计划草稿…",G_CALLBACK(show_plan_draft),ui);
    gtk_widget_set_name(ui->plan_draft,"plan.draft.open");
    ui->goal=ui_button(sendbar,"目标…",G_CALLBACK(show_goal),ui);
    gtk_widget_set_name(ui->goal,"goal.open");
    ui->schedule=ui_button(sendbar,"定时任务…",G_CALLBACK(show_schedule),ui);
    gtk_widget_set_name(ui->schedule,"schedule.open");
    ui->stop = ui_button(sendbar, "停止", G_CALLBACK(stop_clicked), ui);
    ui->send = ui_button(sendbar, "发送", G_CALLBACK(send_clicked), ui);
    gtk_widget_set_tooltip_text(ui->send, "Ctrl+Enter 发送");
    gtk_style_context_add_class(gtk_widget_get_style_context(ui->send), "suggested-action");
    gtk_widget_set_no_show_all(ui->stop, TRUE);
    gtk_widget_set_no_show_all(ui->recover, TRUE);
    gtk_widget_set_no_show_all(ui->end_turn, TRUE);
    g_signal_connect(ui->entry, "key-press-event", G_CALLBACK(entry_key), ui);
    g_signal_connect(ui->entry,"preedit-changed",G_CALLBACK(entry_preedit),ui);
    g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(ui->entry)), "changed",
                     G_CALLBACK(draft_changed), ui);
    GtkTargetEntry file_target={"text/uri-list",0,1};
    gtk_drag_dest_set(body,GTK_DEST_DEFAULT_ALL,&file_target,1,GDK_ACTION_COPY);
    gtk_drag_dest_set(ui->entry,GTK_DEST_DEFAULT_ALL,&file_target,1,GDK_ACTION_COPY);
    g_signal_connect(body,"drag-drop",G_CALLBACK(uri_drop_begin),ui);
    g_signal_connect(ui->entry,"drag-drop",G_CALLBACK(uri_drop_begin),ui);
    g_signal_connect(body,"drag-data-received",G_CALLBACK(drop_files),ui);
    g_signal_connect(ui->entry,"drag-data-received",G_CALLBACK(drop_files),ui);
    gtk_paned_pack2(GTK_PANED(ui->chat), body, TRUE, TRUE);
    ui->schedule_attempts=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,g_free);
    ui->schedule_timer=g_timeout_add_seconds(1,schedule_tick,ui);
    return ui->chat;
}
static gboolean project_matches(GtkFlowBoxChild *child,gpointer raw){const char *query=gtk_entry_get_text(GTK_ENTRY(raw));gchar *folded=g_utf8_casefold(query,-1);GtkWidget *button=gtk_bin_get_child(GTK_BIN(child));const char *text=g_object_get_data(G_OBJECT(button),"presentation.project.search");gboolean match=!*folded||(text&&strstr(text,folded));g_free(folded);return match;}
static void project_query_changed(GtkSearchEntry *entry,GtkFlowBox *list){(void)entry;gtk_flow_box_invalidate_filter(list);}
GtkWidget *copilot_projects_new(LinuxClient *client) {
    ChatUI *ui = state(client);
    if (ui->project_page)
        return ui->project_page;
    ui->project_page = gtk_stack_new();gtk_stack_set_homogeneous(GTK_STACK(ui->project_page),FALSE);
    GtkWidget *index_body,*index=ui_page("你的项目",&index_body),*index_header=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);gtk_box_pack_start(GTK_BOX(index_body),index_header,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(index_header),ui_label("把文件夹、项目指令和相关聊天放在一起。"),TRUE,TRUE,0);ui_button(index_header,"添加项目…",G_CALLBACK(project_editor),ui);
    GtkWidget *search=gtk_search_entry_new();gtk_entry_set_placeholder_text(GTK_ENTRY(search),"搜索项目名称或路径");atk_object_set_name(gtk_widget_get_accessible(search),"搜索项目名称或路径");gtk_box_pack_start(GTK_BOX(index_body),search,FALSE,FALSE,0);
    ui->project_list=gtk_flow_box_new();gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(ui->project_list),GTK_SELECTION_NONE);gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(ui->project_list),1);gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(ui->project_list),3);gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(ui->project_list),18);gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(ui->project_list),18);gtk_flow_box_set_filter_func(GTK_FLOW_BOX(ui->project_list),project_matches,search,NULL);g_signal_connect(search,"search-changed",G_CALLBACK(project_query_changed),ui->project_list);gtk_box_pack_start(GTK_BOX(index_body),ui->project_list,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(index_body),ui_label("新项目，从一个文件夹开始。\n项目指令会用于后续请求。文件内容仅在你选择或允许读取时发送。\n移除项目只移除应用里的关联，不删除磁盘上的文件夹。"),FALSE,FALSE,16);gtk_stack_add_named(GTK_STACK(ui->project_page),index,"index");
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    set_margins(content, 32);
    ui->project_name = ui_label("项目");
    gtk_style_context_add_class(gtk_widget_get_style_context(ui->project_name), "page-title");
    ui->project_path = ui_label("");
    gtk_label_set_selectable(GTK_LABEL(ui->project_path), TRUE);
    gtk_box_pack_start(GTK_BOX(content), ui->project_name, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), ui->project_path, FALSE, FALSE, 0);
    ui->project_actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    ui_button(ui->project_actions, "新建项目对话", G_CALLBACK(project_new_chat), ui);
    GtkWidget *edit = ui_button(ui->project_actions, "项目属性…", G_CALLBACK(project_editor), ui);
    g_object_set_data(G_OBJECT(edit), "existing", GINT_TO_POINTER(1));
    ui_button(ui->project_actions, "移除项目…", G_CALLBACK(project_remove), ui);
    gtk_box_pack_start(GTK_BOX(content), ui->project_actions, FALSE, FALSE, 4);
    GtkWidget *tabs = gtk_notebook_new();
    ui->project_chats = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    set_margins(ui->project_chats, 8);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), scroll(ui->project_chats), gtk_label_new("对话"));
    GtkWidget *files = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    ui->file_path = ui_label("");
    ui->project_files = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_box_pack_start(GTK_BOX(files), ui->file_path, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(files), scroll(ui->project_files), TRUE, TRUE, 0);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), files, gtk_label_new("文件"));
    GtkWidget *refs = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    set_margins(refs, 8);
    ui_button(refs, "检查文件版本", G_CALLBACK(refresh_project), ui);
    ui->project_references = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_box_pack_start(GTK_BOX(refs), ui->project_references, FALSE, FALSE, 0);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), scroll(refs), gtk_label_new("上下文"));
    gtk_box_pack_start(GTK_BOX(content), tabs, TRUE, TRUE, 0);
    gtk_stack_add_named(GTK_STACK(ui->project_page),content,"home");gtk_stack_set_visible_child_name(GTK_STACK(ui->project_page),"index");
    return ui->project_page;
}
