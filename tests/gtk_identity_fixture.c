/* Run the real GTK application while a private fixture drives its actual widgets. */
#define main dunlin_gtk_main
#include "../dunlin-copilot/linux/main.c"
#undef main
#include <glib/gstdio.h>

static GtkWidget *find_control(GtkWidget *node, const char *key)
{
    if (!g_strcmp0(gtk_widget_get_name(node), key) ||
        (GTK_IS_BUTTON(node) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(node)), key))) return node;
    if (!GTK_IS_CONTAINER(node)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(node));
    GtkWidget *found = NULL;
    for (GList *item = children; item && !found; item = item->next)
        found = find_control(item->data, key);
    g_list_free(children);
    return found;
}

static GtkWidget *window_named(const char *title, gboolean message_only)
{
    GList *windows = gtk_window_list_toplevels();
    GtkWidget *match = NULL;
    for (GList *item = windows; item; item = item->next) {
        GtkWidget *window = item->data;
        if (!gtk_widget_get_visible(window)) continue;
        if ((message_only && GTK_IS_MESSAGE_DIALOG(window)) ||
            (!message_only && !g_strcmp0(gtk_window_get_title(GTK_WINDOW(window)), title))) {
            match = window;
            break;
        }
    }
    g_list_free(windows);
    return match;
}

static GtkWidget *find_combo(GtkWidget *node)
{
    if (GTK_IS_COMBO_BOX(node)) return node;
    if (!GTK_IS_CONTAINER(node)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(node));
    GtkWidget *combo = NULL;
    for (GList *item = children; item && !combo; item = item->next)
        combo = find_combo(item->data);
    g_list_free(children);
    return combo;
}

static gboolean confirm_switch(gpointer unused)
{
    (void)unused;
    GtkWidget *dialog = window_named(NULL, TRUE);
    g_assert_nonnull(dialog);
    GtkWidget *button = find_control(dialog, "停止并切换");
    g_assert_true(GTK_IS_BUTTON(button));
    gtk_button_clicked(GTK_BUTTON(button));
    return G_SOURCE_REMOVE;
}

static gboolean select_identity(gpointer argument)
{
    const char *action = argument;
    GtkWidget *dialog = window_named("身份与家庭", FALSE);
    g_assert_true(GTK_IS_DIALOG(dialog));
    GtkWidget *combo = find_combo(dialog);
    g_assert_nonnull(combo);
    g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), action[0] == 'a' ? "local" : "fixture-b"));
    if (strchr(action, '+')) g_idle_add(confirm_switch, NULL);
    gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    return G_SOURCE_REMOVE;
}

static gboolean drive(gpointer argument)
{
    const char *path = argument;
    char *action = NULL;
    if (!g_file_get_contents(path, &action, NULL, NULL)) return G_SOURCE_CONTINUE;
    g_assert_cmpint(g_unlink(path), ==, 0);
    GtkWidget *window = window_named("Dunlin Copilot", FALSE);
    g_assert_true(GTK_IS_APPLICATION_WINDOW(window));
    if (!strcmp(action, "close")) {
        gtk_window_close(GTK_WINDOW(window));
    } else if (!strcmp(action, "send")) {
        GtkWidget *editor = find_control(window, "chat-input");
        GtkWidget *send = find_control(window, "发送");
        g_assert_true(GTK_IS_TEXT_VIEW(editor));
        g_assert_true(GTK_IS_BUTTON(send));
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), "hold local chat", -1);
        gtk_button_clicked(GTK_BUTTON(send));
    } else {
        g_assert_true(!strcmp(action, "a") || !strcmp(action, "a+") ||
                      !strcmp(action, "b") || !strcmp(action, "b+"));
        GtkWidget *button = find_control(window, "当前身份");
        g_assert_true(GTK_IS_BUTTON(button));
        g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, select_identity, g_strdup(action), g_free);
        gtk_button_clicked(GTK_BUTTON(button));
    }
    g_free(action);
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv)
{
    const char *path = g_getenv("DUNLIN_TEST_IDENTITY_ACTION");
    g_assert_nonnull(path);
    g_timeout_add(80, drive, (gpointer)path);
    return dunlin_gtk_main(argc, argv);
}
