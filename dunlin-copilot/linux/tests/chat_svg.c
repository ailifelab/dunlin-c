#include "rich_message.h"
#include "ui.h"
#include <string.h>

/* The fixture links the production renderer and provides its label factory. */
GtkWidget *ui_label(const gchar *text){return gtk_label_new(text);}

static GtkWidget *find(GtkWidget *widget,const char *needle,gboolean label){
    if(label){
        if(GTK_IS_LABEL(widget)&&strstr(gtk_label_get_text(GTK_LABEL(widget)),needle))return widget;
    }else if(!strcmp(gtk_widget_get_name(widget),needle))return widget;
    if(!GTK_IS_CONTAINER(widget))return NULL;
    GtkWidget *found=NULL;
    GList *children=gtk_container_get_children(GTK_CONTAINER(widget));
    for(GList *child=children;child&&!found;child=child->next)found=find(child->data,needle,label);
    g_list_free(children);
    return found;
}
static void fallback(const char *message,const char *fragment){
    GtkWidget *reply=copilot_rich_message_new(message);
    g_object_ref_sink(reply);
    g_assert_null(find(reply,"reply-svg-preview",FALSE));
    g_assert_nonnull(find(reply,"reply-svg-fallback",FALSE));
    g_assert_nonnull(find(reply,fragment,TRUE));
    gtk_widget_destroy(reply);
    g_object_unref(reply);
}
int main(int argc,char **argv){
    gtk_init(&argc,&argv);
    const char *svg="<svg width=\"480\" height=\"320\"><defs><linearGradient id=\"paint\"><stop offset=\"0\" stop-color=\"red\"/>"
        "<stop offset=\"1\" stop-color=\"red\"/></linearGradient></defs><rect width=\"480\" height=\"320\" fill=\"url(#paint)\"/></svg>";
    char *message=g_strdup_printf("图\n~~~image/svg+xml  \n%s\n~~~\n完成",svg);
    GtkWidget *window=gtk_offscreen_window_new(),*reply=copilot_rich_message_new(message);
    g_free(message);
    gtk_window_set_default_size(GTK_WINDOW(window),220,360);
    gtk_container_add(GTK_CONTAINER(window),reply);gtk_widget_show_all(window);
    while(gtk_events_pending())gtk_main_iteration();
    GtkWidget *preview=find(reply,"reply-svg-preview",FALSE);
    g_assert_nonnull(preview);
    g_assert_cmpint(gtk_widget_get_allocated_width(preview),<=,220);
    GdkPixbuf *pixels=g_object_get_data(G_OBJECT(preview),"reply.svg.pixels");
    g_assert_nonnull(pixels);
    g_assert_cmpint(gdk_pixbuf_get_width(pixels),==,384);
    g_assert_cmpint(gdk_pixbuf_get_height(pixels),==,256);
    const guchar *pixel=gdk_pixbuf_read_pixels(pixels)+128*gdk_pixbuf_get_rowstride(pixels)+
        192*gdk_pixbuf_get_n_channels(pixels);
    g_assert_cmpint(pixel[0],>,240);
    g_assert_cmpint(pixel[1],<,10);
    cairo_surface_t *surface=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,220,256);
    cairo_t *cr=cairo_create(surface);
    gtk_widget_draw(preview,cr);
    cairo_surface_flush(surface);
    const guint32 *scan=(const guint32 *)(cairo_image_surface_get_data(surface)+
        50*cairo_image_surface_get_stride(surface));
    g_assert_cmphex(scan[110],==,0xffff0000);
    cairo_destroy(cr);cairo_surface_destroy(surface);
    g_assert_nonnull(find(reply,svg,TRUE));
    gtk_widget_destroy(window);
    GtkWidget *bare=copilot_rich_message_new(" <svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"12\"><rect width=\"24\" height=\"12\"/></svg> ");
    g_object_ref_sink(bare);
    g_assert_nonnull(find(bare,"reply-svg-preview",FALSE));
    gtk_widget_destroy(bare);g_object_unref(bare);
    fallback("~~~svg\n<svg width=\"24\" height=\"12\"/>","<svg");
    fallback("<svg width=\"24\" height=\"12\"><script>alert(1)</script></svg>","script");
    fallback("<svg width=\"24\" height=\"12\"><rect fill=\"url(https://invalid.example/a)\"/></svg>","https:");
    fallback("<svg width=\"24\" height=\"12\"><rect fill=\"&#117;rl(https://invalid.example/a)\"/></svg>","https:");
    fallback("<svg onload=\"alert(1)\"/>","onload");
    fallback("<svg><!DOCTYPE svg></svg>","DOCTYPE");
    fallback("<svg><g></svg>","<g>");
    fallback("<svg width=\"100000\" height=\"100000\"/>","100000");
    GString *deep=g_string_new("<svg width=\"24\" height=\"12\">");
    for(int i=0;i<32;i++)g_string_append(deep,"<g>");
    for(int i=0;i<32;i++)g_string_append(deep,"</g>");
    g_string_append(deep,"</svg>");fallback(deep->str,"<g>");g_string_free(deep,TRUE);
    g_print("PASS GTK SVG pixels, bounded narrow preview, gradients, source and unsafe/incomplete fallback\n");
    return 0;
}
