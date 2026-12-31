/* 仅构造临时目录及进程内已有范围。任何实际审批请求都拒绝。 */
#include "../../desktop/project_files.c"
#include <assert.h>

static int failure,manual;
static int deny_request(void *ctx,const char *tool,const char *args){
    (void)ctx;(void)args;
    assert(!strcmp(tool,"temporary_path_access"));
    manual++;
    return 0;
}
static void seed_scope(ah_tool_service *svc,const char *path,int session){
    temporary_path_run *run=((files *)svc->ctx)->temporary;
    dc_temporary_paths *paths=run->registry;
    temporary_grant *scope=calloc(1,sizeof *scope+strlen(path)+1);
    struct stat root;
    assert(scope&&!lstat(path,&root)&&S_ISDIR(root.st_mode));
    scope->scope=TEMP_DIRECTORY_WRITE;
    scope->device=root.st_dev;scope->inode=root.st_ino;
    scope->task=session?NULL:run;
    strcpy(scope->chat,run->chat);strcpy(scope->path,path);
    scope->next=paths->grants;paths->grants=scope;
}
static void run_case(ah_tool_service *svc,const char *label,const char *name,const char *path,
                     ah_status expected,int prompts){
    int start=manual,approval=0,effect=0;
    char error[256]={0},*receipt=NULL;
    J *args=!strcmp(name,"write_file")?
        json_tokener_parse("{\"text\":\"q22-only\",\"expected_sha256\":\"new\"}"):json_object_new_object();
    json_object_object_add(args,"path",json_object_new_string(path));
    ah_status status=svc->check(svc->ctx,name,args,&approval,&effect,error,sizeof error);
    if(status==AH_DONE){
        assert(!approval);
        status=svc->call(svc->ctx,name,args,NULL,32768,4000,&receipt);
    }
    if(expected==AH_DONE&&!strcmp(name,"read_file"))assert(receipt&&strstr(receipt,"q22-only"));
    int ok=status==expected&&manual-start==prompts;
    failure+=!ok;
    printf("%s %s status=%s manual=%d expected=%s manual=%d\n",ok?"PASS":"FAIL",label,
           ah_status_name(status),manual-start,ah_status_name(expected),prompts);
    free(receipt);
    json_object_put(args);
}
static void configure(ah_tool_service *svc,dc_temporary_paths *paths,const char *data,const char *chat){
    assert(dc_project_tools_open(svc,"","ask")&&
           dc_project_tools_temporary(svc,paths,chat,data,deny_request,NULL));
}
int main(int argc,char **argv){
    assert(argc==3);setbuf(stdout,NULL);
    const char *directory="request_directory_access",*read_name="read_file",*write_name="write_file";
    char child[PATH_MAX],file[PATH_MAX],link[PATH_MAX],moved[PATH_MAX],other[PATH_MAX];
    assert(snprintf(child,sizeof child,"%s/child",argv[1])<(int)sizeof child&&!mkdir(child,0700));
    assert(snprintf(file,sizeof file,"%s/test.txt",child)<(int)sizeof file);
    assert(snprintf(link,sizeof link,"%s/link",argv[1])<(int)sizeof link&&!symlink(child,link));
    assert(snprintf(moved,sizeof moved,"%s-old",argv[1])<(int)sizeof moved);
    assert(snprintf(other,sizeof other,"%s-peer",argv[1])<(int)sizeof other&&!mkdir(other,0700));
    dc_temporary_paths *paths=dc_temporary_paths_open();
    assert(paths);
    ah_tool_service service={0};
    configure(&service,paths,argv[2],"one");
    run_case(&service,"default-write",write_name,"note.txt",AH_DONE,0);
    run_case(&service,"default-read",read_name,"note.txt",AH_DONE,0);
    const char *output=dc_project_default_path(&service);
    assert(output);
    run_case(&service,"default-directory",directory,output,AH_DONE,0);
    run_case(&service,"default-directory-repeat",directory,output,AH_DONE,0);
    assert(!paths->grants);
    run_case(&service,"external-first",directory,argv[1],AH_DENIED,1);
    run_case(&service,"external-repeat-refusal",directory,argv[1],AH_DENIED,0);
    dc_project_tools_close(&service);
    configure(&service,paths,argv[2],"one");
    seed_scope(&service,argv[1],0);
    run_case(&service,"own-scope",directory,argv[1],AH_DONE,0);
    run_case(&service,"covered-write",write_name,file,AH_DONE,0);
    run_case(&service,"covered-read",read_name,file,AH_DONE,0);
    run_case(&service,"covered-subdirectory",directory,child,AH_DONE,0);
    run_case(&service,"covered-subdirectory-repeat",directory,child,AH_DONE,0);
    run_case(&service,"covered-list","list_files",child,AH_DONE,0);
    assert(paths->grants&&!paths->grants->next&&paths->grants->task&&!strcmp(paths->grants->path,argv[1]));
    run_case(&service,"symlink",directory,link,AH_DENIED,0);
    run_case(&service,"other-directory",directory,other,AH_DENIED,1);
    run_case(&service,"data-root",directory,argv[2],AH_INVALID_ARGUMENTS,0);
    dc_project_tools_close(&service);
    configure(&service,paths,argv[2],"one");
    run_case(&service,"new-task",read_name,file,AH_READ_FAILED,1);
    run_case(&service,"new-task-repeat",read_name,file,AH_READ_FAILED,0);
    dc_project_tools_close(&service);
    configure(&service,paths,argv[2],"one");
    seed_scope(&service,argv[1],1);
    dc_project_tools_close(&service);
    configure(&service,paths,argv[2],"two");
    run_case(&service,"other-session",read_name,file,AH_READ_FAILED,1);
    dc_project_tools_close(&service);
    configure(&service,paths,argv[2],"one");
    run_case(&service,"same-session",read_name,file,AH_DONE,0);
    run_case(&service,"same-session-subsidiary",directory,child,AH_DONE,0);
    assert(paths->grants&&!paths->grants->next&&!paths->grants->task&&!strcmp(paths->grants->path,argv[1]));
    assert(!rename(argv[1],moved)&&!mkdir(argv[1],0700)&&!mkdir(child,0700));
    run_case(&service,"directory-replaced",directory,child,AH_DENIED,0);
    run_case(&service,"scope-identity-changed",write_name,file,AH_DENIED,0);
    assert(access(file,F_OK)<0);
    assert(dc_temporary_paths_revoke(paths,"one"));
    assert(!paths->grants);
    run_case(&service,"revoked",directory,argv[1],AH_DENIED,0);
    dc_project_tools_close(&service);
    dc_temporary_paths_close(paths);
    paths=dc_temporary_paths_open();
    configure(&service,paths,argv[2],"one");
    run_case(&service,"after-reopen",directory,argv[1],AH_DENIED,1);
    dc_project_tools_close(&service);
    dc_temporary_paths_close(paths);
    printf("failures=%d manual=%d\n",failure,manual);
    return failure||manual!=5;
}
