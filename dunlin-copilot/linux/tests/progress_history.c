#include "ui.h"
#include <string.h>

/* Run the production dialog against an already-open owned read-only fixture. */
void copilot_status(LinuxClient *client,const char *message) {
    (void)client;
    g_error("progress fixture received a UI error: %s",message);
}

static gboolean contains(GtkWidget *widget,const char *text) {
    if(GTK_IS_LABEL(widget)&&strstr(gtk_label_get_text(GTK_LABEL(widget)),text))return TRUE;
    if(!GTK_IS_CONTAINER(widget))return FALSE;
    GList *children=gtk_container_get_children(GTK_CONTAINER(widget));
    gboolean found=FALSE;
    for(GList *row=children;row&&!found;row=row->next)found=contains(row->data,text);
    g_list_free(children);
    return found;
}

static gboolean inspect(gpointer data) {
    gboolean project=GPOINTER_TO_INT(data);
    const char *name=project?"agents.project-progress":"chat.progress-history";
    GList *windows=gtk_window_list_toplevels();
    GtkWidget *dialog=NULL;
    for(GList *w=windows;w;w=w->next)
        if(!strcmp(gtk_widget_get_name(w->data),name))dialog=w->data;
    g_list_free(windows);
    g_assert_nonnull(dialog);
    g_assert_true(contains(dialog,"Inspect fixture"));
    if(project){
        g_assert_true(contains(dialog,"已取消"));
        g_assert_true(contains(dialog,"失败"));
        g_assert_true(contains(dialog,"未完成"));
    }else{
        g_assert_true(contains(dialog,"新回合清除进度"));
        g_assert_true(contains(dialog,"提议 #"));
        g_assert_true(contains(dialog,"已标记完成"));
    }
    gtk_dialog_response(GTK_DIALOG(dialog),GTK_RESPONSE_CLOSE);
    return G_SOURCE_REMOVE;
}

int main(int argc,char **argv) {
    g_assert_cmpint(argc,==,4);
    gtk_init(&argc,&argv);
    LinuxClient client={0};
    client.data_dir=argv[1];
    client.window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));
    gtk_widget_show(GTK_WIDGET(client.window));
    for(int project=0;project<2;project++){
        g_idle_add(inspect,GINT_TO_POINTER(project));
        ui_task_progress_history(&client,GTK_WIDGET(client.window),argv[2+project],project);
        g_print("PASS visible GTK %s from the current SDK with exact committed steps\n",project?"project progress":"Todo history");
    }
    gtk_widget_destroy(GTK_WIDGET(client.window));
    return 0;
}
