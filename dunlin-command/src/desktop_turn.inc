#include "../../modules/native_task_service/turn.h"
/* 请求指纹使用完整的选择与顺序。不能在等待、审批、重试或继续时读取上次终端的选择。 */
static int cli_attach_turn(const cli_desktop_target *target,const char *operation,Json *arguments){
    if(!target->path_count&&!target->digest_count&&!target->inbox)return 1;
    int followup=!strcmp(operation,"followup");
    if(!followup&&strcmp(operation,"start"))return 1;
    Json *turn=json_object_new_object(),*files=json_object_new_array(),*checked=NULL;
    int ok=turn&&files;
    for(size_t i=0;ok&&i<target->path_count;i++){
        Json *entry=json_object_new_object();
        ok=entry&&add_text(entry,"path",target->paths[i])&&add_text(entry,"sha256",target->hashes[i])&&
           !json_object_array_add(files,entry);
        if(!ok)json_object_put(entry);
    }
    if(ok){ok=add_value(turn,"files",files);files=NULL;}
    if(ok&&target->digest_count){
        Json *r=json_object_new_object(),*digests=json_object_new_array();
        ok=r&&digests&&add_value(r,"record",json_object_new_int64(target->record));
        for(size_t i=0;ok&&i<target->digest_count;i++){
            Json *digest=json_object_new_string(target->digests[i]);
            ok=digest&&!json_object_array_add(digests,digest);
            if(!ok)json_object_put(digest);
        }
        if(ok){ok=add_value(r,"digests",digests);digests=NULL;}
        if(ok){ok=add_value(turn,"reinclude",r);r=NULL;}
        json_object_put(digests);json_object_put(r);
    }
    if(ok&&target->inbox)ok=add_value(turn,"inbox",json_object_new_boolean(1));
    if(ok){
        const char *raw=json_object_to_json_string_ext(turn,JSON_C_TO_STRING_PLAIN);
        checked=dc_turn_parse(raw,followup,field(arguments,"project_id")!=NULL,field(arguments,"ptc_only")!=NULL);
        ok=checked&&add_text(arguments,"turn_input",raw);
    }
    json_object_put(checked);json_object_put(files);json_object_put(turn);
    return ok;
}
