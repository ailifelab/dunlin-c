#include "dunlin/provider_catalog.h"
#include <json-c/json.h>
#include <string.h>
static const char *text(struct json_object *o,const char *key){struct json_object *v=NULL;if(!json_object_object_get_ex(o,key,&v)||!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static int equal(const char *a,const char *b){return a&&b&&!strcmp(a,b);}
int dc_provider_catalog_find(struct json_object *providers,struct json_object *models,const char *code,const char *name,struct json_object **match){
 if(match)*match=NULL;
 if(!match||!code||!*code||strlen(code)>256||!name||!*name||strlen(name)>512||!json_object_is_type(providers,json_type_array)||!json_object_is_type(models,json_type_array)||json_object_array_length(providers)>256||json_object_array_length(models)>4096)return DC_CATALOG_INVALID;
 struct json_object *provider=NULL;size_t found=0;
 for(size_t i=0;i<json_object_array_length(providers);i++){struct json_object *row=json_object_array_get_idx(providers,i);if(equal(code,text(row,"id"))||equal(code,text(row,"routeID"))){provider=row;found++;}}
 if(found>1)return DC_CATALOG_AMBIGUOUS;if(!found)return DC_CATALOG_PROVIDER_MISSING;
 const char *id=text(provider,"id");if(!id||!*id)return DC_CATALOG_INVALID;
 found=0;
 for(size_t i=0;i<json_object_array_length(models);i++){
  struct json_object *row=json_object_array_get_idx(models,i);
  if(equal(id,text(row,"providerID"))&&(equal(name,text(row,"id"))||equal(name,text(row,"model"))||equal(name,text(row,"name")))){*match=row;found++;}
 }
 if(found==1)return DC_CATALOG_MATCH;*match=NULL;return found?DC_CATALOG_AMBIGUOUS:DC_CATALOG_MODEL_MISSING;
}
