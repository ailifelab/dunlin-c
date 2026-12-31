#include "../dunlin-compact/platform/macos/workspace_local_execute.c"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void inferred_inputs_test(void){
 char dir[]="/tmp/dunlin-infer-inputs.XXXXXX";assert(mkdtemp(dir));
 char a[PATH_MAX],b[PATH_MAX];snprintf(a,sizeof a,"%s/a.txt",dir);snprintf(b,sizeof b,"%s/b.txt",dir);
 FILE *f=fopen(a,"w");assert(f);fputs("a",f);fclose(f);
 f=fopen(b,"w");assert(f);fputs("b",f);fclose(f);
 int fd=open(dir,O_RDONLY|O_DIRECTORY);assert(fd>=0);
 const char *argv[]={"/bin/sh","-c","cat a.txt; echo b.txt",NULL};
 char *inputs[64]={0};size_t count=0;
 assert(inferred_inputs(fd,argv,inputs,&count));
 assert(count==2);
 int has_a=0,has_b=0;
 for(size_t i=0;i<count;i++){if(!strcmp(inputs[i],"a.txt"))has_a=1;if(!strcmp(inputs[i],"b.txt"))has_b=1;free(inputs[i]);}
 assert(has_a&&has_b);
 close(fd);unlink(a);unlink(b);rmdir(dir);
}
int main(void){
    ah_hooks hooks={0};
    const char *raw="/bin/sh: /opt/homebrew/bin/python3: No such file or directory\n";
    char *out=NULL;
    ah_status st=project(127,raw,strlen(raw),1,"/tmp/stage","workspace_inputs=explicit_only\n",&hooks,4096,&out);
    assert(st==AH_EXEC_FAILED&&out);
    assert(strstr(out,"exit_code=127\n"));
    assert(strstr(out,"/opt/homebrew/bin/python3: No such file or directory"));
    assert(strstr(out,"host_exec resolvedProgram"));
    assert(strstr(out,"/usr/bin/python3"));
    assert(!strstr(out,"for Python use /usr/bin/python3"));
    assert(strstr(out,"xcrun launcher"));
    free(out);
    out=NULL;
    const char *unavailable="xcrun: error: cannot be used within an App Sandbox.\n";
    st=project(1,unavailable,strlen(unavailable),1,NULL,NULL,&hooks,4096,&out);
    assert(st==AH_EXEC_FAILED&&out&&strstr(out,unavailable)&&strstr(out,"sha256 field"));
    free(out);
    out=NULL;
    st=project(0,"ok\n",3,1,NULL,NULL,&hooks,4096,&out);
    assert(st==AH_DONE&&out&&strstr(out,"exit_code=0\n")&&!strstr(out,"host_exec resolvedProgram"));
    free(out);
    inferred_inputs_test();
    puts("PASS missing path hint added for exit 127 only");
    return 0;
}
