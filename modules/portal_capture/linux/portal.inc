/* Compile once in a Linux host translation unit linked to gio-2.0.
 * Request contract: xdg-desktop-portal Screenshot/Request; sender/token scoped,
 * subscribe before method call, tolerate older returned paths without accepting
 * another request's response. No application paths, UI, file reads or deletion. */
#include "dunlin/portal_capture_linux.h"
#include <gio/gio.h>
#include <string.h>
struct dc_portal_capture {gint refs;GDBusConnection *bus;GCancellable *cancel;char *parent,*prefix,*predicted,*handle;GHashTable *early;guint signal;GSource *timer;gboolean done,interactive;dc_portal_capture_done callback;void *user;};
static void pc_ref(dc_portal_capture *c){g_atomic_int_inc(&c->refs);}
static void pc_unref(gpointer raw){dc_portal_capture *c=raw;if(!g_atomic_int_dec_and_test(&c->refs))return;g_clear_object(&c->bus);g_clear_object(&c->cancel);g_free(c->parent);g_free(c->prefix);g_free(c->predicted);g_free(c->handle);g_hash_table_destroy(c->early);g_free(c);}
static void pc_close(dc_portal_capture *c,const char *path){if(c->bus&&path&&g_str_has_prefix(path,"/org/freedesktop/portal/desktop/request/"))g_dbus_connection_call(c->bus,"org.freedesktop.portal.Desktop",path,"org.freedesktop.portal.Request","Close",NULL,NULL,G_DBUS_CALL_FLAGS_NONE,5000,NULL,NULL,NULL);}
static void pc_finish(dc_portal_capture *c,dc_portal_capture_status status,const char *uri){
 if(c->done){return;}
 pc_ref(c);c->done=TRUE;if(c->timer){g_source_destroy(c->timer);g_source_unref(c->timer);c->timer=NULL;}if(c->signal){g_dbus_connection_signal_unsubscribe(c->bus,c->signal);c->signal=0;}g_cancellable_cancel(c->cancel);dc_portal_capture_done callback=c->callback;void *user=c->user;c->callback=NULL;c->user=NULL;if(callback)callback(user,status,uri);pc_unref(c);
}
static void pc_response(dc_portal_capture *c,GVariant *parameters){
 guint code;GVariant *results=NULL;g_variant_get(parameters,"(u@a{sv})",&code,&results);const char *uri=NULL;
 if(code==0&&g_variant_lookup(results,"uri","&s",&uri)&&uri&&*uri&&strlen(uri)<=8192)pc_finish(c,DC_PORTAL_CAPTURE_OK,uri);
 else pc_finish(c,code==1?DC_PORTAL_CAPTURE_CANCELLED:DC_PORTAL_CAPTURE_FAILED,NULL);
 g_variant_unref(results);
}
static void pc_signal(GDBusConnection *bus,const gchar *sender,const gchar *path,const gchar *interface,const gchar *signal,GVariant *parameters,gpointer raw){
 (void)bus;(void)sender;(void)interface;(void)signal;dc_portal_capture *c=raw;if(c->done||!g_variant_is_of_type(parameters,G_VARIANT_TYPE("(ua{sv})"))||g_variant_get_size(parameters)>16384)return;
 if(c->handle){if(!strcmp(path,c->handle))pc_response(c,parameters);}
 else if(!strcmp(path,c->predicted))pc_response(c,parameters);
 else if(g_str_has_prefix(path,"/org/freedesktop/portal/desktop/request/")&&g_hash_table_size(c->early)<8)g_hash_table_replace(c->early,g_strdup(path),g_variant_ref(parameters));
}
static void pc_called(GObject *object,GAsyncResult *result,gpointer raw){
 dc_portal_capture *c=raw;GError *error=NULL;GVariant *reply=g_dbus_connection_call_finish(G_DBUS_CONNECTION(object),result,&error);
 if(reply){const char *handle;g_variant_get(reply,"(&o)",&handle);if(g_str_has_prefix(handle,"/org/freedesktop/portal/desktop/request/")){g_free(c->handle);c->handle=g_strdup(handle);if(c->done)pc_close(c,c->handle);else {GVariant *early=g_hash_table_lookup(c->early,c->handle);if(early){g_variant_ref(early);pc_response(c,early);g_variant_unref(early);}g_hash_table_remove_all(c->early);}}else pc_finish(c,DC_PORTAL_CAPTURE_FAILED,NULL);g_variant_unref(reply);}
 else if(!c->done)pc_finish(c,g_error_matches(error,G_IO_ERROR,G_IO_ERROR_CANCELLED)?DC_PORTAL_CAPTURE_CANCELLED:DC_PORTAL_CAPTURE_FAILED,NULL);
 g_clear_error(&error);pc_unref(c);
}
static void pc_connected(GObject *object,GAsyncResult *result,gpointer raw){
 (void)object;dc_portal_capture *c=raw;GError *error=NULL;GDBusConnection *bus=g_bus_get_finish(result,&error);
 if(bus&&!c->done){c->bus=bus;const char *unique=g_dbus_connection_get_unique_name(bus);char *sender=g_strdup(unique&&*unique==':'?unique+1:unique);if(!sender){pc_finish(c,DC_PORTAL_CAPTURE_FAILED,NULL);pc_unref(c);return;}g_strdelimit(sender,".",'_');c->prefix=g_strdup_printf("/org/freedesktop/portal/desktop/request/%s/",sender);g_free(sender);char *uuid=g_uuid_string_random();g_strdelimit(uuid,"-",'_');char *token=g_strconcat("dcapture_",uuid,NULL);g_free(uuid);c->predicted=g_strconcat(c->prefix,token,NULL);
  pc_ref(c);c->signal=g_dbus_connection_signal_subscribe(bus,"org.freedesktop.portal.Desktop","org.freedesktop.portal.Request","Response",NULL,NULL,G_DBUS_SIGNAL_FLAGS_NONE,pc_signal,c,pc_unref);
  GVariantBuilder opts;g_variant_builder_init(&opts,G_VARIANT_TYPE_VARDICT);g_variant_builder_add(&opts,"{sv}","handle_token",g_variant_new_string(token));g_variant_builder_add(&opts,"{sv}","modal",g_variant_new_boolean(TRUE));g_variant_builder_add(&opts,"{sv}","interactive",g_variant_new_boolean(c->interactive));g_free(token);pc_ref(c);g_dbus_connection_call(bus,"org.freedesktop.portal.Desktop","/org/freedesktop/portal/desktop","org.freedesktop.portal.Screenshot","Screenshot",g_variant_new("(s@a{sv})",c->parent,g_variant_builder_end(&opts)),G_VARIANT_TYPE("(o)"),G_DBUS_CALL_FLAGS_NONE,30000,NULL,pc_called,c);
 }else {g_clear_object(&bus);if(!c->done)pc_finish(c,DC_PORTAL_CAPTURE_FAILED,NULL);}g_clear_error(&error);pc_unref(c);
}
static gboolean pc_timeout(gpointer raw){dc_portal_capture *c=raw;GSource *source=c->timer;c->timer=NULL;if(source)g_source_unref(source);pc_close(c,c->handle?c->handle:c->predicted);pc_finish(c,DC_PORTAL_CAPTURE_TIMEOUT,NULL);return G_SOURCE_REMOVE;}
dc_portal_capture *dc_portal_capture_begin_with_options(const char *parent,const dc_portal_capture_options *options,dc_portal_capture_done done,void *user){
 if(!options||!parent||strlen(parent)>1024||!done||options->timeout_ms<100||options->timeout_ms>600000||(options->interactive!=0&&options->interactive!=1))return NULL;
 unsigned timeout=options->timeout_ms;
 dc_portal_capture *c=g_new0(dc_portal_capture,1);c->refs=1;c->interactive=options->interactive;c->parent=g_strdup(parent);c->callback=done;c->user=user;c->cancel=g_cancellable_new();c->early=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,(GDestroyNotify)g_variant_unref);pc_ref(c);c->timer=g_timeout_source_new(timeout);g_source_set_callback(c->timer,pc_timeout,c,pc_unref);g_source_attach(c->timer,g_main_context_get_thread_default());pc_ref(c);g_bus_get(G_BUS_TYPE_SESSION,c->cancel,pc_connected,c);return c;
}
dc_portal_capture *dc_portal_capture_begin(const char *parent,unsigned timeout,dc_portal_capture_done done,void *user){dc_portal_capture_options options={timeout,1};return dc_portal_capture_begin_with_options(parent,&options,done,user);}
void dc_portal_capture_cancel(dc_portal_capture *c){if(!c||c->done)return;pc_close(c,c->handle?c->handle:c->predicted);pc_finish(c,DC_PORTAL_CAPTURE_CANCELLED,NULL);}
void dc_portal_capture_free(dc_portal_capture *c){if(!c)return;c->callback=NULL;c->user=NULL;dc_portal_capture_cancel(c);pc_unref(c);}
