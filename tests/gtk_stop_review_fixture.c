/* Drive the production GTK widgets against the shared Stop/review model fixture. */
#define main dunlin_gtk_main
#include "../dunlin-copilot/linux/main.c"
#undef main

typedef gboolean (*WidgetMatch)(GtkWidget *, const char *);

static GtkWidget *find_widget(GtkWidget *root, WidgetMatch match, const char *value)
{
    if (match(root, value)) return root;
    if (!GTK_IS_CONTAINER(root)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(root));
    GtkWidget *found = NULL;
    for (GList *child = children; child && !found; child = child->next)
        found = find_widget(child->data, match, value);
    g_list_free(children);
    return found;
}

static gboolean button_named(GtkWidget *widget, const char *label)
{
    return GTK_IS_BUTTON(widget) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), label);
}

static gboolean named(GtkWidget *widget, const char *name)
{
    return !g_strcmp0(gtk_widget_get_name(widget), name);
}

static gboolean mapped_tree(GtkWidget *widget, const char *unused)
{
    (void)unused;
    return GTK_IS_TREE_VIEW(widget) && gtk_widget_get_mapped(widget);
}

static gboolean select_fixture_chat(GtkTreeModel *model, GtkTreePath *path,
                                    GtkTreeIter *iter, gpointer userdata)
{
    char *id = NULL;
    gtk_tree_model_get(model, iter, 1, &id, -1); /* Conversation sidebar ID column. */
    gboolean match = !g_strcmp0(id, "owned-chat");
    g_free(id);
    if (match) {
        GtkTreeView *tree = GTK_TREE_VIEW(userdata);
        gtk_tree_view_expand_to_path(tree, path);
        gtk_tree_view_set_cursor(tree, path, NULL, FALSE);
    }
    return match;
}

static gboolean visible_text(GtkWidget *widget, const char *text)
{
    return GTK_IS_LABEL(widget) && gtk_widget_get_mapped(widget) &&
           strstr(gtk_label_get_text(GTK_LABEL(widget)), text);
}

static GtkWidget *window_named(const char *title)
{
    GList *windows = gtk_window_list_toplevels();
    GtkWidget *found = NULL;
    for (GList *item = windows; item && !found; item = item->next) {
        GtkWidget *window = item->data;
        if (gtk_widget_get_mapped(window) &&
            !g_strcmp0(gtk_window_get_title(GTK_WINDOW(window)), title))
            found = window;
    }
    g_list_free(windows);
    return found;
}

static void send_prompt(GtkWidget *window, GtkWidget *send, const char *prompt)
{
    GtkWidget *input = find_widget(window, named, "chat-input");
    g_assert_true(GTK_IS_TEXT_VIEW(input));
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(input)), prompt, -1);
    gtk_button_clicked(GTK_BUTTON(send));
}

static gboolean drive(gpointer unused)
{
    (void)unused;
    static int phase;
    static gint64 deadline;
    if (!deadline) deadline = g_get_monotonic_time() + 35 * G_TIME_SPAN_SECOND;
    if (g_get_monotonic_time() > deadline)
        g_error("Timed out in GTK Stop fixture phase %d", phase);
    GtkWidget *window = window_named("Dunlin Copilot");
    if (!window) return G_SOURCE_CONTINUE;
    GtkWidget *send = find_widget(window, button_named, "发送");
    GtkWidget *stop = find_widget(window, button_named, "停止");
    GtkWidget *review = window_named("工具需要授权");
    gboolean ready = send && gtk_widget_get_sensitive(send) && gtk_widget_get_mapped(send);
    gboolean can_stop = stop && gtk_widget_get_sensitive(stop) && gtk_widget_get_mapped(stop);
    switch (phase) {
    case 0:
        if (!ready) {
            GtkWidget *tree = find_widget(window, mapped_tree, NULL);
            if (tree)
                gtk_tree_model_foreach(gtk_tree_view_get_model(GTK_TREE_VIEW(tree)), select_fixture_chat, tree);
        } else {
            phase++;
            send_prompt(window, send, "fixture baseline");
        }
        break;
    case 1:
        if (ready && find_widget(window, visible_text, "KEPT_BEFORE_STOP")) {
            phase++;
            send_prompt(window, send, "fixture hold review");
        }
        break;
    case 2:
        if (review && can_stop) {
            phase++;
            gtk_button_clicked(GTK_BUTTON(stop));
        }
        break;
    case 3:
        if (!review && ready) {
            g_print("PASS GTK Stop dismisses the pending native review\n");
            phase++;
            send_prompt(window, send, "fixture hold stream");
        }
        break;
    case 4:
        if (can_stop && find_widget(window, visible_text, "TEMPORARY_STOP_TEXT")) {
            phase++;
            gtk_button_clicked(GTK_BUTTON(stop));
        }
        break;
    case 5:
        if (ready) {
            g_assert_null(find_widget(window, visible_text, "TEMPORARY_STOP_TEXT"));
            g_assert_nonnull(find_widget(window, visible_text, "KEPT_BEFORE_STOP"));
            g_print("PASS GTK Stop clears the visible stream and keeps the prior reply\n");
            phase++;
            send_prompt(window, send, "fixture after stop");
        }
        break;
    case 6:
        if (ready && find_widget(window, visible_text, "KEPT_AFTER_STOP")) {
            gtk_window_close(GTK_WINDOW(window));
            return G_SOURCE_REMOVE;
        }
        break;
    }
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv)
{
    g_timeout_add(50, drive, NULL);
    return dunlin_gtk_main(argc, argv);
}
