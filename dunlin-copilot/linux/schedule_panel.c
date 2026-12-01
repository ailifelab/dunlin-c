#include "schedule_panel.h"
#include <errno.h>
#include <string.h>

typedef enum { AFTER, AT, EVERY, DAILY, WEEKLY, CRON } ScheduleKind;
static const char *const kinds[] = {"after", "at", "every", "daily", "weekly", "cron"};
static const char *const names[] = {"延时一次", "指定时刻", "固定间隔", "每天", "每周", "Cron"};

typedef struct {
    LinuxClient *client;
    char *chat, *directory;
    GtkWidget *dialog, *error;
} SchedulePanel;

typedef struct {
    GtkWidget *title, *prompt, *kind, *seconds, *date, *clock, *zone, *expression;
    GtkWidget *week[7];
    GtkWidget *seconds_row, *date_row, *clock_row, *zone_row, *expression_row, *week_row;
} ScheduleEditor;

static ScheduleKind kind_for(const char *id)
{
    for (unsigned i = 0; i < G_N_ELEMENTS(kinds); ++i)
        if (!strcmp(id, kinds[i])) return (ScheduleKind)i;
    return AFTER;
}

static gboolean available(const SchedulePanel *panel)
{
    LinuxClient *c = panel->client;
    return c->store && !c->busy && !c->closing && !c->pending_identity &&
        !g_strcmp0(c->chat_id, panel->chat) && !g_strcmp0(c->data_dir, panel->directory);
}

static const char *error_message(const char *error)
{
    if (!strcmp(error, "schedule_stale") || !strcmp(error, "schedule_not_found"))
        return "任务已更新或取消。请返回并刷新后重试。";
    if (!strcmp(error, "schedule_invalid_timing"))
        return "时间规则无效。请检查时间、时区或间隔。";
    if (!strcmp(error, "schedule_invalid_request")) return "请检查名称和执行内容。";
    if (!strcmp(error, "schedule_root_chat_required")) return "仅可管理主聊天的定时任务。";
    return "无法读取或保存定时任务。请稍后重试。";
}

static UiJson *send_request(SchedulePanel *panel, GtkWidget *label, UiJson *request)
{
    UiJson *result = NULL, *reply = NULL;
    const char *message = "聊天当前不可编辑。";
    LinuxClient *c = panel->client;
    ui_string(request, "chat", panel->chat);
    if (available(panel) && g_mutex_trylock(&c->lock)) {
        char *raw = dc_workspace_request(c->store, json_object_to_json_string_ext(request, JSON_C_TO_STRING_PLAIN));
        g_mutex_unlock(&c->lock);
        reply = raw ? json_tokener_parse(raw) : NULL;
        dc_free(raw);
        if (json_object_get_boolean(ui_get(reply, "ok"))) {
            result = json_object_get(ui_get(reply, "data"));
            message = result ? "" : error_message("");
        } else {
            message = error_message(ui_text(reply, "error"));
        }
    }
    gtk_label_set_text(GTK_LABEL(label), message);
    json_object_put(reply);
    json_object_put(request);
    return result;
}

static GtkWidget *form_row(GtkWidget *box, const char *label, GtkWidget *control)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *caption = gtk_label_new(label);
    gtk_label_set_xalign(GTK_LABEL(caption), 0);
    gtk_widget_set_size_request(caption, 124, -1);
    gtk_label_set_mnemonic_widget(GTK_LABEL(caption), control);
    gtk_box_pack_start(GTK_BOX(row), caption, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), control, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);
    return row;
}

static GtkWidget *entry(const char *name, const char *initial)
{
    GtkWidget *field = gtk_entry_new();
    gtk_widget_set_name(field, name);
    gtk_entry_set_text(GTK_ENTRY(field), initial);
    return field;
}

static void timing_fields(GtkComboBox *combo, ScheduleEditor *editor)
{
    int kind = gtk_combo_box_get_active(combo);
    gboolean interval = kind == AFTER || kind == EVERY;
    gtk_widget_set_visible(editor->seconds_row, interval);
    gtk_widget_set_visible(editor->date_row, kind == AT);
    gtk_widget_set_visible(editor->clock_row, kind == AT || kind == DAILY || kind == WEEKLY);
    gtk_widget_set_visible(editor->zone_row, !interval);
    gtk_widget_set_visible(editor->expression_row, kind == CRON);
    gtk_widget_set_visible(editor->week_row, kind == WEEKLY);
}

