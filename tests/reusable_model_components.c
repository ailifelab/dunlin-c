#include "dunlin/model_credentials.h"
#include "dunlin/provider_catalog.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef struct {int reads,resolves;const char *secret;} host;
static int load(void *raw,const char *ref,char **out){host *h=raw;h->reads++;assert(!strcmp(ref,"opaque-reference"));*out=h->secret?strdup(h->secret):NULL;return 1;}
static int custom(void *raw,const char *mode,const char *ref,char **out,int *error){host *h=raw;h->resolves++;(void)ref;(void)error;if(strcmp(mode,"alternate-host-plan"))return 0;*out=strdup("alternate-host-owned-token");return 1;}
int main(void){
 host a={0,0,"fixture-token"};dc_model_vault vault={&a,load,NULL};dc_credential_resolver_v1 plugin={&a,custom};int error=-1;char *value=dc_model_credential_resolve("none",NULL,NULL,NULL,0,&error);assert(value&&!*value&&a.reads==0);free(value);
 value=dc_model_credential_resolve("bearer","opaque-reference",&vault,NULL,0,&error);assert(value&&!strcmp(value,"fixture-token")&&a.reads==1);free(value);
 value=dc_model_credential_resolve("alternate-host-plan","opaque-reference",&vault,&plugin,1,&error);assert(value&&!strcmp(value,"alternate-host-owned-token")&&a.reads==1&&a.resolves==1);free(value);
 assert(!dc_model_credential_resolve("unknown-plan","opaque-reference",&vault,NULL,0,&error)&&error==DC_CREDENTIAL_SIGN_IN&&a.reads==1);
 a.secret="invalid\nsecret";assert(!dc_model_credential_resolve("auto","opaque-reference",&vault,NULL,0,&error)&&error==DC_CREDENTIAL_INVALID);
 struct json_object *providers=json_tokener_parse("[{\"id\":\"p\",\"routeID\":\"local-code\"},{\"id\":\"other\"}]");
 struct json_object *models=json_tokener_parse("[{\"id\":\"first\",\"providerID\":\"p\",\"model\":\"actual-model\",\"name\":\"Visible name\",\"chatVisible\":false},{\"id\":\"second\",\"providerID\":\"other\",\"model\":\"actual-model\"}]");
 char *before=strdup(json_object_to_json_string_ext(models,JSON_C_TO_STRING_PLAIN));struct json_object *match=NULL;
 assert(dc_provider_catalog_find(providers,models,"local-code","actual-model",&match)==DC_CATALOG_MATCH&&match==json_object_array_get_idx(models,0));
 assert(dc_provider_catalog_find(providers,models,"p","Visible name",&match)==DC_CATALOG_MATCH);
 assert(dc_provider_catalog_find(providers,models,"missing","actual-model",&match)==DC_CATALOG_PROVIDER_MISSING&&!match);
 assert(dc_provider_catalog_find(providers,models,"p","missing",&match)==DC_CATALOG_MODEL_MISSING&&!match);
 assert(!strcmp(before,json_object_to_json_string_ext(models,JSON_C_TO_STRING_PLAIN)));free(before);
 json_object_array_add(models,json_tokener_parse("{\"id\":\"third\",\"providerID\":\"p\",\"model\":\"another\",\"name\":\"actual-model\"}"));
 assert(dc_provider_catalog_find(providers,models,"p","actual-model",&match)==DC_CATALOG_AMBIGUOUS&&!match);
 json_object_put(models);json_object_put(providers);
 puts("PASS alternate standalone host: opaque vault, pluggable plan resolver, no implicit auth fallback, exact scoped lookup and ambiguity rejection; no filesystem/SQLite/UI/OS account modules linked");
}
