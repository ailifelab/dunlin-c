#ifndef DL_GTK_SCREENSHOT_H
#define DL_GTK_SCREENSHOT_H
/* Optional GdkPixbuf host adapter. No model, chat, credential or kernel state.
 * Returns a private temporary PNG, at most max_side/max_bytes, or NULL.
 * Caller unlinks returned file and parent directory. Source is never changed.
 * Intended for a screenshot URI already authorized by the desktop portal. */
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib/gstdio.h>
static gchar *dl_gtk_screenshot_prepare(const gchar *source, gint max_side,
                                       gsize max_bytes, gboolean *resized, GError **error) {
    if(resized)*resized=FALSE;
    if(!source||max_side<1||!max_bytes)return NULL;
    GStatBuf st;gint w=0,h=0;
    if(g_stat(source,&st)||!S_ISREG(st.st_mode)||st.st_size<1||st.st_size>33554432||
       !gdk_pixbuf_get_file_info(source,&w,&h)||w<1||h<1||(guint64)w*h>67108864){
        g_set_error_literal(error,G_FILE_ERROR,G_FILE_ERROR_INVAL,"Screenshot input exceeds safe decoding limits");return NULL;
    }
    gint side=MAX(w,h),target=MIN(side,max_side);
    GdkPixbuf *image=gdk_pixbuf_new_from_file_at_scale(source,target,target,TRUE,error);
    if(!image)return NULL;
    gchar *bytes=NULL;gsize length=0;gboolean changed=side>max_side;
    while(TRUE){
        if(!gdk_pixbuf_save_to_buffer(image,&bytes,&length,"png",error,NULL)){g_object_unref(image);return NULL;}
        if(length<=max_bytes)break;
        g_free(bytes);bytes=NULL;
        w=gdk_pixbuf_get_width(image);h=gdk_pixbuf_get_height(image);
        if(MAX(w,h)<=64){g_set_error_literal(error,G_FILE_ERROR,G_FILE_ERROR_NOSPC,"Screenshot cannot fit attachment limit");g_object_unref(image);return NULL;}
        GdkPixbuf *smaller=gdk_pixbuf_scale_simple(image,MAX(1,w*3/4),MAX(1,h*3/4),GDK_INTERP_BILINEAR);
        g_object_unref(image);image=smaller;changed=TRUE;
        if(!image){g_set_error_literal(error,G_FILE_ERROR,G_FILE_ERROR_NOMEM,"Screenshot resize failed");return NULL;}
    }
    g_object_unref(image);gchar *directory=g_dir_make_tmp("dunlin-screenshot-XXXXXX",error),*path=NULL;
    if(directory){path=g_build_filename(directory,"截图.png",NULL);if(!g_file_set_contents(path,bytes,length,error)){g_unlink(path);g_clear_pointer(&path,g_free);g_rmdir(directory);}g_free(directory);}
    g_free(bytes);if(resized)*resized=changed;return path;
}
#endif
