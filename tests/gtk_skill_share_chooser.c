#define _GNU_SOURCE
#include <dlfcn.h>
#include <gtk/gtk.h>
#include <string.h>

/* The headless test supplies the one path a user would pick. The production
 * dialog still returns its selection through the real GTK implementation. */
typedef struct {
    GtkDialog *dialog;
    gchar *path;
    guint attempts;
} Selection;

static gboolean choose(gpointer raw)
{
    Selection *selection=raw;
    GtkFileChooser *chooser=GTK_FILE_CHOOSER(selection->dialog);
    if(!selection->attempts++)gtk_file_chooser_set_filename(chooser,selection->path);
    gchar *path=gtk_file_chooser_get_filename(chooser);
    gboolean ready=g_strcmp0(path,selection->path)==0;
    g_free(path);
    if(ready||selection->attempts==50)
        gtk_dialog_response(selection->dialog,ready?GTK_RESPONSE_ACCEPT:GTK_RESPONSE_CANCEL);
    return G_SOURCE_CONTINUE;
}

gint gtk_dialog_run(GtkDialog *dialog)
{
    gint (*run_dialog)(GtkDialog *)=dlsym(RTLD_NEXT,"gtk_dialog_run");
    const char *control=g_getenv("DUNLIN_TEST_SHARE_CHOOSER");
    const char *title=gtk_window_get_title(GTK_WINDOW(dialog));
    gchar *path=NULL;
    if(!control||g_strcmp0(title,"选择 Skill 分享副本")||!GTK_IS_FILE_CHOOSER(dialog)||
       !g_file_get_contents(control,&path,NULL,NULL))
        return run_dialog(dialog);
    Selection selection={.dialog=dialog,.path=path};
    guint source=g_timeout_add(100,choose,&selection);
    gint response=run_dialog(dialog);
    g_source_remove(source);
    g_free(path);
    return response;
}