static void entry_field(UiJson *rule, const char *key, GtkWidget *field, gboolean clock)
{
    char *value = g_strdup(gtk_entry_get_text(GTK_ENTRY(field)));
    g_strstrip(value);
    if (clock && strlen(value) == 5) {
        char *with_seconds = g_strconcat(value, ":00", NULL);
        ui_string(rule, key, with_seconds);
        g_free(with_seconds);
    } else {
        ui_string(rule, key, value);
    }
    g_free(value);
}

static UiJson *timing(const ScheduleEditor *editor)
{
    int kind = gtk_combo_box_get_active(GTK_COMBO_BOX(editor->kind));
    if (kind < AFTER || kind > CRON) return NULL;
    UiJson *rule = json_object_new_object();
    ui_string(rule, "kind", kinds[kind]);
    if (kind == AFTER || kind == EVERY) {
        const char *text = gtk_entry_get_text(GTK_ENTRY(editor->seconds));
        char *end;
        errno = 0;
        gint64 seconds = g_ascii_strtoll(text, &end, 10);
        if (errno || end == text || *end || seconds <= 0) {
            json_object_put(rule);
            return NULL;
        }
        json_object_object_add(rule, "seconds", json_object_new_int64(seconds));
        return rule;
    }
    entry_field(rule, "timeZone", editor->zone, FALSE);
    if (kind == CRON) {
        entry_field(rule, "expression", editor->expression, FALSE);
        return rule;
    }
    entry_field(rule, "time", editor->clock, TRUE);
    if (kind == AT) entry_field(rule, "date", editor->date, FALSE);
    if (kind == WEEKLY) {
        int mask = 0;
        for (int day = 0; day < 7; ++day)
            if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(editor->week[day]))) mask |= 1 << day;
        json_object_object_add(rule, "weekdayMask", json_object_new_int(mask));
    }
    return rule;
}

static void build_editor(GtkWidget *area, ScheduleEditor *editor, UiJson *record)
{
    UiJson *rule = ui_get(record, "timing");
    gtk_box_set_spacing(GTK_BOX(area), 8);
    gtk_container_set_border_width(GTK_CONTAINER(area), 16);
    editor->title = entry("schedule.title", ui_text(record, "title"));
    form_row(area, "名称", editor->title);
    editor->prompt = gtk_text_view_new();
    gtk_widget_set_name(editor->prompt, "schedule.prompt");
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(editor->prompt), GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor->prompt)), ui_text(record, "prompt"), -1);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_widget_set_size_request(scroll, -1, 88);
    gtk_container_add(GTK_CONTAINER(scroll), editor->prompt);
    form_row(area, "执行内容", scroll);

    editor->kind = gtk_combo_box_text_new();
    gtk_widget_set_name(editor->kind, "schedule.kind");
    for (unsigned i = 0; i < G_N_ELEMENTS(kinds); ++i)
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(editor->kind), kinds[i], names[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(editor->kind), kind_for(ui_text(rule, "kind")));
    form_row(area, "频率", editor->kind);

    const char *seconds = ui_get(rule, "seconds") ? ui_text(rule, "seconds") : "3600";
    GDateTime *now = g_date_time_new_now_utc();
    GDateTime *tomorrow = g_date_time_add_days(now, 1);
    UiJson *utc_ms = ui_get(rule, "utcMs");
    gint64 ms = json_object_get_int64(utc_ms);
    GDateTime *utc = utc_ms ? g_date_time_new_from_unix_utc(ms / 1000) : NULL;
    gchar *date = g_date_time_format(utc ? utc : tomorrow, "%Y-%m-%d");
    gchar *hhmmss = utc ? g_date_time_format(utc, "%H:%M:%S") : NULL;
    gchar *clock = hhmmss ? g_strdup_printf("%s.%03d", hhmmss, (int)(ms % 1000)) : NULL;
    editor->seconds = entry("schedule.seconds", seconds);
    editor->date = entry("schedule.date", ui_get(rule, "date") ? ui_text(rule, "date") : date);
    editor->clock = entry("schedule.time", clock ? clock : ui_get(rule, "time") ? ui_text(rule, "time") : "09:00:00");
    /* Require an IANA zone at the shared boundary. A UTC default works on
       Ubuntu 18.04, where GLib cannot expose the local zone's IANA identifier. */
    editor->zone = entry("schedule.zone", ui_get(rule, "timeZone") ? ui_text(rule, "timeZone") : "UTC");
    gtk_entry_set_placeholder_text(GTK_ENTRY(editor->zone), "Asia/Shanghai");
    editor->expression = entry("schedule.cron", ui_get(rule, "expression") ? ui_text(rule, "expression") : "0 9 * * 1-5");
    editor->seconds_row = form_row(area, "秒数", editor->seconds);
    editor->date_row = form_row(area, "日期 YYYY-MM-DD", editor->date);
    editor->clock_row = form_row(area, "时间 HH:mm:ss", editor->clock);
    editor->zone_row = form_row(area, "时区", editor->zone);
    editor->expression_row = form_row(area, "五字段 Cron", editor->expression);

    static const char *const weekdays[] = {"一", "二", "三", "四", "五", "六", "日"};
    GtkWidget *week = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    int mask = ui_get(rule, "weekdayMask") ? json_object_get_int(ui_get(rule, "weekdayMask")) : 1;
    for (int day = 0; day < 7; ++day) {
        editor->week[day] = gtk_check_button_new_with_label(weekdays[day]);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(editor->week[day]), (mask & (1 << day)) != 0);
        gtk_box_pack_start(GTK_BOX(week), editor->week[day], FALSE, FALSE, 0);
    }
    editor->week_row = form_row(area, "星期", week);
    g_signal_connect(editor->kind, "changed", G_CALLBACK(timing_fields), editor);
    if (utc) g_date_time_unref(utc);
    g_date_time_unref(tomorrow);
    g_date_time_unref(now);
    g_free(date);
    g_free(hhmmss);
    g_free(clock);
}

