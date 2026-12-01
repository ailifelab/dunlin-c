/* Drive only the nested credential dialog in the real GTK application. */
#define main dunlin_gtk_main
#include "../dunlin-copilot/linux/main.c"
#undef main
#include <glib/gstdio.h>

static GtkWidget *password_entry(GtkWidget *node)
{
    if (GTK_IS_ENTRY(node) && !gtk_entry_get_visibility(GTK_ENTRY(node))) return node;
    if (!GTK_IS_CONTAINER(node)) return NULL;
    GList *children = gtk_container_get_children(GTK_CONTAINER(node));
    GtkWidget *entry = NULL;
    for (GList *child = children; child && !entry; child = child->next)
        entry = password_entry(child->data);
    g_list_free(children);
    return entry;
}

static gboolean credential_action(gpointer argument)
{
    const char *path = argument;
    if (!g_file_test(path, G_FILE_TEST_EXISTS)) return G_SOURCE_CONTINUE;

    GList *windows = gtk_window_list_toplevels();
    GtkWidget *dialog = NULL;
    for (GList *item = windows; item && !dialog; item = item->next) {
        GtkWidget *window = item->data;
        if (GTK_IS_DIALOG(window) && gtk_widget_get_visible(window) &&
            !g_strcmp0(gtk_window_get_title(GTK_WINDOW(window)), "MCP 凭据"))
            dialog = window;
    }
    g_list_free(windows);
    if (!dialog) return G_SOURCE_CONTINUE;

    char *action = NULL;
    g_assert_true(g_file_get_contents(path, &action, NULL, NULL));
    g_assert_true((action[0] == '+' && action[1]) || !strcmp(action, "-"));
    gboolean save = action[0] == '+';
    if (save) {
        GtkWidget *entry = password_entry(dialog);
        g_assert_nonnull(entry);
        gtk_entry_set_text(GTK_ENTRY(entry), action + 1);
    }
    g_free(action);
    gtk_dialog_response(GTK_DIALOG(dialog), save ? GTK_RESPONSE_ACCEPT : GTK_RESPONSE_REJECT);
    g_assert_cmpint(g_unlink(path), ==, 0);
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv)
{
    const char *path = g_getenv("DUNLIN_TEST_MCP_CREDENTIAL_ACTION");
    g_assert_nonnull(path);
    g_timeout_add(60, credential_action, (gpointer)path);
    return dunlin_gtk_main(argc, argv);
}
