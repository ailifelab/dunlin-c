/* 保留原账号夹具的所有校验，在内存目录传输中增加访问拒绝、限流和临时错误。 */
#include "../cli_desktop_accounts_fixture.c"

static char *catalog_transport(void *user,const char *method,const char *url,const char *token,
                               const char *body,long *status){
    char *result=transport(user,method,url,token,body,status);
    if(!strcmp(method,"GET")&&strstr(url,"/models")&&
       (fault("catalog-403")||fault("catalog-429")||fault("catalog-503"))){
        *status=fault("catalog-403")?403:fault("catalog-429")?429:503;
        free(result);
        return strdup("{\"message\":\"fixture-private-text\"}");
    }
    return result;
}

dc_plan_account *q22_plan_open(const char *directory,const char *which,
                               const dc_plan_vault *vault,const dc_plan_http *http){
    assert(!http);
    context(directory,which);
    dc_plan_http transport_table={NULL,catalog_transport};
    return dc_plan_account_open(directory,which,vault,&transport_table);
}
dc_deepseek_account *q22_deep_open(const char *directory,const dc_deepseek_vault *vault,
                                  const dc_deepseek_http *http){
    assert(!http);
    context(directory,"deepseek");
    dc_deepseek_http transport_table={NULL,catalog_transport};
    return dc_deepseek_account_open(directory,vault,&transport_table);
}