static void observed_revision(UiJson *request, UiJson *record)
{
    ui_string(request, "id", ui_text(record, "id"));
    json_object_object_add(request, "revision", json_object_get(ui_get(record, "revision")));
}

static gboolean edit(SchedulePanel *panel, UiJson *record)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons(record ? "修改定时任务" : "新建定时任务",
        GTK_WINDOW(panel->dialog), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "返回", GTK_RESPONSE_CANCEL, "保存", GTK_RESPONSE_ACCEPT, NULL);
    g_object_ref_sink(dialog);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 470, 300);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    ScheduleEditor editor = {0};
    build_editor(area, &editor, record);
    GtkWidget *error = ui_label("");
    gtk_widget_set_name(error, "schedule.error");
    gtk_box_pack_start(GTK_BOX(area), error, FALSE, FALSE, 0);
    gtk_widget_show_all(dialog);
    timing_fields(GTK_COMBO_BOX(editor.kind), &editor);
    UiJson *original = record ? timing(&editor) : NULL;
    gboolean saved = FALSE;
    while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        UiJson *rule = timing(&editor);
        if (!rule) {
            gtk_label_set_text(GTK_LABEL(error), error_message("schedule_invalid_timing"));
            continue;
        }
        UiJson *request = ui_op(record ? "schedule.update" : "schedule.create");
        ui_string(request, "title", gtk_entry_get_text(GTK_ENTRY(editor.title)));
        GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor.prompt));
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        char *value = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
        ui_string(request, "prompt", value);
        g_free(value);
        if (record) {
            observed_revision(request, record);
            json_object_object_add(request, "targetMs", json_object_get(ui_get(record, "targetMs")));
        }
        if (!original || !json_object_equal(original, rule))
            json_object_object_add(request, "timing", rule);
        else
            json_object_put(rule);
        UiJson *result = send_request(panel, error, request);
        saved = result != NULL;
        json_object_put(result);
        if (saved) break;
    }
    json_object_put(original);
    gtk_widget_destroy(dialog);
    g_object_unref(dialog);
    return saved;
}

enum { NEW_TASK = 1, REFRESH_TASKS, EDIT_TASK, CANCEL_TASK };

static UiJson *load(SchedulePanel *panel, GtkListStore *list)
{
    gtk_list_store_clear(list);
    UiJson *records = send_request(panel, panel->error, ui_op("schedule.list"));
    if (!json_object_is_type(records, json_type_array)) {
        json_object_put(records);
        return NULL;
    }
    size_t count = json_object_array_length(records);
    if (!count) gtk_label_set_text(GTK_LABEL(panel->error), "此聊天暂无定时任务。");
    for (size_t i = 0; i < count; ++i) {
        UiJson *row = json_object_array_get_idx(records, i);
        gint64 ms = json_object_get_int64(ui_get(row, "targetMs"));
        GDateTime *target = g_date_time_new_from_unix_local(ms / 1000);
        char *formatted = target ? g_date_time_format(target, "%Y-%m-%d %H:%M:%S %Z") : NULL;
        GtkTreeIter item;
        gtk_list_store_append(list, &item);
        gtk_list_store_set(list, &item, 0, ui_text(row, "title"), 1, formatted,
            2, names[kind_for(ui_text(ui_get(row, "timing"), "kind"))], 3, (int)i, -1);
        if (target) g_date_time_unref(target);
        g_free(formatted);
    }
    return records;
}

