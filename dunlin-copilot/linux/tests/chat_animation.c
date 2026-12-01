#include "rich_message.h"
#include "ui.h"
#include <errno.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#include <webkit2/webkit2.h>

GtkWidget *ui_label(const gchar *text){return gtk_label_new(text);}
static GtkWidget *find(GtkWidget *widget,const char *name){
    if(!strcmp(gtk_widget_get_name(widget),name))return widget;
    if(!GTK_IS_CONTAINER(widget))return NULL;
    GtkWidget *found=NULL;GList *children=gtk_container_get_children(GTK_CONTAINER(widget));
    for(GList *child=children;child&&!found;child=child->next)found=find(child->data,name);
    g_list_free(children);return found;
}
static gboolean requested(GSocketService *server,GSocketConnection *connection,GObject *source,gpointer raw){
    (void)server;(void)connection;(void)source;(*(guint *)raw)++;return TRUE;
}
static cairo_surface_t *snapshot;
static gboolean snapshot_done;
static void snapshot_ready(GObject *view,GAsyncResult *result,gpointer unused){
    (void)unused;
    snapshot=webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(view),result,NULL);
    snapshot_done=TRUE;
}
static void tick(void){while(g_main_context_iteration(NULL,FALSE)){}g_usleep(10000);}
#if WEBKIT_CHECK_VERSION(2,40,0)
static guint probe_directories(void){
    GDir *directory=g_dir_open(g_get_tmp_dir(),0,NULL);
    g_assert_nonnull(directory);
    guint count=0;
    const char *entry;
    while((entry=g_dir_read_name(directory)))
        if(g_str_has_prefix(entry,"dunlin-animation-"))count++;
    g_dir_close(directory);
    return count;
}
static pid_t wait_for_pending_probe(const char *marker){
    gint64 deadline=g_get_monotonic_time()+8*G_TIME_SPAN_SECOND;
    gchar *pid_text=NULL;
    while(!g_file_get_contents(marker,&pid_text,NULL,NULL)&&g_get_monotonic_time()<deadline)
        tick();
    g_assert_nonnull(pid_text);
    gint64 pid=g_ascii_strtoll(pid_text,NULL,10);
    g_free(pid_text);
    g_assert_cmpint(pid,>,1);
    g_assert_cmpint(kill(pid,0),==,0);
    g_assert_cmpuint(probe_directories(),==,1);
    return (pid_t)pid;
}
static void wait_for_probe_cleanup(GtkWidget *reply,pid_t pid){
    gint64 deadline=g_get_monotonic_time()+8*G_TIME_SPAN_SECOND;
    int probe_status=0,probe_error=0;
    guint directories=0;
    while(g_get_monotonic_time()<deadline){
        g_assert_null(find(reply,"chat.animation.player"));
        probe_status=kill(pid,0);
        probe_error=probe_status==-1?errno:0;
        directories=probe_directories();
        if(probe_error==ESRCH&&directories==0)return;
        tick();
    }
    g_error("Canceled animation probe was not reaped or left a temporary directory "
            "(pid %ld, errno %d, directories %u)",(long)pid,probe_error,directories);
}
static void test_pending_probe(GtkWidget *window,GtkWidget *reply,GtkWidget *toggle,const char *marker){
    gtk_button_clicked(GTK_BUTTON(toggle));
    pid_t stopped=wait_for_pending_probe(marker);
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(toggle)),==,"停止");
    g_assert_null(find(reply,"chat.animation.player"));
    gtk_button_clicked(GTK_BUTTON(toggle));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(toggle)),==,"播放");
    wait_for_probe_cleanup(reply,stopped);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(find(reply,"chat.animation.notice"))),==,"");
    g_assert_nonnull(find(reply,"reply-code-scroll"));
    g_assert_cmpint(g_unlink(marker),==,0);
    g_print("PASS Stop preserves the source and returns to Play after reaping the held probe\n");

    gtk_button_clicked(GTK_BUTTON(toggle));
    pid_t destroyed=wait_for_pending_probe(marker);
    g_assert_cmpint(destroyed,!=,stopped);
    /* Keep the destroyed widget observable until the subprocess callback returns. */
    g_object_ref(reply);
    gtk_widget_destroy(window);
    wait_for_probe_cleanup(reply,destroyed);
    g_object_unref(reply);
    g_assert_cmpint(g_unlink(marker),==,0);
    g_print("PASS Stop and window destruction reap held probes and remove their temporary directories\n");
}
#endif
static void position_changed(GtkAdjustment *scroll,gpointer data){
    gboolean *following=data;
    double end=gtk_adjustment_get_upper(scroll)-gtk_adjustment_get_page_size(scroll);
    *following=end-gtk_adjustment_get_value(scroll)<24;
}
static void extent_changed(GtkAdjustment *scroll,gpointer data){
    gboolean *following=data;
    if(*following)
        gtk_adjustment_set_value(scroll,gtk_adjustment_get_upper(scroll)-gtk_adjustment_get_page_size(scroll));
}
int main(int argc,char **argv){
    if(argc==2&&!strcmp(argv[1],DUNLIN_ANIMATION_PROBE_ARG)){
#if WEBKIT_CHECK_VERSION(2,40,0)
        const char *marker=g_getenv("DUNLIN_TEST_ANIMATION_PENDING");
        if(marker){
            gchar *pid=g_strdup_printf("%ld",(long)getpid());
            g_assert_true(g_file_set_contents(marker,pid,-1,NULL));
            g_free(pid);
            alarm(30); /* Bound the child lifetime even if the test aborts. */
            for(;;)pause();
        }
#endif
        return copilot_animation_probe_run();
    }
    gtk_init(&argc,&argv);
    guint requests=0;
    GSocketService *listener=g_socket_service_new();
    guint16 port=g_socket_listener_add_any_inet_port(G_SOCKET_LISTENER(listener),NULL,NULL);
    g_assert_cmpint(port,>,0);
    g_signal_connect(listener,"incoming",G_CALLBACK(requested),&requests);
    g_socket_service_start(listener);
    gchar *html=g_strdup_printf("<!doctype html><html><head></head><body><canvas width='64' height='64'></canvas>"
        "<img src='http://127.0.0.1:%u/image'><script>"
        "fetch('http://127.0.0.1:%u/fetch').catch(()=>{});"
        "const c=document.querySelector('canvas').getContext('2d');let n=0;"
        "function frame(){c.fillStyle=++n>1?'#00ff00':'#ff0000';c.fillRect(0,0,64,64);requestAnimationFrame(frame)}"
        "requestAnimationFrame(frame);</script></body></html>",port,port);
    gchar *message=g_strdup_printf("~~~html\n%s\n~~~",html);
    GtkWidget *window=gtk_window_new(GTK_WINDOW_TOPLEVEL),*reply=copilot_rich_message_new(message);
    gtk_window_set_default_size(GTK_WINDOW(window),270,330);
    GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll),reply);
    GtkWidget *viewport=gtk_bin_get_child(GTK_BIN(scroll));
    GtkAdjustment *position=gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll));
    gboolean following=TRUE;
    g_signal_connect(position,"changed",G_CALLBACK(extent_changed),&following);
    g_signal_connect(position,"value-changed",G_CALLBACK(position_changed),&following);
    gtk_container_add(GTK_CONTAINER(window),scroll);gtk_widget_show_all(window);
    GtkWidget *toggle=find(reply,"chat.animation.toggle");
    g_assert_nonnull(toggle);
    g_assert_null(find(reply,"chat.animation.player"));
    g_assert_nonnull(find(reply,"reply-code-scroll"));
