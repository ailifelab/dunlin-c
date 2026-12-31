/* 只用当前生产入口验证签名助手能力、权限读写、审阅和投递，不会运行命令或调用模型。 */
#define DUNLIN_CLI_DESKTOP_SDK 1
#include "../../dunlin-command/src/desktop_providers.c"
#include "dunlin/native_task_service.h"
#include "../../desktop/workspace_commands.h"
#include <assert.h>

int cli_model_vault_load(const char *dir,const char *key,char **value){
    (void)dir;(void)key;(void)value;abort();
}
int cli_model_vault_save(const char *dir,const char *key,const char *value){
    (void)dir;(void)key;(void)value;abort();
}

static void show(const char *label, Json *out){
    assert(out);
    printf("%s %s\n",label,json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN));
}

static void check_views(const cli_desktop_target *target,dc_store *store,int supported,int enabled){
    const char *get="{\"op\":\"permissions.shell.get\",\"chat\":\"a\"}";
    Json *state=desktop_response(dc_workspace_request(store,get));
    Json *view=desktop_response(dc_read_identity_view(target->root,target->expected,get));
    Json *env=dc_workspace_command_environment_status(store);
    show("WRITER",state);show("READER",view);show("ENVIRONMENT",env);
    assert(cli_grants_flag(field(field(env,"local"),"available"),supported));
    assert(json_object_equal(state,view)&&cli_grants_flag(field(state,"ok"),1));
    assert(cli_grants_flag(field(field(state,"data"),"supported"),supported));
    assert(cli_grants_flag(field(field(state,"data"),"enabled"),supported&&enabled));
    json_object_put(state);json_object_put(view);json_object_put(env);
    if(!supported){
        Json *r=desktop_response(dc_workspace_request(store,
            "{\"op\":\"permissions.shell.set\",\"chat\":\"a\",\"enabled\":true}"));
        show("NO HELPER",r);
        assert(text_is(field(r,"error"),"persistent_shell_unavailable"));
        json_object_put(r);
    }
}

static void check_admission(const cli_desktop_target *target,dc_store *store,int supported){
    char ns[32];
    snprintf(ns,sizeof ns,"q23shell-%u",arc4random());
    dc_native_service_options_v1 opts={"Q23 Shell",ns,0,1};
    dc_native_service *service=dc_native_service_open_with_options(target->root,&opts);
    assert(service&&dc_native_service_set_inbox(service,store,dc_desktop_command_inbox));
    assert(dc_native_service_catalog(service,"{\"providers\":[],\"models\":[],\"projects\":[]}",1));
    const char *approval[]={"saved","terminal","terminal","terminal","terminal"};
    for(size_t i=0;i<5;i++){
        Json *request=json_object_new_object();
        assert(add_text(request,"chat_id","a")&&add_text(request,"request_id",ns)&&
               add_text(request,"prompt","synthetic")&&add_text(request,"approval",approval[i])&&
               add_text(request,"tools",i==1?"none":"ask"));
        if(i==2)assert(add_value(request,"ptc_only",json_object_new_boolean(1)));
        if(i==3)assert(add_text(request,"persistent_shell","true"));
        else assert(add_value(request,"persistent_shell",json_object_new_boolean(1)));
        Json *res=cli_desktop_command(target,"followup",request);
        show("REQUEST",request);show("REPLY",res);
        assert(cli_grants_flag(field(res,"ok"),supported&&i==4));
        if(supported&&i==4){
            Json *work=desktop_response(dc_native_service_take(service));
            show("TAKE",work);
            assert(text_is(field(work,"persistent_shell"),"true"));
            assert(json_object_get_boolean(field(work,"persistent_shell")));
            assert(text_is(field(work,"approval"),"terminal")&&text_is(field(work,"tools"),"ask"));
            json_object_object_foreach(work,k,v){(void)k;assert(json_object_is_type(v,json_type_string));}
            assert(dc_native_service_finish(service,json_object_get_string(field(work,"id")),"cancelled","",0,0));
            json_object_put(work);
            Json *same=cli_desktop_command(target,"followup",request);
            assert(cli_grants_flag(field(same,"ok"),1)&&
                   json_object_equal(field(field(res,"data"),"id"),field(field(same,"data"),"id")));
            json_object_put(same);
            json_object_object_del(request,"persistent_shell");
            Json *conflict=cli_desktop_command(target,"followup",request);
            show("CHANGED",conflict);
            assert(text_is(field(field(conflict,"data"),"error"),"request_id_conflict"));
            json_object_put(conflict);
        }
        assert(!dc_native_service_take(service));
        json_object_put(res);json_object_put(request);
    }
    dc_native_service_close(service);
    char path[96];snprintf(path,sizeof path,"/tmp/%s-%u",ns,(unsigned)geteuid());
    assert(rmdir(path)==0||errno==ENOENT);
}

int main(int argc,char **argv){
    setbuf(stdout,NULL);
    assert(argc>=4&&strstr(argv[1],"/.tmp/q23-permissions/tmp/"));
    cli_desktop_target target={.root=argv[1],.expected="local"};
    if(!strcmp(argv[2],"verify")){
        assert(argc==6);
        dc_identity_catalog *identity=dc_identity_open(target.root);
        dc_store *store=dc_open(target.root);
        assert(identity&&store&&dc_bind_identity(store,target.expected));
        check_views(&target,store,atoi(argv[3]),atoi(argv[4]));
        if(atoi(argv[5]))check_admission(&target,store,atoi(argv[3]));
        dc_close(store);dc_identity_close(identity);
        return 0;
    }
    if(!strcmp(argv[2],"offline")){
        dc_identity_catalog *identity=dc_identity_open(target.root);
        dc_store *store=dc_open_grant_writer(target.root,target.expected);
        assert(identity&&store);
        check_views(&target,store,1,0);
        Json *result=desktop_response(dc_workspace_request(store,
            "{\"op\":\"permissions.shell.set\",\"chat\":\"a\",\"enabled\":false}"));
        show("OFFLINE CLEAR",result);
        assert(cli_grants_flag(field(result,"ok"),1));
        json_object_put(result);
        dc_close(store);dc_identity_close(identity);
        return 0;
    }
    assert(!strncmp(argv[2],"shell-",6));
    const char *message=NULL;
    int code=1;
    Json *answer=cli_grants_update(&target,argv[2],argc-3,argv+3,-1,0,&code,&message);
    if(!answer){
        answer=json_object_new_object();
        assert(code&&message&&add_text(answer,"status","error")&&add_text(answer,"text",message));
    }
    puts(json_object_to_json_string_ext(answer,JSON_C_TO_STRING_PLAIN));
    json_object_put(answer);
    return code;
}