static void selection_changed(GtkTreeSelection *selection, GtkDialog *dialog)
{
    gboolean selected = gtk_tree_selection_get_selected(selection, NULL, NULL);
    gtk_dialog_set_response_sensitive(dialog, EDIT_TASK, selected);
    gtk_dialog_set_response_sensitive(dialog, CANCEL_TASK, selected);
}

static void mark_destroyed(GtkWidget *widget, gboolean *destroyed)
{
    (void)widget;
    *destroyed = TRUE;
}

void copilot_schedule_panel(LinuxClient *client)
{
    if (!client->store || !client->chat_id || client->busy || client->closing || client->pending_identity) return;
    SchedulePanel panel = { .client = client, .chat = g_strdup(client->chat_id),
                            .directory = g_strdup(client->data_dir) };
    panel.dialog = gtk_dialog_new_with_buttons("定时任务", client->window,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "关闭", GTK_RESPONSE_CLOSE,
        "刷新", REFRESH_TASKS, "新建…", NEW_TASK, "修改…", EDIT_TASK, "取消任务…", CANCEL_TASK, NULL);
    g_object_ref_sink(panel.dialog);
    gboolean destroyed = FALSE;
    g_signal_connect(panel.dialog, "destroy", G_CALLBACK(mark_destroyed), &destroyed);
    GtkDialog *dialog = GTK_DIALOG(panel.dialog);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 610, 310);
    GtkWidget *area = gtk_dialog_get_content_area(dialog);
    gtk_container_set_border_width(GTK_CONTAINER(area), 16);
    GtkListStore *list = gtk_list_store_new(4, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT);
    GtkWidget *table = gtk_tree_view_new_with_model(GTK_TREE_MODEL(list));
    gtk_widget_set_name(table, "schedule.list");
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(table), -1, "名称", gtk_cell_renderer_text_new(), "text", 0, NULL);
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(table), -1, "下次执行", gtk_cell_renderer_text_new(), "text", 1, NULL);
    gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(table), -1, "频率", gtk_cell_renderer_text_new(), "text", 2, NULL);
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(table));
    g_signal_connect(selection, "changed", G_CALLBACK(selection_changed), dialog);
    selection_changed(selection, dialog);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroll), table);
    gtk_box_pack_start(GTK_BOX(area), scroll, TRUE, TRUE, 0);
    panel.error = ui_label("");
    gtk_widget_set_name(panel.error, "schedule.error");
    gtk_box_pack_start(GTK_BOX(area), panel.error, FALSE, FALSE, 8);
    UiJson *records = load(&panel, list);
    gtk_dialog_set_response_sensitive(dialog, NEW_TASK, records != NULL);
    gtk_widget_show_all(panel.dialog);

    int response;
    while (!destroyed && (response = gtk_dialog_run(dialog)) >= NEW_TASK && response <= CANCEL_TASK) {
        gboolean refresh = response == REFRESH_TASKS;
        if (response == NEW_TASK) {
            refresh = edit(&panel, NULL);
        } else if (response == EDIT_TASK || response == CANCEL_TASK) {
            GtkTreeIter selected;
            if (!gtk_tree_selection_get_selected(selection, NULL, &selected)) continue;
            int index;
            gtk_tree_model_get(GTK_TREE_MODEL(list), &selected, 3, &index, -1);
            UiJson *record = json_object_array_get_idx(records, (size_t)index);
            if (response == EDIT_TASK) {
                refresh = edit(&panel, record);
            } else if (ui_confirm_on(GTK_WINDOW(dialog), "取消定时任务？", ui_text(record, "title"),
                                     "取消定时任务") && !destroyed) {
                UiJson *request = ui_op("schedule.delete");
                observed_revision(request, record);
                UiJson *result = send_request(&panel, panel.error, request);
                refresh = result != NULL;
                json_object_put(result);
            }
        }
        if (refresh && !destroyed) {
            json_object_put(records);
            records = load(&panel, list);
            gtk_dialog_set_response_sensitive(dialog, NEW_TASK, records != NULL);
        }
    }
    json_object_put(records);
    gtk_widget_destroy(panel.dialog);
    g_object_unref(panel.dialog);
    g_object_unref(list);
    g_free(panel.chat);
    g_free(panel.directory);
}
