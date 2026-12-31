/* 只调用生产授权子命令。内存夹具替代钥匙串，不编译或链接系统凭据实现。 */
#define DUNLIN_CLI_DESKTOP_SDK 1
#include "../../dunlin-command/src/desktop_providers.c"
#include <assert.h>

static const char *dir, *mode, *port_arg, *account;
static int reads, clears;

static int owned(const char *directory, const char *reference) {
    char expected[96];
    int n=snprintf(expected,sizeof expected,"oauth/local/%s",account);
    return n>0&&(size_t)n<sizeof expected&&!strcmp(dir,directory)&&!strcmp(expected,reference);
}

int cli_model_vault_load(const char *directory,const char *reference,char **value) {
    assert(owned(directory,reference)&&value);
    *value=NULL;
    reads++;
    if(!strcmp(mode,"missing"))return 0;
    /* 同一键在请求期间已轮换时，原请求只能确认自己提交的旧凭据。 */
    const char *token=!strcmp(mode,"rotate")&&reads>1?"replacement":"test-only";
    char data[256];
    int n=snprintf(data,sizeof data,
        "{\"endpoint\":\"https://127.0.0.1:%s/%s\",\"token\":\"%s\"}",port_arg,mode,token);
    assert(n>0&&(size_t)n<sizeof data);
    *value=strdup(data);
    return *value!=NULL;
}

int cli_model_vault_save(const char *directory,const char *reference,const char *value) {
    assert(owned(directory,reference)&&!value);
    clears++;
    return 1;
}

int main(int argc,char **argv) {
    assert(argc==7);
    dir=argv[1];port_arg=argv[2];mode=argv[3];account=argv[6];
    assert(strstr(dir,"/.tmp/q23-permissions/tmp/")&&cli_grants_uuid(account));
    assert(!strcmp(mode,"missing")||!strcmp(mode,"rotate")||!strcmp(mode,"retry")||
           !strcmp(mode,"manual")||!strcmp(mode,"ok"));
    assert(cli_desktop_number(port_arg,65535)>0&&!strcmp(argv[5],"a"));
    cli_desktop_target target={.root=dir,.expected="local"};
    int code=1;
    const char *error=NULL;
    Json *out=cli_grants_update(&target,"grant-revoke-account",2,argv+5,
                               cli_desktop_number(argv[4],99),0,&code,&error);
    if(!out){
        assert(code&&error);
        out=json_object_new_object();
        assert(add_text(out,"status","error")&&add_text(out,"text",error));
    }
    assert(add_value(out,"fixtureRead",json_object_new_int(reads)));
    assert(add_value(out,"fixtureClear",json_object_new_int(clears)));
    puts(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN));
    json_object_put(out);
    return code;
}
