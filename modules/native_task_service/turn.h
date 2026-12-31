#ifndef DUNLIN_NATIVE_TASK_TURN_H
#define DUNLIN_NATIVE_TASK_TURN_H
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <string.h>
#include <stdint.h>

/* 仅本机 Command 调用。跨进程只携带经过预览的选择，不将文件或原文写进任务记录。
 * 文件是否仍固定、原文是否属于本对话，以及内容是否未变，必须在使用时由桌面服务核对。 */
#define DC_TURN_MAX 32768
static inline int dc_turn_sha(const char *s){
    return s&&strlen(s)==64&&strspn(s,"0123456789abcdef")==64;
}
/* 旧版只传摘要。位置必须使用与整理记录一致的非负十进制表示。 */
static inline int dc_turn_original(const char *key){
#ifdef __APPLE__
    const char *colon=key?strchr(key,':'):NULL;
    if(colon){
        size_t n=(size_t)(colon-key);
        return n>0&&n<=19&&(n==1||key[0]!='0')&&strspn(key,"0123456789")==n&&
            (n<19||strncmp(key,"9223372036854775807",19)<=0)&&dc_turn_sha(colon+1);
    }
#endif
    return dc_turn_sha(key);
}
static inline int dc_turn_path(const char *s){
    if(!s||!*s||strlen(s)>1024||strchr(s,'\\'))return 0;
    const char *part=s;
    for(const unsigned char *p=(const unsigned char *)s;;p++){
        if(*p=='/'||!*p){
            size_t n=(const char *)p-part;
            if(!n||(n==1&&part[0]=='.')||(n==2&&part[0]=='.'&&part[1]=='.'))return 0;
            if(!*p)return 1;
            part=(const char *)p+1;
        }else if(*p<32||*p==127)return 0;
    }
}
static inline struct json_object *dc_turn_get(struct json_object *v,const char *k){
    struct json_object *out=NULL;
    return json_object_is_type(v,json_type_object)&&json_object_object_get_ex(v,k,&out)?out:NULL;
}
static inline const char *dc_turn_text(struct json_object *s){
    if(!json_object_is_type(s,json_type_string))return NULL;
    const char *raw=json_object_get_string(s);
    return strlen(raw)==(size_t)json_object_get_string_len(s)?raw:NULL;
}
/* 解析成功交还一个引用，调用方在当前线程释放。任何一项不合规时整轮拒绝。 */
static inline struct json_object *dc_turn_parse(const char *raw,int followup,int project,int ptc){
    if(!raw||strlen(raw)>DC_TURN_MAX)return NULL;
    struct json_object *v=dunlin_json_parse(raw,strlen(raw)),*a=dc_turn_get(v,"files");
    struct json_object *r=dc_turn_get(v,"reinclude"),*inbox=dc_turn_get(v,"inbox");
    if(!json_object_is_type(a,json_type_array)||json_object_array_length(a)>24||
       json_object_object_length(v)!=1+!!r+!!inbox||
       (!json_object_array_length(a)&&!r&&!inbox)||
       ((!followup&&!project)&&(json_object_array_length(a)||inbox))||
       (inbox&&(ptc||!json_object_is_type(inbox,json_type_boolean)||!json_object_get_boolean(inbox))))goto fail;
    for(size_t i=0;i<json_object_array_length(a);i++){
        struct json_object *row=json_object_array_get_idx(a,i);
        const char *path=dc_turn_text(dc_turn_get(row,"path"));
        if(!dc_turn_path(path)||!dc_turn_sha(dc_turn_text(dc_turn_get(row,"sha256")))||
           json_object_object_length(row)!=2)goto fail;
        for(size_t j=0;j<i;j++)
            if(!strcmp(path,dc_turn_text(dc_turn_get(json_object_array_get_idx(a,j),"path"))))goto fail;
    }
    if(r){
        struct json_object *record=dc_turn_get(r,"record"),*d=dc_turn_get(r,"digests");
        if(!followup||!json_object_is_type(record,json_type_int)||json_object_get_int64(record)<=0||
           !json_object_is_type(d,json_type_array)||json_object_object_length(r)!=2||
           !json_object_array_length(d)||json_object_array_length(d)>32)goto fail;
        for(size_t i=0;i<json_object_array_length(d);i++){
            const char *key=dc_turn_text(json_object_array_get_idx(d,i));
            if(!dc_turn_original(key))goto fail;
            for(size_t j=0;j<i;j++)if(!strcmp(key,dc_turn_text(json_object_array_get_idx(d,j))))goto fail;
        }
    }
    return v;
fail:
    json_object_put(v);return NULL;
}
#endif
