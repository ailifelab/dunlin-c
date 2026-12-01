/* This fixture is included by the GTK host driver to reuse its window and control helpers. */
typedef struct {
    LinuxClient *client;
    const char *kind;
    const char *title;
    gboolean alter_before_save;
    UiJson *original, *records;
    unsigned phase;
} ScheduleFixture;

static GtkWidget *schedule_dialog(const char *title)
{
    GtkWidget *dialog = NULL;
    GList *windows = gtk_window_list_toplevels();
    for (GList *item = windows; item; item = item->next) {
        GtkWidget *window = item->data;
        if (GTK_IS_DIALOG(window) && gtk_widget_get_visible(window) &&
            !g_strcmp0(gtk_window_get_title(GTK_WINDOW(window)), title)) {
            dialog = window;
            break;
        }
    }
    g_list_free(windows);
    g_assert_nonnull(dialog);
    return dialog;
}

static UiJson *schedule_get(ScheduleFixture *test, UiJson *request)
{
    ui_string(request, "chat", "visible");
    UiJson *result = ui_call(test->client, UI_WORKSPACE, request);
    g_assert_nonnull(result);
    return result;
}

static void schedule_field(GtkWidget *dialog, const char *key, const char *value)
{
    GtkWidget *widget = locate(dialog, key);
    g_assert_true(GTK_IS_ENTRY(widget));
    gtk_entry_set_text(GTK_ENTRY(widget), value);
}

static gboolean schedule_check_stale(gpointer unused)
{
    (void)unused;
    GtkWidget *dialog = schedule_dialog("修改定时任务");
    GtkWidget *error = locate(dialog, "schedule.error");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(error)), ==, "任务已更新或取消。请返回并刷新后重试。");
    click(dialog, "返回");
    return G_SOURCE_REMOVE;
}

static gboolean schedule_fill(gpointer data)
{
    ScheduleFixture *test = data;
    GtkWidget *dialog = schedule_dialog(test->original ? "修改定时任务" : "新建定时任务");
    schedule_field(dialog, "schedule.title", test->title);
    GtkWidget *prompt = locate(dialog, "schedule.prompt");
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(prompt)), "Owned widget instruction", -1);
    if (test->kind) {
        GtkWidget *kind = locate(dialog, "schedule.kind");
        g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(kind), test->kind));
        if (strcmp(test->kind, "after") && strcmp(test->kind, "every"))
            schedule_field(dialog, "schedule.zone", "Etc/uTc");
        if (test->original) schedule_field(dialog, "schedule.seconds", "7200");
        if (!strcmp(test->kind, "at")) {
            GDateTime *now = g_date_time_new_now_utc();
            GDateTime *later = g_date_time_add_days(now, 7);
            char *date = g_date_time_format(later, "%Y-%m-%d");
            schedule_field(dialog, "schedule.date", date);
            schedule_field(dialog, "schedule.time", "09:15");
            g_free(date);
            g_date_time_unref(later);
            g_date_time_unref(now);
        }
    }
    if (test->alter_before_save) {
        UiJson *update = ui_op("schedule.update");
        ui_string(update, "id", ui_text(test->original, "id"));
        ui_string(update, "title", "Another editor won");
        for (const char **key = (const char *[]){"revision", "targetMs", NULL}; *key; ++key)
            json_object_object_add(update, *key, json_object_get(ui_get(test->original, *key)));
        json_object_put(schedule_get(test, update));
        g_idle_add(schedule_check_stale, NULL);
    }
    click(dialog, "保存");
    return G_SOURCE_REMOVE;
}

static gboolean schedule_select(GtkWidget *dialog, const char *title)
{
    GtkTreeView *view = GTK_TREE_VIEW(locate(dialog, "schedule.list"));
    GtkTreeModel *model = gtk_tree_view_get_model(view);
    GtkTreeIter iter;
    for (gboolean valid = gtk_tree_model_get_iter_first(model, &iter); valid;
         valid = gtk_tree_model_iter_next(model, &iter)) {
        char *value, *target;
        gtk_tree_model_get(model, &iter, 0, &value, 1, &target, -1);
        gboolean match = !g_strcmp0(title, value);
        if (match) g_assert_true(target && *target);
        g_free(value);
        g_free(target);
        if (match) {
            gtk_tree_selection_select_iter(gtk_tree_view_get_selection(view), &iter);
            return TRUE;
        }
    }
    return FALSE;
}

