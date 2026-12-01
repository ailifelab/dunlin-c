#include "../modules/image_resource/gtk/screenshot.h"
#include "dunlin/image_resource.h"
#include <string.h>
int main(void){
 GError *error=NULL;gchar *root=g_dir_make_tmp("owned-normalize-XXXXXX",&error);g_assert_no_error(error);gchar *path=g_build_filename(root,"original.png",NULL);
 GdkPixbuf *image=gdk_pixbuf_new(GDK_COLORSPACE_RGB,TRUE,8,1600,1000);g_assert_nonnull(image);guchar *pixels=gdk_pixbuf_get_pixels(image);GRand *rng=g_rand_new_with_seed(20261116);
 for(gint i=0;i<gdk_pixbuf_get_rowstride(image)*1000;i++)pixels[i]=(guchar)g_rand_int(rng);
 g_rand_free(rng);g_assert_true(gdk_pixbuf_save(image,path,"png",&error,NULL));g_assert_no_error(error);g_object_unref(image);
 gchar *original=NULL;gsize original_n=0;g_assert_true(g_file_get_contents(path,&original,&original_n,&error));g_assert_no_error(error);gboolean resized=FALSE;
 gchar *out=dl_gtk_screenshot_prepare(path,DL_IMAGE_MAX_DIMENSION,DL_IMAGE_MAX_BYTES,&resized,&error);g_assert_no_error(error);g_assert_nonnull(out);g_assert_true(resized);
 gchar *bytes=NULL;gsize n=0;g_assert_true(g_file_get_contents(out,&bytes,&n,&error));g_assert_no_error(error);g_assert_cmpuint(n,<=,DL_IMAGE_MAX_BYTES);gint w=0,h=0;g_assert_nonnull(gdk_pixbuf_get_file_info(out,&w,&h));g_assert_cmpint(w,<=,1024);g_assert_cmpint(h,<=,1024);g_assert_cmpint(w,>,h);g_free(bytes);
 g_assert_true(g_file_get_contents(path,&bytes,&n,&error));g_assert_no_error(error);g_assert_cmpuint(n,==,original_n);g_assert_true(!memcmp(bytes,original,n));g_free(bytes);g_free(original);
 gchar *directory=g_path_get_dirname(out);GStatBuf st;g_assert_cmpint(g_stat(directory,&st),==,0);g_assert_cmpint(st.st_mode&077,==,0);g_assert_cmpint(g_unlink(out),==,0);g_assert_cmpint(g_rmdir(directory),==,0);g_free(out);g_free(directory);
 g_assert_true(g_file_set_contents(path,"not png",-1,&error));g_assert_no_error(error);out=dl_gtk_screenshot_prepare(path,1024,1048576,NULL,&error);g_assert_null(out);g_assert_nonnull(error);g_clear_error(&error);g_unlink(path);g_rmdir(root);g_free(path);g_free(root);
 g_print("PASS proportional screenshot normalization respects dimension/byte limits, original unchanged, private temporary staging cleaned; invalid image rejected\n");return 0;
}