#if WEBKIT_CHECK_VERSION(2,40,0)
    const char *marker=g_getenv("DUNLIN_TEST_ANIMATION_PENDING");
    if(marker){
        test_pending_probe(window,reply,toggle,marker);
        g_assert_cmpuint(requests,==,0);
        g_socket_service_stop(listener);g_object_unref(listener);g_free(message);g_free(html);
        return 0;
    }
#endif
    if(g_getenv("DUNLIN_TEST_ANIMATION_NO_TEMP")){
        gtk_button_clicked(GTK_BUTTON(toggle));
        g_assert_null(find(reply,"chat.animation.player"));
        const char *notice=gtk_label_get_text(GTK_LABEL(find(reply,"chat.animation.notice")));
        g_assert_cmpstr(notice,==,"无法建立动画隔离环境。");
        gtk_widget_destroy(window);
        g_socket_service_stop(listener);g_object_unref(listener);g_free(message);g_free(html);
        g_print("PASS GTK animation initialization failure retains source and shows feedback\n");
        return 0;
    }
    gtk_button_clicked(GTK_BUTTON(toggle));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(toggle)),==,"停止");
    gtk_button_clicked(GTK_BUTTON(toggle)); /* Cancel compilation. */
    g_assert_null(find(reply,"chat.animation.player"));
    gtk_button_clicked(GTK_BUTTON(toggle));
    gint64 start_deadline=g_get_monotonic_time()+20*G_TIME_SPAN_SECOND;
    GtkWidget *view=NULL;
    while(!(view=find(reply,"chat.animation.player"))&&g_get_monotonic_time()<start_deadline)
        tick();
    g_assert_nonnull(view);
    g_assert_true(webkit_web_context_is_ephemeral(webkit_web_view_get_context(WEBKIT_WEB_VIEW(view))));
    gboolean green=FALSE;
    gint64 deadline=g_get_monotonic_time()+20*G_TIME_SPAN_SECOND;
    while(!green&&g_get_monotonic_time()<deadline){
        for(int i=0;i<15;i++)tick();
        snapshot_done=FALSE;
        webkit_web_view_get_snapshot(WEBKIT_WEB_VIEW(view),WEBKIT_SNAPSHOT_REGION_VISIBLE,
                                     WEBKIT_SNAPSHOT_OPTIONS_NONE,NULL,snapshot_ready,NULL);
        while(!snapshot_done&&g_get_monotonic_time()<deadline)tick();
        if(snapshot&&cairo_surface_get_type(snapshot)==CAIRO_SURFACE_TYPE_IMAGE){
            cairo_surface_flush(snapshot);
            if(cairo_image_surface_get_width(snapshot)>24&&cairo_image_surface_get_height(snapshot)>24){
                const guint32 *row=(const guint32 *)(cairo_image_surface_get_data(snapshot)+
                    24*cairo_image_surface_get_stride(snapshot));
                green=row[24]==0xff00ff00;
            }
        }
        if(snapshot)cairo_surface_destroy(snapshot);
        snapshot=NULL;
    }
    if(!green)g_printerr("animation status: %s\n",gtk_label_get_text(GTK_LABEL(find(reply,"chat.animation.notice"))));
    g_assert_true(green);
    gint y=0;
    g_assert_true(gtk_widget_translate_coordinates(toggle,viewport,0,0,NULL,&y));
    g_assert_cmpint(y,>=,0);
    g_assert_cmpint(y+gtk_widget_get_allocated_height(toggle),<=,gtk_widget_get_allocated_height(viewport));
    g_assert_cmpuint(requests,==,0);
    gtk_button_clicked(GTK_BUTTON(toggle));
    g_assert_null(find(reply,"chat.animation.player"));
    g_assert_nonnull(find(reply,"reply-code-scroll"));
    gtk_widget_destroy(window);
    GtkWidget *bare=copilot_rich_message_new(html);g_object_ref_sink(bare);
    g_assert_nonnull(find(bare,"chat.animation.toggle"));
    gtk_widget_destroy(bare);g_object_unref(bare);
    GtkWidget *incomplete=copilot_rich_message_new("~~~html\n<html><head></head><canvas>");
    g_object_ref_sink(incomplete);g_assert_null(find(incomplete,"chat.animation.toggle"));
    gtk_widget_destroy(incomplete);g_object_unref(incomplete);
    for(int i=0;i<25;i++)tick();
    g_assert_cmpuint(requests,==,0);
    g_socket_service_stop(listener);g_object_unref(listener);g_free(message);g_free(html);
    g_print("PASS explicit GTK WebKit playback, animated pixels, ephemeral view, stop/retry, source and no loopback traffic\n");
    return 0;
}
