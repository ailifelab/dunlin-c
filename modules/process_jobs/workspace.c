#define _POSIX_C_SOURCE 200809L
#include "dunlin/process_jobs_workspace.h"
#include "dunlin/compact/tools.h"

#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    ah_tool_service tools;
    struct json_object *arguments;
    unsigned timeout;
    int shell;
    char id[65];
    dl_workspace_job_runner runner;
} workspace_job;

static uint64_t clock_ms(void *unused)
{
    (void)unused;
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC,&now))return 0;
    return (uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
}

static void release(void *user)
{
    workspace_job *job=user;
    if(job->runner.release)job->runner.release(job->runner.user);
    ah_linux_tools_close(&job->tools);
    json_object_put(job->arguments);
    free(job);
}

static dl_job_state execute(void *user,const dl_job_worker *worker,int *exit_code)
{
    workspace_job *job=user;
    const ah_hooks hooks={.user=worker->user,.cancelled=worker->cancelled,.now_ms=clock_ms};
    const ah_process_output_v1 sink={worker->user,worker->output};
    char *result=NULL;
    const char *tool=job->shell?"shell":"exec";
    ah_status status=job->runner.run?
        job->runner.run(job->runner.user,&job->tools,job->id,tool,job->arguments,
            &hooks,job->timeout,&sink,&result):
        ah_linux_process_run(&job->tools,tool,job->arguments,&hooks,job->timeout,&sink,&result);
    dl_job_state outcome=DL_JOB_FAILED;
    if(status==AH_DONE||status==AH_EXEC_FAILED) {
        char *end=NULL;
        long code=result&&!strncmp(result,"exit_code=",10)?strtol(result+10,&end,10):-1;
        if(code>=0&&code<=255&&end&&strcmp(end,"\n")==0) {
            *exit_code=(int)code;
            outcome=DL_JOB_COMPLETED;
        } else outcome=DL_JOB_UNKNOWN;
    } else if(status==AH_CANCELLED)outcome=DL_JOB_CANCELLED;
    else if(status==AH_UNKNOWN)outcome=DL_JOB_UNKNOWN;
    free(result);
    return outcome;
}

dl_job_status dl_workspace_job_start_with_runner(dl_process_jobs *jobs,const char *scope,const char *id,
    const char *root,uint64_t device,uint64_t inode,const char *tool,
    const struct json_object *arguments,unsigned timeout_ms,const dl_workspace_job_runner *runner)
{
    if(!jobs||!root||!inode||!tool||(!timeout_ms)||
       (strcmp(tool,"shell")&&strcmp(tool,"exec"))||!json_object_is_type(arguments,json_type_object))
        return DL_JOB_INVALID;
    if(!id||strnlen(id,65)>=65||(runner&&!runner->run))return DL_JOB_INVALID;
    workspace_job *job=calloc(1,sizeof(*job));
    if(!job)return DL_JOB_STORAGE;
    job->shell=!strcmp(tool,"shell");
    job->timeout=timeout_ms;
    if(json_object_deep_copy((struct json_object *)arguments,&job->arguments,NULL)||
       ah_linux_tools(&job->tools,root)) {
        release(job);
        return DL_JOB_INVALID;
    }
    uint64_t actual_device=0,actual_inode=0;
    int approval=0,effect=0;
    char error[128];
    if(!ah_linux_tools_root_identity(&job->tools,&actual_device,&actual_inode)||
       device!=actual_device||inode!=actual_inode||
       (job->shell&&ah_linux_tool_enable(&job->tools,"shell",1))||
       job->tools.check(job->tools.ctx,tool,job->arguments,&approval,&effect,error,sizeof error)!=AH_DONE) {
        release(job);
        return DL_JOB_INVALID;
    }
    memcpy(job->id,id,strlen(id)+1);
    if(runner)job->runner=*runner;
    dl_job_status status=dl_process_job_start(jobs,scope,id,execute,release,job);
    if(status!=DL_JOB_OK){
        job->runner.release=NULL;
        release(job);
    }
    return status;
}

dl_job_status dl_workspace_job_start(dl_process_jobs *jobs,const char *scope,const char *id,
    const char *root,uint64_t device,uint64_t inode,const char *tool,
    const struct json_object *arguments,unsigned timeout_ms)
{
    return dl_workspace_job_start_with_runner(jobs,scope,id,root,device,inode,tool,
        arguments,timeout_ms,NULL);
}
