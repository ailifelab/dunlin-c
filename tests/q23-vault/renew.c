/* 只接收两个临时身份对应的 Kimi 槽，令牌以及刷新响应始终留在进程内。 */
#include "renew.h"
#include "dunlin/content_hash.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

typedef struct {
    char directory[4096], key[80], initial[1024], current[4096];
    atomic_int reads, attempts, writes, calls, returns;
} record;
static record items[2];
static atomic_int mode,hold;

void renewal_seed(int index,const char *directory,int expired,int generation){
    assert(index==0||index==1);
    assert(strstr(directory,"/reports/q23/vault/.work/tmp/dl-accounts-"));
    record *entry=items+index;
    assert(realpath(directory,entry->directory));
    char hash[65],rev[44];
    dc_sha256(entry->directory,strlen(entry->directory),hash);
    snprintf(entry->key,sizeof entry->key,"plan-kimi-%.28s",hash);
    memset(rev,'A'+generation,43);
    rev[43]=0;
    int n=snprintf(entry->initial,sizeof entry->initial,
        "{\"access_token\":\"memory-old-%d\",\"refresh_token\":\"memory-refresh-%d\","
        "\"generation\":\"%s\",\"expires_at\":%lld,\"client_id\":\"local-test\"}",
        index,index,rev,(long long)time(NULL)+(expired?-180:7200));
    assert(n>0&&(size_t)n<sizeof entry->initial);
    strcpy(entry->current,entry->initial);
}
void renewal_mode(int value){mode=value;hold=(value==4||value==6);}
void renewal_release(void){hold=0;}
int renewal_count(int index,int event){
    assert(index==0||index==1);
    record *entry=items+index;
    switch(event){
    case 0:return entry->reads;
    case 1:return entry->calls;
    case 2:return entry->attempts;
    case 3:return entry->writes;
    case 4:return entry->returns;
    default:abort();
    }
}
int renewal_unchanged(int index){
    assert(index==0||index==1);
    return !strcmp(items[index].initial,items[index].current);
}
static record *slot(const char *reference){
    for(int i=0;i<2;i++)if(*items[i].key&&!strcmp(reference,items[i].key))return &items[i];
    abort();
}
int q23_read(const char *reference,char **value){
    record *entry=slot(reference);
    entry->reads++;
    *value=NULL;
    if(mode==2&&entry==items)return 0;
    *value=strdup(entry->current);
    return *value!=NULL;
}
int q23_write(const char *reference,const char *value){
    record *entry=slot(reference);
    assert(entry==items&&value&&strstr(value,"memory-renewed")&&strstr(value,"memory-refresh-0"));
    entry->attempts++;
    if(mode==3)return 0;
    assert(strlen(value)<sizeof entry->current);
    strcpy(entry->current,value);
    entry->writes++;
    return 1;
}
static char *refresh(void *user,const char *method,const char *url,const char *token,
                     const char *body,long *status){
    record *entry=user;
    assert(entry==items&&!strcmp(method,"POST")&&!strcmp(url,"https://auth.kimi.com/api/oauth/token"));
    assert(!token&&body&&strstr(body,"grant_type=refresh_token")&&strstr(body,"refresh_token=memory-refresh-0"));
    int current=mode;
    entry->calls++;
    for(int i=0;hold&&i<10000;i++)usleep(1000);
    assert(!hold);
    *status=current==5?401:(current==1||current==6)?503:200;
    entry->returns++;
    return strdup(*status==200?"{\"access_token\":\"memory-renewed\",\"expires_in\":3600}":
                                "{\"error\":\"private-memory-error\"}");
}
dc_plan_account *q23_plan(const char *directory,const char *kind,const dc_plan_vault *vault,const dc_plan_http *http){
    assert(!strcmp(kind,"kimi")&&!http);
    char canonical[4096];
    assert(realpath(directory,canonical));
    for(int i=0;i<2;i++){
        if(strcmp(canonical,items[i].directory))continue;
        dc_plan_http api={items+i,refresh};
        return dc_plan_account_open(directory,kind,vault,&api);
    }
    abort();
}
dc_deepseek_account *q23_deep(const char *dir,const dc_deepseek_vault *v,const dc_deepseek_http *h){
    (void)dir;(void)v;(void)h;abort();
}
int q23_migrate(const char *r){(void)r;abort();}
int q23_remove(const char *r){(void)r;abort();}
int q23_open_url(const char *url){(void)url;abort();}
