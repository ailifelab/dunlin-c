/* 只链接到独立的测试命令。模拟系统适配器边界，仅持久化合成样本编号，
 * 不保存传入的密钥，也不连接系统钥匙串。生产命令不识别这些环境变量。 */
#include "dunlin/native_vault_macos.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fault(const char *name){
    const char *value=getenv("DUNLIN_TEST_SEARCH_FAULT");
    return value&&!strcmp(value,name);
}

static int fixture_dir(char event){
    const char *path=getenv("DUNLIN_TEST_SEARCH_SLOTS");
    if(!path)return -1;
    int dir=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    if(dir<0)return -1;
    int fd=openat(dir,"events",O_WRONLY|O_APPEND|O_CREAT|O_NOFOLLOW,0600);
    int ok=fd>=0&&write(fd,&event,1)==1;
    if(fd>=0)close(fd);
    if(!ok){close(dir);return -1;}
    return dir;
}

char *cli_search_fixture_group(const char *suffix){
    int dir=fixture_dir('G');
    if(dir<0)return NULL;
    close(dir);
    return !strcmp(suffix,"org.dunlin.desktop.vault")&&!fault("no-group")?strdup("fixture-group"):NULL;
}

static int slot(dc_macos_vault *vault,const char *group,const char *ref,char event){
    if(!vault||!group||strcmp(group,"fixture-group")||
       strcmp(vault->service,"org.dunlin.desktop.web-search")||!ref||strncmp(ref,"exa:",4)||
       strspn(ref+4,"0123456789abcdef")!=64||ref[68]!=':'||!ref[69]||
       ref[69+strspn(ref+69,"0123456789")])return -1;
    if(event=='L'?(vault->allow_interaction||!vault->authentication_context):!vault->allow_interaction)
        return -1;
    return fixture_dir(event);
}

static const char *sample(char id){
    if(id=='1')return "SYNTHETIC-EXA-ONE";
    if(id=='2')return "SYNTHETIC-EXA-TWO";
    if(id!='3')return NULL;
    static char longest[4097];
    memset(longest,'X',4096);
    return longest;
}

int cli_search_fixture_load(dc_macos_vault *vault,const char *group,const char *ref,char **out){
    *out=NULL;
    int dir=slot(vault,group,ref,'L');
    if(dir<0)return 0;
    int fd=openat(dir,ref,O_RDONLY|O_NOFOLLOW);
    int missing=fd<0&&errno==ENOENT;
    close(dir);
    if(fd<0)return missing;
    char id=0;
    int ok=read(fd,&id,1)==1;
    close(fd);
    if(!ok||!sample(id)||fault("locked"))return 0;
    if(fault("missing"))return 1;
    /* 用测试父进程传入的本地描述符同步，确保换版发生在取值与返回之间。 */
    if(fault("hold")){
        const char *channel=getenv("DUNLIN_TEST_SEARCH_CHANNEL");
        int peer=channel?atoi(channel):-1;
        char signal=0;
        if(peer<3||write(peer,"R",1)!=1||read(peer,&signal,1)!=1||signal!='C')return 0;
    }
    const char *value=fault("invalid")?"bad key":fault("mismatch")?"wrong":sample(id);
    *out=strdup(value);
    return *out!=NULL;
}

int cli_search_fixture_save(dc_macos_vault *vault,const char *group,const char *ref,const char *value){
    int dir=slot(vault,group,ref,value?'S':'D');
    if(dir<0)return 0;
    int ok=0;
    if(!value){
        if(fault("retained"))ok=1;
        else if(!fault("remove"))ok=unlinkat(dir,ref,0)==0||errno==ENOENT;
    }else if(!fault("save")){
        for(char id='1';id<='3';id++){
            if(strcmp(sample(id),value))continue;
            int fd=openat(dir,ref,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,0600);
            if(fd<0)break;
            int wrote=write(fd,&id,1)==1;
            ok=close(fd)==0&&wrote;
            break;
        }
    }
    close(dir);
    return ok;
}
