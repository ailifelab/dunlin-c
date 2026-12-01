#define _POSIX_C_SOURCE 200809L
#include "dunlin/persistent_shell_workspace.h"
#include "dunlin/compact/tools.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {dl_workspace_shell *host;dl_shell_session *session;} fixture;

static fixture open_shell(const char *root)
{
    struct stat st;
    assert(!stat(root,&st));
    dl_shell_transport_v1 transport;
    dl_workspace_shell *host=dl_workspace_shell_open(root,(uint64_t)st.st_dev,(uint64_t)st.st_ino,&transport);
    assert(host);
    dl_shell_session *session=dl_shell_session_open(&transport);
    assert(session);
    return (fixture){host,session};
}

static void close_shell(fixture s)
{
    assert(dl_shell_session_close(s.session));
    assert(dl_workspace_shell_close(s.host));
}

static dl_shell_status run(fixture s,const char *command,unsigned timeout,dl_shell_result *r)
{
    return dl_shell_session_run(s.session,command,strlen(command),timeout,1024,NULL,NULL,r);
}

static void matches(dl_shell_result *r,const char *expected)
{
    assert(r->length==strlen(expected));
    assert(!r->length||!memcmp(r->output,expected,r->length));
    dl_shell_result_clear(r);
}

static void expect(fixture s,const char *command,const char *expected,int code)
{
    dl_shell_result r;
    dl_shell_status status=run(s,command,4000,&r);
    if(status!=DL_SHELL_COMPLETED)
        fprintf(stderr,"command %s: status=%d reset=%d exit=%d observed=%.*s\n",command,
            status,r.reset,r.exit_code,(int)r.length,r.output?(char *)r.output:"");
    assert(status==DL_SHELL_COMPLETED&&r.exit_code==code&&!r.reset);
    matches(&r,expected);
}

static void nap(long duration)
{
    struct timespec delay={duration/1000,(duration%1000)*1000000};
    nanosleep(&delay,NULL);
}

static void wait_for_path(const char *path)
{
    for(unsigned attempt=0;attempt<400;attempt++){
        if(!access(path,F_OK))return;
        nap(10);
    }
    assert(!"owned shell did not create the expected fixture file");
}

typedef struct {const char *path,*root;} cancellation;

