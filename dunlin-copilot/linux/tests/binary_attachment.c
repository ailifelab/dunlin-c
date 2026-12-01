/* Drive the real GTK queue/export paths against an isolated Desktop store. */
#include "../chat.c"

void copilot_status(LinuxClient *client, const gchar *message) {
    (void)client;
    g_error("Unexpected chat failure: %s",message);
}

enum export_action { SAVE_FILE, CANCEL_FILE, STALE_FILE };
typedef struct {
    const char *path;
    LinuxClient *client;
    enum export_action action;
    unsigned step;
    gint64 deadline;
} fixture;

static GtkWidget *dialog_named(const char *title) {
    GList *windows=gtk_window_list_toplevels();
    GtkWidget *found=NULL;
    for(GList *item=windows;item;item=item->next) {
        GtkWidget *window=GTK_WIDGET(item->data);
        if(GTK_IS_DIALOG(window)&&gtk_widget_get_visible(window)&&
           !g_strcmp0(gtk_window_get_title(GTK_WINDOW(window)),title)){
            found=window;
            break;
        }
    }
    g_list_free(windows);
    return found;
}

static gboolean drive_export(gpointer user) {
    fixture *f=user;
    g_assert_true(g_get_monotonic_time()<f->deadline);
    GtkWidget *preview=dialog_named("owned.bin");
    GtkWidget *chooser=dialog_named("保存原文件");
    if(f->step==0&&preview){
        f->step++;
        gtk_dialog_response(GTK_DIALOG(preview),GTK_RESPONSE_ACCEPT);
    }else if(f->step==1&&chooser){
        g_assert_true(gtk_window_get_transient_for(GTK_WINDOW(chooser))==GTK_WINDOW(preview));
        g_autofree char *directory=g_path_get_dirname(f->path);
        g_autofree char *name=g_path_get_basename(f->path);
        g_assert_true(gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser),directory));
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser),name);
        f->step++;
    }else if(f->step==2&&chooser){
        g_autofree char *candidate=gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
        if(g_strcmp0(candidate,f->path))return G_SOURCE_CONTINUE;
        if(f->action==STALE_FILE)f->client->transition++;
        f->step++;
        gtk_dialog_response(GTK_DIALOG(chooser),f->action==CANCEL_FILE?GTK_RESPONSE_CANCEL:GTK_RESPONSE_ACCEPT);
    }else if(f->step==3&&!chooser&&preview){
        f->step++;
        gtk_dialog_response(GTK_DIALOG(preview),GTK_RESPONSE_CLOSE);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

int main(int argc,char **argv) {
    gtk_init(&argc,&argv);
    g_assert_cmpint(argc,==,2);
    g_autofree char *source=g_build_filename(argv[1],"owned.bin",NULL);
    g_autofree char *state=g_build_filename(argv[1],"state",NULL);
    const char expected[]={0,(char)255,(char)128,7,'x'};
    g_assert_true(g_file_set_contents(source,expected,sizeof expected,NULL));
    g_assert_cmpint(g_mkdir_with_parents(state,0700),==,0);
    LinuxClient client={.chat_id="owned"};
    client.store=dc_open(state);
    g_assert_nonnull(client.store);
    g_assert_true(dc_add_chat(client.store,"owned","Owned binary",argv[1]));
    g_mutex_init(&client.lock);
    client.window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));
    gtk_widget_show(GTK_WIDGET(client.window));
    ChatUI ui={.client=&client};
    g_assert_true(queue_file(&ui,source));
    Json *r=request("attachments.pendingList");
    put(r,"chat","owned");
    Json *list=call(&ui,r,NULL);
    Json *items=get(list,"items");
    g_assert_cmpuint(json_object_array_length(items),==,1);
    Json *item=json_object_array_get_idx(items,0);
    g_assert_cmpstr(str(item,"format"),==,"file");
    r=request("attachments.readQueued");
    put(r,"chat","owned");
    put(r,"id",str(item,"id"));
    Json *payload=call(&ui,r,NULL);
    g_assert_nonnull(payload);
    json_object_put(list);
    const char *targets[]={"saved.bin","cancelled.bin","stale.bin"};
    for(unsigned i=0;i<G_N_ELEMENTS(targets);i++){
        g_autofree char *path=g_build_filename(argv[1],targets[i],NULL);
        fixture f={.path=path,.client=&client,.action=(enum export_action)i,
                   .deadline=g_get_monotonic_time()+10*G_TIME_SPAN_SECOND};
        g_timeout_add(25,drive_export,&f);
        g_assert_false(preview_attachment(&ui,payload,FALSE));
        g_assert_cmpuint(f.step,==,4);
        if(f.action==SAVE_FILE){
            g_autofree char *bytes=NULL;
            gsize size=0;
            g_assert_true(g_file_get_contents(path,&bytes,&size,NULL));
            g_assert_cmpuint(size,==,sizeof expected);
            g_assert_true(!memcmp(bytes,expected,size));
        }else g_assert_false(g_file_test(path,G_FILE_TEST_EXISTS));
    }
    puts("PASS GTK queue and attachment details save exact bytes; chooser cancel and stale owner create no file");
    json_object_put(payload);
    gtk_widget_destroy(GTK_WIDGET(client.window));
    g_mutex_clear(&client.lock);
    dc_close(client.store);
    return 0;
}
