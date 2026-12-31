#ifndef DC_CREDENTIAL_ROUTE_H
#define DC_CREDENTIAL_ROUTE_H
#include <json-c/json.h>
#include <string.h>

/* 只看调用方持有的同一版配置，不读取密钥。缺失、损坏或归属不唯一时拒绝维护。 */
static inline struct json_object *dc_route_field(struct json_object *row,const char *key){
    struct json_object *value=NULL;
    if(json_object_is_type(row,json_type_object))json_object_object_get_ex(row,key,&value);
    return value;
}
static inline const char *dc_route_string(struct json_object *row,const char *key){
    struct json_object *value=dc_route_field(row,key);
    if(!json_object_is_type(value,json_type_string))return "";
    const char *s=json_object_get_string(value);
    return s&&strlen(s)==(size_t)json_object_get_string_len(value)?s:"";
}
static inline int dc_credential_route_separate(struct json_object *registry,const char *section,
                                                const char *id,const char *ref){
    const char *const sections[]={"providers","models"};
    if(!ref||!*ref||(section&&(!id||!*id)))return 0;
    for(unsigned i=0;i<2;i++){
        struct json_object *rows=dc_route_field(registry,sections[i]);
        if(!json_object_is_type(rows,json_type_array))return 0;
        for(size_t n=0;n<json_object_array_length(rows);n++){
            struct json_object *other=json_object_array_get_idx(rows,n);
            const char *row=dc_route_string(other,"id"),*provider=dc_route_string(other,"providerID");
            if(!*row)return 0;
            /* 隶属本服务商的模型跟随它的凭据，不算另一条独立连接。 */
            if(section&&((!strcmp(section,sections[i])&&!strcmp(row,id))||
               (i&&!strcmp(section,"providers")&&!strcmp(provider,id))))continue;
            if(!strcmp(dc_route_string(other,"credentialID"),ref)||!strcmp(row,ref)||!strcmp(provider,ref))return 0;
        }
    }
    return 1;
}
static inline int dc_credential_route_managed(struct json_object *registry,const char *section,
                                              const char *id,const char *ref){
    if(!section||(strcmp(section,"models")&&strcmp(section,"providers"))||
       !dc_credential_route_separate(registry,section,id,ref))return 0;
    struct json_object *rows=dc_route_field(registry,section);
    int found=0;
    for(size_t n=0;n<json_object_array_length(rows);n++){
        struct json_object *row=json_object_array_get_idx(rows,n);
        if(strcmp(dc_route_string(row,"id"),id))continue;
        const char *auth=dc_route_string(row,"authentication"),*key=dc_route_string(row,"credentialID");
        struct json_object *revision=dc_route_field(row,"credentialRevision");
        /* 兼容没有显式认证方式的旧配置，仍须有已保存凭据的版本。 */
        struct json_object *mode=NULL;
        if(!json_object_object_get_ex(row,"authentication",&mode))auth="auto";
        if(found||*dc_route_string(row,"providerID")||strcmp(*key?key:id,ref)||
           (strcmp(auth,"bearer")&&(strcmp(auth,"auto")||!json_object_is_type(revision,json_type_int)||
                                     json_object_get_int64(revision)<1)))return 0;
        found=1;
    }
    return found;
}
/* 只回收由 Command 分配且所属连接已换代的显式 API 密钥。返回值借用自 before。
 * 快照仅证明配置归属。宿主还需等到提交成功，再核对待恢复回合和签名授权。 */
static inline const char *dc_credential_rotation_source(struct json_object *before,struct json_object *next,
                                                         const char *section,const char *id,const char *replacement){
    if(!section||!id||!*id||!replacement||!*replacement)return NULL;
    struct json_object *rows=dc_route_field(before,section);
    if(!json_object_is_type(rows,json_type_array))return NULL;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        struct json_object *prior=json_object_array_get_idx(rows,i);
        if(strcmp(dc_route_string(prior,"id"),id))continue;
        const char *ref=dc_route_string(prior,"credentialID");
        if(strlen(ref)!=34||strncmp(ref,"ck",2)||strspn(ref+2,"0123456789abcdef")!=32||
           strcmp(dc_route_string(prior,"authentication"),"bearer")||
           !dc_credential_route_managed(before,section,id,ref)||
           !dc_credential_route_separate(before,NULL,NULL,replacement)||
           !dc_credential_route_managed(next,section,id,replacement)||
           !dc_credential_route_separate(next,NULL,NULL,ref))return NULL;
        return ref;
    }
    return NULL;
}
#endif