static int cancel_on_file(void *user)
{
    cancellation *trigger=user;
    if(access(trigger->path,F_OK))return 0;
    int fd=open(trigger->root,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    assert(fd>=0);
    assert(flock(fd,LOCK_EX|LOCK_NB)<0&&errno==EWOULDBLOCK);
    close(fd);
    return 1;
}

static int cancel_while_waiting(void *user)
{
    unsigned *checks=user;
    return ++*checks>1;
}

typedef struct {const char *root; int expire; unsigned stop_at, observations;} prewrite_stop;

static int stop_with_lease(void *user)
{
    prewrite_stop *stop=user;
    int fd=open(stop->root,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    assert(fd>=0);
    int locked=flock(fd,LOCK_EX|LOCK_NB);
    assert(!locked||errno==EWOULDBLOCK);
    close(fd);
    if(!locked)return 0;
    if(++stop->observations<stop->stop_at)return 0;
    if(!stop->expire)return 1;
    nap(250);
    return 0;
}

int main(int argc,char **argv)
{
    int refusal=argc>1&&!strcmp(argv[1],"--refusal");
    char parent[]="/tmp/dunlin-workspace-shell-XXXXXX";
    assert(mkdtemp(parent));
    char root[256],nested[256],outside[256],allowed[256],started[256],late[256],fired[256],
        linked[256],old_peer[256],moved[256];
    snprintf(root,sizeof root,"%s/root",parent);
    snprintf(nested,sizeof nested,"%s/root/nested",parent);
    snprintf(outside,sizeof outside,"%s/outside",parent);
    snprintf(allowed,sizeof allowed,"%s/root/allowed",parent);
    snprintf(started,sizeof started,"%s/root/started",parent);
    snprintf(late,sizeof late,"%s/root/late",parent);
    snprintf(fired,sizeof fired,"%s/root/fired",parent);
    snprintf(linked,sizeof linked,"%s/root/linked",parent);
    snprintf(old_peer,sizeof old_peer,"%s/root/old-peer",parent);
    snprintf(moved,sizeof moved,"%s/moved",parent);
    assert(!mkdir(root,0700)&&!mkdir(nested,0700));
    struct stat st;
    assert(!stat(root,&st));
    dl_shell_transport_v1 transport;
    assert(!dl_workspace_shell_open(root,(uint64_t)st.st_dev,(uint64_t)st.st_ino+1,&transport));
    fixture s=open_shell(root);
    dl_shell_result r;
    if(refusal){
        assert(run(s,"printf forbidden > allowed",4000,&r)==DL_SHELL_UNAVAILABLE);
        assert(r.reset&&access(allowed,F_OK)!=0);
        dl_shell_result_clear(&r);
        close_shell(s);
        assert(!rmdir(nested)&&!rmdir(root)&&!rmdir(parent));
        puts("PASS unavailable confinement refuses the requested script before dispatch");
        return 0;
    }
    expect(s,"cd nested; export OBSERVED='scoped environment'; owned() { printf %s \"$OBSERVED\"; }","",0);
    expect(s,"printf '%s:' \"${PWD##*/}\"; owned; (exit 7)","nested:scoped environment",7);
    expect(s,"cd ..; printf permitted > allowed; if printf blocked 2>/dev/null > ../outside; then exit 3; fi; printf confined","confined",0);
    assert(!access(allowed,F_OK)&&access(outside,F_OK)!=0);
    puts("PASS actual workspace launch, same Bash cwd/env/function, exact nonzero exit, permitted write and outside write isolation");

    int held=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    assert(held>=0&&!flock(held,LOCK_EX|LOCK_NB));
    const char *blocked="printf forbidden > late";
    assert(run(s,blocked,120,&r)==DL_SHELL_TIMEOUT_BEFORE_DISPATCH);
    assert(!r.reset&&!r.length&&access(late,F_OK)!=0);
    dl_shell_result_clear(&r);
    unsigned checks=0;
    assert(dl_shell_session_run(s.session,blocked,strlen(blocked),4000,1024,
        cancel_while_waiting,&checks,&r)==DL_SHELL_CANCELLED_BEFORE_DISPATCH);
    assert(!r.reset&&!r.length&&access(late,F_OK)!=0);
    dl_shell_result_clear(&r);
    close(held);
    expect(s,"owned","scoped environment",0);
    puts("PASS workspace lease wait timeout and cancellation submit no command and retain Bash state");

    prewrite_stop stops[]={{root,0,1,0},{root,0,2,0},{root,1,1,0}};
    for(size_t i=0;i<sizeof stops/sizeof *stops;i++){
        prewrite_stop *stop=&stops[i];
        dl_shell_status expected=stop->expire?DL_SHELL_TIMEOUT_BEFORE_DISPATCH:DL_SHELL_CANCELLED_BEFORE_DISPATCH;
        assert(dl_shell_session_run(s.session,blocked,strlen(blocked),stop->expire?150:4000,1024,
            stop_with_lease,stop,&r)==expected);
        assert(!r.reset&&!r.length&&access(late,F_OK)!=0);
        dl_shell_result_clear(&r);
        int free_lease=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        assert(free_lease>=0&&!flock(free_lease,LOCK_EX|LOCK_NB));
        close(free_lease);
        expect(s,"owned","scoped environment",0);
    }
    fixture fresh=open_shell(root);
    prewrite_stop before_boot={root,0,1,0};
    assert(dl_shell_session_run(fresh.session,blocked,strlen(blocked),4000,1024,
        stop_with_lease,&before_boot,&r)==DL_SHELL_CANCELLED_BEFORE_DISPATCH);
    assert(!r.reset&&!r.length&&access(late,F_OK)!=0);
    dl_shell_result_clear(&r);
    close_shell(fresh);
    expect(s,"owned","scoped environment",0);
    puts("PASS after-lease cancellation and deadline before write retain Bash state and release the lease");

    prewrite_stop bootstrap_stops[]={{root,0,2,0},{root,0,4,0},{root,1,2,0}};
    for(size_t i=0;i<sizeof bootstrap_stops/sizeof *bootstrap_stops;i++){
        prewrite_stop *stop=&bootstrap_stops[i];
        fixture booting=open_shell(root);
        dl_shell_status expected=stop->expire?DL_SHELL_TIMEOUT_BEFORE_DISPATCH:DL_SHELL_CANCELLED_BEFORE_DISPATCH;
        dl_shell_status actual=dl_shell_session_run(booting.session,blocked,strlen(blocked),stop->expire?150:4000,
            1024,stop_with_lease,stop,&r);
        if(actual!=expected)
            fprintf(stderr,"bootstrap stop after observation %u: got %d, wanted %d\n",stop->stop_at,actual,expected);
        assert(actual==expected&&stop->observations>=stop->stop_at);
        assert(!r.reset&&!r.length&&r.exit_code==-1&&access(late,F_OK)!=0);
        dl_shell_result_clear(&r);
        int free_lease=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        assert(free_lease>=0&&!flock(free_lease,LOCK_EX|LOCK_NB));
        close(free_lease);
        expect(booting,"printf '%s' \"${OBSERVED-fresh}\"","fresh",0);
        close_shell(booting);
    }
    puts("PASS interrupted private Bash startup reaps the interpreter, submits no user script and allows a new session");

    ah_tool_service peer;
    assert(!ah_linux_tools(&peer,nested));
    assert(run(s,"printf rejected > late",4000,&r)==DL_SHELL_UNAVAILABLE);
    assert(r.reset&&access(late,F_OK)!=0);
    dl_shell_result_clear(&r);
    expect(s,"printf '%s:' \"${OBSERVED-new}\"; if printf blocked 2>/dev/null > nested/forbidden; then exit 6; fi; printf peer-protected","new:peer-protected",0);
    ah_linux_tools_close(&peer);
    assert(!rename(nested,old_peer)&&!mkdir(nested,0700));
    assert(!ah_linux_tools(&peer,nested));
    assert(run(s,"printf no > late",4000,&r)==DL_SHELL_UNAVAILABLE&&r.reset);
    dl_shell_result_clear(&r);
    assert(!rmdir(old_peer));
    expect(s,":","",0);
    ah_linux_tools_close(&peer);
    assert(run(s,"printf no > late",4000,&r)==DL_SHELL_UNAVAILABLE&&r.reset);
    dl_shell_result_clear(&r);
    FILE *target=fopen(outside,"w");
    assert(target&&fputs("original",target)>=0&&!fclose(target));
    assert(!link(outside,linked));
    assert(run(s,"printf blocked > linked",4000,&r)==DL_SHELL_UNAVAILABLE&&r.reset);
    dl_shell_result_clear(&r);
    assert(!unlink(linked)&&!unlink(outside));
    expect(s,":","",0);
    assert(!rename(root,moved));
    assert(run(s,"printf no > late",4000,&r)==DL_SHELL_UNAVAILABLE&&r.reset);
    dl_shell_result_clear(&r);
    assert(!rename(moved,root)&&access(late,F_OK)!=0);
    puts("PASS moved root and peer changes, including same-path replacement, invalidate before dispatch; nested peer and hardlink fail closed");

    assert(run(s,"printf returned; (sleep 3; printf late > late) &",4000,&r)==DL_SHELL_UNKNOWN);
    assert(r.reset&&r.length==8&&!memcmp(r.output,"returned",8));
    dl_shell_result_clear(&r);
    expect(s,"printf '%s' \"${OBSERVED-new}\"","new",0);
    assert(run(s,"setsid /bin/sh -c 'sleep 3; printf late > late' &",4000,&r)==DL_SHELL_UNKNOWN);
    assert(r.reset);
    dl_shell_result_clear(&r);
    assert(run(s,"printf end; exit 14",4000,&r)==DL_SHELL_EXITED);
    assert(r.exit_code==14&&r.reset);
    matches(&r,"end");

    const char *stop="printf began > started; sleep 3; printf late > late";
    cancellation trigger={started,root};
    assert(dl_shell_session_run(s.session,stop,strlen(stop),4000,1024,cancel_on_file,&trigger,&r)==DL_SHELL_CANCELLED);
    assert(r.reset&&!access(started,F_OK));
    dl_shell_result_clear(&r);
    int lease=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    assert(lease>=0&&!flock(lease,LOCK_EX|LOCK_NB));
    close(lease);
    expect(s,":","",0);
    assert(run(s,"printf partial; sleep 3; printf late > late",600,&r)==DL_SHELL_TIMEOUT);
    assert(r.reset);
    matches(&r,"partial");
    close_shell(s);
    puts("PASS extra owned background and detached subprocesses force reset; exit, cancellation and timeout reap the shell");

    pid_t owner=fork();
    assert(owner>=0);
    if(!owner){
        fixture child=open_shell(root);
        run(child,"printf once >> fired; sleep 3; printf late > late",8000,&r);
        _exit(90);
    }
    wait_for_path(fired);
    assert(!kill(owner,SIGKILL));
    int status=0;
    assert(waitpid(owner,&status,0)==owner&&WIFSIGNALED(status));
    nap(3200);
    assert(access(late,F_OK)!=0);
    fixture reopened=open_shell(root);
    expect(reopened,"cat fired","once",0);
    close_shell(reopened);
    assert(!unlink(allowed)&&!unlink(started)&&!unlink(fired));
    assert(!rmdir(nested)&&!rmdir(root)&&!rmdir(parent));
    puts("PASS abrupt owner loss stops active descendants and subsequent interpreter does not replay the effect");
}
