#define _POSIX_C_SOURCE 200809L
#include "native_vault_optional.h"
#include <libsecret/secret.h>
#include <stdlib.h>
#include <string.h>
static SecretSchema schema(dc_linux_vault *s){SecretSchema v={.name=s->service,.flags=SECRET_SCHEMA_NONE,.attributes={{"workspace",SECRET_SCHEMA_ATTRIBUTE_STRING},{"credential",SECRET_SCHEMA_ATTRIBUTE_STRING},{NULL,0}}};return v;}
int dc_linux_vault_load(void *raw,const char *id,char **out){
 dc_linux_vault *s=raw;if(!s||!s->service||!s->directory||!id||!out)return 0;*out=NULL;GError *error=NULL;SecretSchema shape=schema(s);gchar *scope=g_compute_checksum_for_string(G_CHECKSUM_SHA256,s->directory,-1);if(!scope)return 0;
 gchar *value=secret_password_lookup_sync(&shape,NULL,&error,"workspace",scope,"credential",id,NULL);g_free(scope);s->status=error?error->code:0;
 if(error){g_clear_error(&error);if(value)secret_password_free(value);return 0;}
 if(value){*out=strdup(value);secret_password_free(value);if(!*out)return 0;}return 1;
}
static SecretItem *unlocked_item(dc_linux_vault *s,const char *id,SecretSearchFlags flags,GCancellable *cancel,gboolean *missing){
 if(!s||!s->service||!s->directory||!id)return NULL;
 gchar *scope=g_compute_checksum_for_string(G_CHECKSUM_SHA256,s->directory,-1);if(!scope)return NULL;
 SecretSchema shape=schema(s);GError *error=NULL;
 GHashTable *attributes=secret_attributes_build(&shape,"workspace",scope,"credential",id,NULL);g_free(scope);
 if(!attributes)return NULL;
 SecretService *service=secret_service_get_sync(SECRET_SERVICE_OPEN_SESSION,cancel,&error);
 GList *items=service?secret_service_search_sync(service,&shape,attributes,SECRET_SEARCH_ALL|flags,cancel,&error):NULL;
 if(missing)*missing=service&&!error&&!items;
 SecretItem *item=NULL;
 if(!error&&items&&!items->next&&!secret_item_get_locked(items->data))item=g_object_ref(items->data);
 if(items)g_list_free_full(items,g_object_unref);
 if(service)g_object_unref(service);
 g_hash_table_unref(attributes);s->status=error?error->code:0;g_clear_error(&error);
 return item;
}
static int load_unlocked(dc_linux_vault *vault,const char *id,char **out,GCancellable *cancel,int optional){
 if(!out)return 0;
 *out=NULL;
 gboolean missing=FALSE;
 SecretItem *item=unlocked_item(vault,id,SECRET_SEARCH_LOAD_SECRETS,cancel,&missing);
 if(!item)return optional&&missing;
 SecretValue *secret=secret_item_get_secret(item);
 if(secret){
  gsize length=0;const gchar *value=secret_value_get(secret,&length);
  if(value&&length&&length<=16384&&!memchr(value,0,length))*out=strndup(value,length);
  secret_value_unref(secret);
 }
 g_object_unref(item);
 return *out!=NULL;
}
int dc_linux_vault_load_unlocked(void *raw,const char *id,char **out){
 return load_unlocked(raw,id,out,NULL,0);
}
int dc_linux_vault_load_optional_unlocked(dc_linux_vault *vault,const char *id,char **out,GCancellable *cancel){
 return load_unlocked(vault,id,out,cancel,1);
}
int dc_linux_vault_save_unlocked(void *raw,const char *id,const char *value){
 if(!value||!*value||strlen(value)>16384||strpbrk(value,"\r\n"))return 0;
 SecretItem *item=unlocked_item(raw,id,0,NULL,NULL);if(!item)return 0;
 SecretValue *secret=secret_value_new(value,-1,"text/plain");
 GError *error=NULL;
 int ok=secret&&secret_item_set_secret_sync(item,secret,NULL,&error);
 if(secret)secret_value_unref(secret);
 g_object_unref(item);
 ((dc_linux_vault *)raw)->status=error?error->code:0;g_clear_error(&error);
 return ok;
}
int dc_linux_vault_save(void *raw,const char *id,const char *value){
 dc_linux_vault *s=raw;if(!s||!s->service||!s->directory||!id||(value&&(strlen(value)>16384||strpbrk(value,"\r\n"))))return 0;GError *error=NULL;SecretSchema shape=schema(s);gchar *scope=g_compute_checksum_for_string(G_CHECKSUM_SHA256,s->directory,-1);if(!scope)return 0;
 gboolean ok;if(value&&*value)ok=secret_password_store_sync(&shape,SECRET_COLLECTION_DEFAULT,"Model credential",value,NULL,&error,"workspace",scope,"credential",id,NULL);
 else {secret_password_clear_sync(&shape,NULL,&error,"workspace",scope,"credential",id,NULL);ok=error==NULL;}
 g_free(scope);s->status=error?error->code:0;g_clear_error(&error);return ok;
}
