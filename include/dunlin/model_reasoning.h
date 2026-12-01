#ifndef DUNLIN_MODEL_REASONING_H
#define DUNLIN_MODEL_REASONING_H
#include "dunlin/compact/protocol.h"
#include <json-c/json.h>
#include <string.h>
/* Catalog declarations only. Unknown capabilities never enable controls. */
static inline void dc_catalog_reasoning(struct json_object *target,struct json_object *row) {
    struct json_object *caps=NULL,*effort=NULL;
    json_object_object_get_ex(row,"reasoning_capabilities",&caps);
    if(!caps && json_object_object_get_ex(row,"effort",&effort))json_object_object_get_ex(effort,"supported_levels",&caps);
    if(!caps)json_object_object_get_ex(row,"reasoning_levels",&caps);
    if(!caps)json_object_object_get_ex(row,"reasoning_efforts",&caps);
    if(!caps)json_object_object_get_ex(row,"supported_reasoning_levels",&caps);
    if(!caps)json_object_object_get_ex(row,"supported_reasoning_efforts",&caps);
    if(!json_object_is_type(caps,json_type_array)||json_object_array_length(caps)>16)return;
    struct json_object *safe=json_object_new_array();unsigned seen=0;
    for(size_t i=0;i<json_object_array_length(caps);i++){
        struct json_object *v=json_object_array_get_idx(caps,i),*name=v;
        if(json_object_is_type(v,json_type_object))json_object_object_get_ex(v,"effort",&name);
        if(!json_object_is_type(name,json_type_string))continue;
        const char *s=json_object_get_string(name);
        if(strlen(s)!=(size_t)json_object_get_string_len(name))continue;
        unsigned bit=dunlin_reasoning_capability(s);
        if(bit && !(seen&bit)){seen|=bit;json_object_array_add(safe,json_object_new_string(s));}
    }
    if(json_object_array_length(caps) && !seen){json_object_put(safe);return;}
    json_object_object_add(target,"reasoningCapabilities",safe);
}
/* Explicit server metadata, not name-based modality/thinking inference. */
static inline void dc_catalog_inputs(struct json_object *target,struct json_object *row,int omlx){
    struct json_object *modalities=NULL,*kind=NULL,*thinking=NULL;
    json_object_object_get_ex(row,"input_modalities",&modalities);
    if(json_object_is_type(modalities,json_type_array)&&json_object_array_length(modalities)<=2){
        int text=0,image=0,valid=1;
        for(size_t i=0;i<json_object_array_length(modalities);i++){
            struct json_object *v=json_object_array_get_idx(modalities,i);
            if(!json_object_is_type(v,json_type_string)){valid=0;break;}
            const char *name=json_object_get_string(v);
            if(strlen(name)!=(size_t)json_object_get_string_len(v)){valid=0;break;}
            if(!strcmp(name,"text")&&!text)text=1;else if(!strcmp(name,"image")&&!image)image=1;else valid=0;
        }
        if(valid&&text){struct json_object *safe=json_object_new_array();json_object_array_add(safe,json_object_new_string("text"));if(image)json_object_array_add(safe,json_object_new_string("image"));json_object_object_add(target,"inputModalities",safe);}
    }
    if(!omlx)return;
    json_object_object_get_ex(row,"model_type",&kind);
    struct json_object *known_inputs=NULL;
    if(json_object_is_type(kind,json_type_string)&&!json_object_object_get_ex(target,"inputModalities",&known_inputs)&&strlen(json_object_get_string(kind))==(size_t)json_object_get_string_len(kind)){
        const char *type=json_object_get_string(kind);
        if(!strcmp(type,"vlm")||!strcmp(type,"llm")){
            struct json_object *safe=json_object_new_array();json_object_array_add(safe,json_object_new_string("text"));
            if(!strcmp(type,"vlm"))json_object_array_add(safe,json_object_new_string("image"));
            json_object_object_add(target,"inputModalities",safe);
        }
    }
    if(json_object_object_get_ex(row,"thinking_default",&thinking)&&json_object_is_type(thinking,json_type_boolean))
        json_object_object_add(target,"thinkingToggleSupported",json_object_new_boolean(1));
}

/* Moonshot Open Platform documents these exact IDs and origin. This fallback
 * is not applied to local/proxy services or arbitrary similarly named models.
 * https://platform.kimi.com/docs/guide/use-reasoning-effort (2026-11-15). */
static inline void dc_catalog_kimi_api(struct json_object *target,const char *endpoint,const char *id){
    struct json_object *existing=NULL;
    if(!endpoint||!id||json_object_object_get_ex(target,"reasoningCapabilities",&existing))return;
    if(strcmp(endpoint,"https://api.moonshot.cn/v1")&&strcmp(endpoint,"https://api.moonshot.ai/v1"))return;
    if(strcmp(id,"kimi-k3")&&strcmp(id,"kimi-k3.1-pro")&&strcmp(id,"kimi-k3.1-pro-highspeed"))return;
    struct json_object *caps=json_object_new_array();const char *levels[]={"low","high","max"};
    for(unsigned i=0;i<3;i++)json_object_array_add(caps,json_object_new_string(levels[i]));
    json_object_object_add(target,"reasoningCapabilities",caps);
}
#endif
