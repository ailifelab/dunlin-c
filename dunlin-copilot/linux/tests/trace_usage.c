#include "../activity.c"

/* Exercise the same text and GTK row used by the native trajectory page. */
static void check(const char *source, const char *expected) {
    J *item = json_tokener_parse(source);
    g_assert_nonnull(item);
    gchar *detail = trace_summary(item);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_object_ref_sink(box);
    GtkWidget *row = ui_row(box, "fixture model", detail);
    g_free(detail);

    GList *children = gtk_container_get_children(GTK_CONTAINER(row));
    GtkWidget *text = children->data;
    g_list_free(children);
    children = gtk_container_get_children(GTK_CONTAINER(text));
    GtkWidget *label = g_list_nth_data(children, 1);
    g_assert_true(GTK_IS_LABEL(label));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(label)), ==, expected);
    g_list_free(children);

    gtk_widget_destroy(box);
    g_object_unref(box);
    json_object_put(item);
}

int main(int argc, char **argv) {
    gtk_init(&argc, &argv);
    check("{\"status\":\"completed\",\"usage\":{\"totalTokens\":168,\"inputTokens\":137,\"outputTokens\":31}}",
          "completed · 用量 · 共 168 Token · 输入 137 Token · 输出 31 Token");
    check("{\"status\":\"recording\",\"usage\":{\"outputTokens\":0,\"partial\":true}}",
          "recording · 已记录用量 · 输出 0 Token");
    check("{\"status\":\"completed\",\"usage\":{\"totalTokens\":5000000000}}",
          "completed · 用量 · 共 5000000000 Token");
    check("{\"status\":\"completed\",\"usage\":{\"inputTokens\":-1,\"totalTokens\":\"168\"}}",
          "completed · 未报告 Token 用量");
    check("{\"status\":\"interrupted\"}", "interrupted · 未报告 Token 用量");
    g_print("PASS GTK trajectory token labels for complete, partial, zero, large, invalid and absent usage\n");
    return 0;
}