static gboolean schedule_verify_panel(gpointer data)
{
    ScheduleFixture *test = data;
    GtkWidget *dialog = schedule_dialog("定时任务");
    const char *kinds[] = {"after", "at", "every", "daily", "weekly", "cron"};
    unsigned phase = test->phase++;
    if (phase == 0) g_assert_false(schedule_select(dialog, "Other chat reminder"));
    if (phase <= G_N_ELEMENTS(kinds)) {
        if (phase) g_assert_true(schedule_select(dialog, kinds[phase - 1]));
        if (phase < G_N_ELEMENTS(kinds)) {
            test->kind = test->title = kinds[phase];
            g_idle_add(schedule_fill, test);
            click(dialog, "新建…");
            return G_SOURCE_CONTINUE;
        }
        test->kind = NULL;
        test->records = schedule_get(test, ui_op("schedule.list"));
        g_assert_cmpuint(json_object_array_length(test->records), ==, 6);
        for (size_t i = 0; i < 6; ++i) {
            UiJson *row = json_object_array_get_idx(test->records, i);
            UiJson *rule = ui_get(row, "timing");
            g_assert_cmpstr(ui_text(row, "title"), ==, ui_text(rule, "kind"));
            if (ui_get(rule, "timeZone")) g_assert_cmpstr(ui_text(rule, "timeZone"), ==, "UTC");
            if (!strcmp(ui_text(row, "title"), "after")) test->original = row;
        }
        g_assert_nonnull(test->original);
        g_assert_true(schedule_select(dialog, "after"));
        test->title = "Edited without moving";
        g_idle_add(schedule_fill, test);
        click(dialog, "修改…");
    } else if (phase == 7) {
        UiJson *request = ui_op("schedule.get");
        ui_string(request, "id", ui_text(test->original, "id"));
        UiJson *edited = schedule_get(test, request);
        g_assert_cmpstr(ui_text(edited, "title"), ==, test->title);
        g_assert_cmpint(json_object_get_int64(ui_get(edited, "targetMs")), ==,
                        json_object_get_int64(ui_get(test->original, "targetMs")));
        g_assert_cmpint(json_object_get_int64(ui_get(edited, "revision")), ==, 2);
        json_object_put(test->records);
        test->records = NULL;
        test->original = edited;
        test->title = "Changed rule";
        test->kind = "every";
        g_assert_true(schedule_select(dialog, "Edited without moving"));
        g_idle_add(schedule_fill, test);
        click(dialog, "修改…");
    } else if (phase == 8) {
        UiJson *request = ui_op("schedule.get");
        ui_string(request, "id", ui_text(test->original, "id"));
        UiJson *rescheduled = schedule_get(test, request);
        g_assert_cmpstr(ui_text(rescheduled, "title"), ==, "Changed rule");
        g_assert_cmpstr(ui_text(ui_get(rescheduled, "timing"), "kind"), ==, "every");
        g_assert_cmpint(json_object_get_int64(ui_get(rescheduled, "targetMs")), >,
                        json_object_get_int64(ui_get(test->original, "targetMs")));
        json_object_put(test->original);
        test->original = rescheduled;
        test->kind = NULL;
        test->alter_before_save = TRUE;
        test->title = "Stale title that must not save";
        g_assert_true(schedule_select(dialog, "Changed rule"));
        g_idle_add(schedule_fill, test);
        click(dialog, "修改…");
    } else if (phase == 9) {
        json_object_put(test->original);
        test->original = NULL;
        click(dialog, "刷新");
    } else {
        g_assert_true(schedule_select(dialog, "Another editor won"));
        g_assert_false(schedule_select(dialog, "Stale title that must not save"));
        click(dialog, "关闭");
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static gboolean schedule_confirm(gpointer unused)
{
    (void)unused;
    GList *windows = gtk_window_list_toplevels();
    GtkWidget *confirm = NULL;
    for (GList *item = windows; item && !confirm; item = item->next)
        if (GTK_IS_MESSAGE_DIALOG(item->data) && gtk_widget_get_visible(item->data))
            confirm = item->data;
    g_list_free(windows);
    g_assert_nonnull(confirm);
    click(confirm, "取消定时任务");
    return G_SOURCE_REMOVE;
}

static gboolean schedule_cancel(gpointer data)
{
    GtkWidget *dialog = schedule_dialog("定时任务");
    gboolean *confirmed = data;
    if (!*confirmed) {
        g_assert_true(schedule_select(dialog, "Another editor won"));
        g_idle_add(schedule_confirm, NULL);
        click(dialog, "取消任务…");
        *confirmed = TRUE;
        return G_SOURCE_CONTINUE;
    }
    g_assert_false(schedule_select(dialog, "Another editor won"));
    click(dialog, "关闭");
    return G_SOURCE_REMOVE;
}

static void schedule_panel_fixture(LinuxClient *client, const char *work)
{
    g_assert_true(dc_add_chat(client->store, "visible", "Visible", work));
    g_assert_true(dc_add_chat(client->store, "other", "Other", work));
    UiJson *other = ui_op("schedule.create");
    ui_string(other, "chat", "other");
    ui_string(other, "title", "Other chat reminder");
    ui_string(other, "prompt", "Other chat prompt");
    json_object_object_add(other, "timing", json_tokener_parse("{\"kind\":\"after\",\"seconds\":3600}"));
    json_object_put(ui_call(client, UI_WORKSPACE, other));
    GtkWidget *chat = copilot_chat_new(client);
    gtk_stack_add_named(client->pages, chat, "chat");
    client->chat_id = g_strdup("visible");
    gtk_widget_show_all(GTK_WIDGET(client->window));
    copilot_chat_refresh(client);
    ScheduleFixture test = {.client = client};
    g_timeout_add(50, schedule_verify_panel, &test);
    click(chat, "schedule.open");
    gboolean confirmed = FALSE;
    g_timeout_add(50, schedule_cancel, &confirmed);
    click(chat, "schedule.open");
    UiJson *records = schedule_get(&test, ui_op("schedule.list"));
    g_assert_cmpuint(json_object_array_length(records), ==, 5);
    json_object_put(records);
    g_print("PASS GTK native six-rule create, scope, timed list, text edit, timing replacement, stale refusal and explicit cancellation\n");
}
