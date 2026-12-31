/* 使用真实桌面库和独占的临时数据根。合成引用不会触发账号登录或模型请求。 */
#include "dunlin/desktop.h"
#include <json-c/json.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

typedef struct json_object J;
static J *get(J *o,const char *key){J *v=NULL;json_object_object_get_ex(o,key,&v);return v;}
static void put(J *o,const char *key,const char *value){json_object_object_add(o,key,json_object_new_string(value));}
static J *data(char *wire)
{
    assert(wire);
    J *reply=json_tokener_parse(wire);dc_free(wire);
    assert(reply&&json_object_get_boolean(get(reply,"ok")));
    J *result=json_object_get(get(reply,"data"));json_object_put(reply);assert(result);
    return result;
}
static J *save(dc_store *s,J *request,int64_t revision)
{
    put(request,"op","config.save");
    json_object_object_add(request,"revision",json_object_new_int64(revision));
    J *r=data(dc_workspace_request(s,json_object_to_json_string(request)));
    assert(json_object_get_int64(get(r,"revision"))==revision+1);
    json_object_put(request);
    return r;
}

int main(int argc,char **argv)
{
    assert(argc==2&&mkdir(argv[1],0700)==0);
    dc_store *s=dc_open(argv[1]);assert(s);
    const char *cases[]={"rotation","provider","endpoint","wire","protocol","auth","environment","alias",
                         "same-ref","same-version","skipped","older","unknown","forged","confirmed","mixed"};
    int failures=0;
    int64_t revision=0;
    for(size_t i=0;i<sizeof cases/sizeof *cases;i++){
        const char *test=cases[i];
        J *request=json_tokener_parse("{\"providers\":[{\"id\":\"p\",\"name\":\"test\",\"routeID\":\"route\"}],"
            "\"models\":[{\"providerID\":\"p\",\"name\":\"test\",\"model\":\"wire\",\"maxOutput\":256,"
            "\"deploymentLimit\":7168,\"contextBudget\":6144,\"contextSource\":\"explicit-deployment\"}]}");
        J *p=json_object_array_get_idx(get(request,"providers"),0),*m=json_object_array_get_idx(get(request,"models"),0);
        put(m,"id",test);
        if(!strcmp(test,"unknown")||!strcmp(test,"forged"))json_object_object_del(m,"contextSource");
        if(!strcmp(test,"mixed")){
            json_object_object_add(m,"contextLimit",json_object_new_int(8192));
            json_object_object_add(m,"inputLimit",json_object_new_int(6000));
            json_object_object_add(m,"advertisedOutputLimit",json_object_new_int(1024));
            json_object_object_add(m,"inputModalities",json_tokener_parse("[\"text\",\"image\"]"));
        }
        for(int n=0;n<2;n++){
            J *row=n?m:p;
            put(row,"protocolName","chat");put(row,"authentication","bearer");
            put(row,"endpoint","http://127.0.0.1:9/v1");put(row,"credentialID","fixture-A");
            json_object_object_add(row,"credentialRevision",json_object_new_int(3));
        }
        J *old=save(s,request,revision++);
        if(!strcmp(test,"confirmed")){
            json_object_put(old);
            old=data(dc_confirm_model_deployment(s,test,revision++,"{\"contextLimit\":7168,\"outputLimit\":0}"));
            assert(get(json_object_array_get_idx(get(old,"models"),0),"deploymentCapabilitiesRecord"));
        }
        p=json_object_array_get_idx(get(old,"providers"),0);m=json_object_array_get_idx(get(old,"models"),0);
        if(!strcmp(test,"wire"))put(m,"model","other");
        if(!strcmp(test,"provider")){put(p,"id","other");put(m,"providerID","other");}
        if(!strcmp(test,"alias"))put(p,"routeID","other-route");
        if(!strcmp(test,"forged"))put(m,"contextSource","explicit-deployment");
        for(int n=0;n<2;n++){
            J *row=n?m:p;
            if(strcmp(test,"same-ref"))put(row,"credentialID","fixture-B");
            int version=!strcmp(test,"same-version")?3:!strcmp(test,"skipped")?5:!strcmp(test,"older")?2:4;
            json_object_object_add(row,"credentialRevision",json_object_new_int(version));
            if(!strcmp(test,"endpoint"))put(row,"endpoint","http://127.0.0.1:9/v2");
            if(!strcmp(test,"protocol"))put(row,"protocolName","responses");
            if(!strcmp(test,"auth"))put(row,"authentication","auto");
            if(!strcmp(test,"environment"))put(row,"keyEnvironment","FIXTURE_ONLY");
        }
        J *result=save(s,old,revision++);
        J *disk=data(dc_read_view(argv[1],"{\"op\":\"config.list\"}"));
        assert(json_object_equal(result,disk));
        m=json_object_array_get_idx(get(disk,"models"),0);
        int keep=!strcmp(test,"rotation")||!strcmp(test,"mixed");
        int ok=keep?(json_object_get_int(get(m,"deploymentLimit"))==7168&&
                     json_object_get_int(get(m,"contextBudget"))==6144&&get(m,"contextSource")&&
                     !strcmp(json_object_get_string(get(m,"contextSource")),"explicit-deployment")):
                    (!get(m,"deploymentLimit")&&!get(m,"contextBudget"));
        assert(!get(m,"capabilitiesRecord")&&!get(m,"deploymentCapabilitiesRecord"));
        assert(!get(m,"contextLimit")&&!get(m,"inputLimit")&&!get(m,"advertisedOutputLimit")&&!get(m,"inputModalities"));
        if(!strcmp(test,"confirmed"))assert(get(m,"deploymentCapabilityIssue"));
        printf("%s registry %s deployment=%d budget=%d disk=match\n",ok?"PASS":"FAIL",test,
               json_object_get_int(get(m,"deploymentLimit")),json_object_get_int(get(m,"contextBudget")));
        if(!ok)failures++;
        json_object_put(result);json_object_put(disk);
    }
    dc_close(s);
    return failures?1:0;
}
