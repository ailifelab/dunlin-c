#include "workspace_local_command.h"
#include "workspace_local_command_protocol.h"
#include "../process_progress.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int read, write;
} command_pipe;

static void close_end(int *fd) {
    if (*fd >= 0) close(*fd);
    *fd = -1;
}

static int command_pipe_open(command_pipe *channel) {
    int ends[2];
    if (pipe(ends)) return errno;
    channel->read = fcntl(ends[0], F_DUPFD_CLOEXEC, dc_command_shell_fd + 1);
    int error = channel->read < 0 ? errno : 0;
    if (!error) {
        channel->write = fcntl(ends[1], F_DUPFD_CLOEXEC, dc_command_shell_fd + 1);
        if (channel->write < 0) error = errno;
    }
    close(ends[0]);
    close(ends[1]);
    return error;
}

static CFDataRef stage_bookmark(int stage) {
    char path[PATH_MAX];
    struct stat pinned, named;
    if (fcntl(stage, F_GETPATH, path) < 0 || fstat(stage, &pinned) ||
        !S_ISDIR(pinned.st_mode) || lstat(path, &named) ||
        pinned.st_dev != named.st_dev || pinned.st_ino != named.st_ino) return NULL;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path,
        (CFIndex)strnlen(path, sizeof path), true);
    if (!url) return NULL;
    CFDataRef bookmark = CFURLCreateBookmarkData(NULL, url, 0, NULL, NULL, NULL);
    CFRelease(url);
    return bookmark;
}

static int start_supervisor_input(const workspace_local_command *command, int stage,
    command_pipe grant, command_pipe lifetime, command_pipe state, command_pipe output, int input, pid_t *pid) {
    char *argv[dc_command_arg_limit + 3] = {(char *)command->supervisor, (char *)command->runner};
    for (size_t i = 0; command->argv[i]; ++i) {
        if (i >= dc_command_arg_limit) return E2BIG;
        argv[i + 2] = (char *)command->argv[i];
    }

    posix_spawn_file_actions_t actions;
    int error = posix_spawn_file_actions_init(&actions);
    if (!error) {
        const int targets[] = {STDOUT_FILENO, STDERR_FILENO, dc_command_bookmark_fd,
            dc_command_workspace_fd, dc_command_lifetime_fd, dc_command_settlement_fd};
        const int sources[] = {output.write, output.write, grant.read, stage, lifetime.read, state.write};
        for (size_t i = 0; !error && i < sizeof targets / sizeof targets[0]; ++i)
            error = posix_spawn_file_actions_adddup2(&actions, sources[i], targets[i]);
        if (!error && input >= 0)
            error = posix_spawn_file_actions_adddup2(&actions, input, dc_command_shell_fd);
        posix_spawnattr_t attributes;
        if (!error) error = posix_spawnattr_init(&attributes);
        if (!error) {
            sigset_t empty;
            sigemptyset(&empty);
            error = posix_spawnattr_setsigmask(&attributes, &empty);
            if (!error) error = posix_spawnattr_setflags(&attributes,
                POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK);
            char *environment[] = {"PATH=/usr/bin:/bin", "LANG=C.UTF-8", NULL};
            if (!error) error = posix_spawn(pid, argv[0], &actions, &attributes, argv, environment);
            posix_spawnattr_destroy(&attributes);
        }
        posix_spawn_file_actions_destroy(&actions);
    }
    return error;
}
static int start_supervisor(const workspace_local_command *command, int stage,
    command_pipe grant, command_pipe lifetime, command_pipe state, command_pipe output, pid_t *pid) {
    return start_supervisor_input(command,stage,grant,lifetime,state,output,-1,pid);
}

static uint64_t uptime_ms(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / UINT64_C(1000000);
}

typedef struct {
    unsigned char frames[dc_command_frame_size * 2 + 1];
    size_t frame_bytes, output_bytes;
} command_streams;

static int drain_frames(int fd, command_streams *streams) {
    size_t available = sizeof streams->frames - streams->frame_bytes;
    if (!available) return EPROTO;
    ssize_t n;
    do n = read(fd, streams->frames + streams->frame_bytes, available);
    while (n < 0 && errno == EINTR);
    if (n < 0) return errno == EAGAIN ? 0 : errno;
    streams->frame_bytes += (size_t)n;
    return streams->frame_bytes == sizeof streams->frames ? EPROTO : 0;
}

static int drain_output(int fd, const workspace_local_command *command, command_streams *streams,
    size_t request, size_t *consumed) {
    unsigned char bytes[8192];
    if (request > sizeof bytes) request = sizeof bytes;
    ssize_t n;
    do n = read(fd, bytes, request);
    while (n < 0 && errno == EINTR);
    *consumed = 0;
    if (n < 0) return errno == EAGAIN ? 0 : errno;
    *consumed = (size_t)n;
    size_t remaining = command->output_limit - streams->output_bytes;
    size_t delivered = *consumed < remaining ? *consumed : remaining;
    if (delivered && command->output &&
        !command->output(command->context, bytes, delivered)) return EIO;
    streams->output_bytes += delivered;
    return 0;
}

static bool frame_is(const unsigned char *frame, unsigned char kind) {
    return frame[0] == 'D' && frame[1] == 'C' && frame[2] == 1 && frame[3] == kind;
}

static int terminal(const command_streams *streams, int status, int *exit_code) {
    const unsigned char *first = streams->frames;
    if (!WIFEXITED(status)) return EIO;
    if (streams->frame_bytes == dc_command_frame_size && frame_is(first, dc_command_refused) &&
        (first[4] == 126 || first[4] == 127) && WEXITSTATUS(status) == 126)
        return first[4] == 127 ? ENOENT : EACCES;
    /* Runner 在 posix_spawn 前先发 started；启动失败时追加 refused。该组合
     * 仍证明命令未运行，不能因为多了一帧而退化成未知效果。 */
    if (streams->frame_bytes == 2 * dc_command_frame_size &&
        frame_is(first, dc_command_started) &&
        frame_is(first + dc_command_frame_size, dc_command_refused) &&
        (first[dc_command_frame_size + 4] == 126 || first[dc_command_frame_size + 4] == 127) &&
        WEXITSTATUS(status) == 126)
        return first[dc_command_frame_size + 4] == 127 ? ENOENT : EACCES;
    if (streams->frame_bytes != 2 * dc_command_frame_size || !frame_is(first, dc_command_started) ||
        first[4] || !frame_is(first + dc_command_frame_size, dc_command_exited) || WEXITSTATUS(status))
        return EPROTO;
    *exit_code = first[2 * dc_command_frame_size - 1];
    return 0;
}

static int await_supervisor(pid_t pid, command_pipe *grant, command_pipe *lifetime,
    int state, int output, CFDataRef bookmark, const workspace_local_command *command, int *exit_code, const ah_hooks *hooks) {
    uint64_t start = uptime_ms(), last = start;
    uint64_t deadline = start + command->timeout_ms, reap_deadline = 0;
    const unsigned char *bytes = CFDataGetBytePtr(bookmark);
    size_t sent = 0, size = (size_t)CFDataGetLength(bookmark);
    command_streams streams = {0};
    int error = 0, status;
    for (;;) {
        pid_t reaped = waitpid(pid, &status, WNOHANG);
        if (reaped == pid) break;
        if (reaped < 0 && errno != EINTR) return errno;
        uint64_t now = uptime_ms();
        if (!error && command->cancelled && command->cancelled(command->context)) error = ECANCELED;
        if (!error && now >= deadline) error = ETIMEDOUT;
        if (!error) process_progress(hooks, start, now, &last, streams.output_bytes);
        if (error && !reap_deadline) {
            close_end(&lifetime->write);
            close_end(&grant->write);
            reap_deadline = now + 1000;
        }
        if (reap_deadline && now >= reap_deadline) {
            (void)kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return error;
        }
        struct pollfd channels[] = {{state, POLLIN, 0}, {output, POLLIN, 0}, {grant->write, POLLOUT, 0}};
        int ready = poll(channels, sizeof channels / sizeof channels[0], 20);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) {
            if (!error) error = errno;
            continue;
        }
        if (error) continue;
        if (channels[0].revents) error = drain_frames(state, &streams);
        size_t consumed;
        if (!error && channels[1].revents) error = drain_output(output, command, &streams, 8192, &consumed);
        if (!error && channels[2].revents) {
            ssize_t n = write(grant->write, bytes + sent, size - sent);
            if (n > 0) sent += (size_t)n;
            else if (n < 0 && errno != EINTR && errno != EAGAIN && errno != EPIPE) error = errno;
            if (sent == size || (n < 0 && errno == EPIPE)) close_end(&grant->write);
        }
    }
    if (error) return error;
    error = drain_frames(state, &streams);
    if (error) return error;
    // The supervisor is reaped. Read the bytes already queued, even if a
    // descendant retained a writer. EOF is not a settlement signal.
    int pending = 0;
    if (ioctl(output, FIONREAD, &pending)) return errno;
    while (pending > 0) {
        size_t consumed;
        error = drain_output(output, command, &streams, (size_t)pending, &consumed);
        if (error) return error;
        if (!consumed) break;
        pending -= (int)consumed;
    }
    return terminal(&streams, status, exit_code);
}

int workspace_local_command_run(const workspace_local_command *command, int stage, int *exit_code) {
    return workspace_local_command_run_observed(command, stage, exit_code, NULL);
}

int workspace_local_command_run_observed(const workspace_local_command *command, int stage,
    int *exit_code, const ah_hooks *hooks) {
    if (exit_code) *exit_code = -1;
    if (!command || !exit_code || !command->supervisor || command->supervisor[0] != '/' ||
        !command->runner || command->runner[0] != '/' || !command->argv || !command->argv[0] ||
        command->argv[0][0] != '/' || !command->timeout_ms) {
        errno = EINVAL;
        return -1;
    }
    if (command->cancelled && command->cancelled(command->context)) {
        errno = ECANCELED;
        return -1;
    }
    CFDataRef bookmark = stage_bookmark(stage);
    if (!bookmark) { errno = EACCES; return -1; }
    command_pipe grant = {-1, -1}, lifetime = {-1, -1}, state = {-1, -1}, output = {-1, -1};
    CFIndex length = CFDataGetLength(bookmark);
    int borrowed_stage = -1;
    int error = length > 0 && length <= dc_command_bookmark_limit ? 0 : EINVAL;
    if (!error) error = command_pipe_open(&grant);
    if (!error) error = command_pipe_open(&lifetime);
    if (!error) error = command_pipe_open(&state);
    if (!error) error = command_pipe_open(&output);
    if (!error) {
        borrowed_stage = fcntl(stage, F_DUPFD_CLOEXEC, dc_command_settlement_fd + 1);
        if (borrowed_stage < 0 || fcntl(grant.write, F_SETNOSIGPIPE, 1) < 0 ||
            fcntl(grant.write, F_SETFL, O_NONBLOCK) < 0 || fcntl(state.read, F_SETFL, O_NONBLOCK) < 0 ||
            fcntl(output.read, F_SETFL, O_NONBLOCK) < 0) error = errno;
    }
    pid_t pid;
    if (!error) error = start_supervisor(command, borrowed_stage, grant, lifetime, state, output, &pid);
    close_end(&borrowed_stage);
    close_end(&grant.read);
    close_end(&lifetime.read);
    close_end(&state.write);
    close_end(&output.write);
    if (!error)
        error = await_supervisor(pid, &grant, &lifetime, state.read, output.read, bookmark, command, exit_code, hooks);
    close_end(&grant.write);
    close_end(&lifetime.write);
    close_end(&state.read);
    close_end(&output.read);
    CFRelease(bookmark);
    if (!error) return 0;
    errno = error;
    return -1;
}

/* Stateful transport through the same signed, sandboxed runner and supervisor.
 * The generic session supplies nonce framing; this layer never retries bytes. */
#include <libproc.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct workspace_local_shell {
    workspace_local_bundle helpers;
    int directory;
    pid_t supervisor,group;
    command_pipe input,output,lifetime,state;
    command_streams streams;
    int unsafe;
    int group_pending; /* Valid reaped settlement; group absence not confirmed. */
    char root_path[PATH_MAX];
};
static void shell_channels(workspace_local_shell *s) {
    close_end(&s->input.read);close_end(&s->input.write);
    close_end(&s->output.read);close_end(&s->output.write);
    close_end(&s->lifetime.read);close_end(&s->lifetime.write);
    close_end(&s->state.read);close_end(&s->state.write);
}
static int shell_group(workspace_local_shell *s) {
    if(s->group>0)return 1;
    pid_t children[2]={0};
    int n=proc_listchildpids(s->supervisor,children,sizeof children);
    if(n!=1||children[0]<=0)return 0;
    s->group=children[0];return 1;
}
static int shell_group_empty(workspace_local_shell *s,int idle) {
    if(!s->group)return 0;
    pid_t members[64];errno=0;
    int n=proc_listpids(PROC_PGRP_ONLY,(uint32_t)s->group,members,sizeof members);
    if(n<0||(!n&&errno)||n>=(int)sizeof members||n%(int)sizeof(pid_t))return 0;
    int leader=0;
    for(int i=0;i<n/(int)sizeof(pid_t);i++)if(members[i]>0){
        if(!idle||members[i]!=s->group)return 0;
        leader++;
    }
    return idle?leader==1:1;
}
static int shell_reset(void *user) {
    workspace_local_shell *s=user;
    if(s->group_pending){
        if(!shell_group_empty(s,0))return 0;
        s->group_pending=0;s->group=0;s->unsafe=0;
        return 1;
    }
    if(!s->supervisor)return !s->unsafe;
    (void)shell_group(s);
    close_end(&s->lifetime.write);close_end(&s->input.write);
    uint64_t deadline=uptime_ms()+2000;
    int status=0;
    for(;;){
        if(s->state.read>=0&&drain_frames(s->state.read,&s->streams))s->unsafe=1;
        pid_t got=waitpid(s->supervisor,&status,WNOHANG);
        if(got==s->supervisor)break;
        if(got<0&&errno!=EINTR){s->unsafe=1;return 0;}
        if(uptime_ms()>=deadline)return 0;
        struct pollfd p={s->state.read,POLLIN,0};poll(&p,1,10);
    }
    /* After wait, all fixed frames are available; do not equate a killed
     * supervisor alone with successful group cleanup. */
    if(s->state.read>=0&&drain_frames(s->state.read,&s->streams))s->unsafe=1;
    const unsigned char *f=s->streams.frames;
    int refused=s->streams.frame_bytes==dc_command_frame_size&&frame_is(f,dc_command_refused);
    int settled=s->streams.frame_bytes==2*dc_command_frame_size&&frame_is(f,dc_command_started)&&
        (frame_is(f+dc_command_frame_size,dc_command_exited)||frame_is(f+dc_command_frame_size,dc_command_interrupted));
    int verified=!s->unsafe&&WIFEXITED(status);
    int rejected=verified&&refused&&WEXITSTATUS(status)==126;
    s->group_pending=verified&&settled&&(WEXITSTATUS(status)==0||WEXITSTATUS(status)==125);
    s->supervisor=0;s->unsafe=!rejected;
    shell_channels(s);
    if(s->group_pending){
        if(!shell_group_empty(s,0))return 0;
        s->group_pending=0;s->group=0;s->unsafe=0;
        return 1;
    }
    s->group=0;
    return rejected;
}
static int shell_entropy(void *user,void *bytes,size_t length) {
    (void)user;arc4random_buf(bytes,length);return 1;
}
static int shell_start(workspace_local_shell *s,unsigned timeout,dl_shell_cancelled cancel,void *u) {
    command_pipe grant={-1,-1};
    s->streams=(command_streams){0};s->group=0;
    if(command_pipe_open(&grant)||command_pipe_open(&s->input)||command_pipe_open(&s->output)||
       command_pipe_open(&s->lifetime)||command_pipe_open(&s->state))goto failed;
    for(int i=0;i<2;i++){
        int fd=i?s->state.read:s->output.read;
        if(fcntl(fd,F_SETFL,O_NONBLOCK))goto failed;
    }
    if(fcntl(s->input.write,F_SETFL,O_NONBLOCK)||fcntl(grant.write,F_SETFL,O_NONBLOCK))goto failed;
    CFDataRef bookmark=stage_bookmark(s->directory);
    if(!bookmark)goto failed;
    const char *argv[]={DC_COMMAND_PERSISTENT_SHELL,NULL};
    workspace_local_command command={.supervisor=s->helpers.supervisor,.runner=s->helpers.runner,.argv=argv};
    int error=start_supervisor_input(&command,s->directory,grant,s->lifetime,s->state,s->output,s->input.read,&s->supervisor);
    close_end(&grant.read);close_end(&s->input.read);close_end(&s->output.write);
    close_end(&s->lifetime.read);close_end(&s->state.write);
    if(error){CFRelease(bookmark);goto failed;}
    size_t sent=0,length=(size_t)CFDataGetLength(bookmark);
    uint64_t deadline=uptime_ms()+timeout;
    int ready=0;
    while(uptime_ms()<deadline&&!(cancel&&cancel(u))){
        (void)shell_group(s);
        if(sent<length){
            ssize_t n=write(grant.write,CFDataGetBytePtr(bookmark)+sent,length-sent);
            if(n>0)sent+=(size_t)n;
            else if(n<0&&errno!=EINTR&&errno!=EAGAIN)break;
        }
        if(sent==length)close_end(&grant.write);
        if(drain_frames(s->state.read,&s->streams))break;
        if(s->streams.frame_bytes){
            if(s->streams.frame_bytes==dc_command_frame_size&&frame_is(s->streams.frames,dc_command_started)&&
               !s->streams.frames[4]&&shell_group(s)){ready=1;break;}
            if(s->streams.frame_bytes>=dc_command_frame_size)break;
        }
        struct pollfd p={s->state.read,POLLIN,0};poll(&p,1,10);
    }
    close_end(&grant.write);CFRelease(bookmark);
    return ready;
failed:
    close_end(&grant.read);close_end(&grant.write);
    if(!s->supervisor)shell_channels(s);
    return 0;
}
static dl_shell_wire_status shell_exchange_inner(void *user,const char *script,size_t length,unsigned timeout,
    dl_shell_cancelled cancelled,void *cancel_user,dl_shell_receive receive,void *receive_user,int *code) {
    workspace_local_shell *s=user;*code=-1;
    if(s->unsafe)return DL_SHELL_WIRE_REFUSED;
    struct stat pinned,named;
    if(fstat(s->directory,&pinned)||lstat(s->root_path,&named)||!S_ISDIR(named.st_mode)||
       pinned.st_dev!=named.st_dev||pinned.st_ino!=named.st_ino)return DL_SHELL_WIRE_ERROR;
    uint64_t deadline=uptime_ms()+timeout;
    if(cancelled&&cancelled(cancel_user))return DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH;
    if(!timeout)return DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH;
    if(!s->supervisor&&!shell_start(s,timeout,cancelled,cancel_user)){
        if(!shell_reset(s))return DL_SHELL_WIRE_ERROR;
        if(cancelled&&cancelled(cancel_user))return DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH;
        if(uptime_ms()>=deadline)return DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH;
        return DL_SHELL_WIRE_REFUSED;
    }
    /* Unattributed idle output or live group descendants cannot be assigned
     * to the next command; refuse rather than replay or silently drain it. */
    struct pollfd idle={s->output.read,POLLIN,0};
    if(poll(&idle,1,0)<0||idle.revents||!shell_group_empty(s,1))return DL_SHELL_WIRE_ERROR;
    size_t sent=0;
    int output_closed=0;
    for(;;){
        if(cancelled&&cancelled(cancel_user))return sent?DL_SHELL_WIRE_CANCELLED:DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH;
        if(uptime_ms()>=deadline)return sent?DL_SHELL_WIRE_TIMEOUT:DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH;
        struct pollfd p[3]={{s->input.write,sent<length?POLLOUT:0,0},{output_closed?-1:s->output.read,POLLIN,0},{s->state.read,POLLIN,0}};
        if(poll(p,3,10)<0){if(errno==EINTR)continue;return DL_SHELL_WIRE_ERROR;}
        if(p[0].revents&POLLOUT){
            ssize_t n=write(s->input.write,script+sent,length-sent);
            if(n>0)sent+=(size_t)n;
            else if(n<0&&errno!=EINTR&&errno!=EAGAIN)return DL_SHELL_WIRE_ERROR;
        }
        if(p[1].revents){
            unsigned char bytes[8192];ssize_t n=read(s->output.read,bytes,sizeof bytes);
            if(n>0&&!receive(receive_user,bytes,(size_t)n)){
                if(sent!=length)return DL_SHELL_WIRE_ERROR;
                /* Ordinary foreground children can be in final exit briefly
                 * after Bash writes its completion marker. */
                uint64_t quiet=uptime_ms()+100;
                do{
                    if(shell_group_empty(s,1)){
                        /* END has completed the parser. A short child may
                         * have queued output before leaving the group; do
                         * not discard it or feed the completed parser. */
                        struct pollfd tail={s->output.read,POLLIN,0};
                        return poll(&tail,1,0)==0&&!tail.revents?
                            DL_SHELL_WIRE_RECEIVED:DL_SHELL_WIRE_ERROR;
                    }
                    struct timespec pause={0,1000000};nanosleep(&pause,NULL);
                }while(uptime_ms()<quiet);
                return DL_SHELL_WIRE_ERROR;
            }
            if(n==0){
                output_closed=1;
            }
            if(n<0&&errno!=EINTR&&errno!=EAGAIN)return DL_SHELL_WIRE_ERROR;
        }
        if(p[2].revents){
            if(drain_frames(s->state.read,&s->streams))return DL_SHELL_WIRE_ERROR;
            if(s->streams.frame_bytes>dc_command_frame_size){
                if(s->streams.frame_bytes==2*dc_command_frame_size&&
                   frame_is(s->streams.frames+dc_command_frame_size,dc_command_exited)){
                    if(output_closed){*code=s->streams.frames[2*dc_command_frame_size-1];return DL_SHELL_WIRE_EXITED;}
                }else{
                    return DL_SHELL_WIRE_ERROR;
                }
            }
        }
        if(output_closed&&s->streams.frame_bytes==2*dc_command_frame_size&&
           frame_is(s->streams.frames+dc_command_frame_size,dc_command_exited)){
            *code=s->streams.frames[2*dc_command_frame_size-1];return DL_SHELL_WIRE_EXITED;
        }
        if(p[0].revents&(POLLERR|POLLHUP|POLLNVAL))return DL_SHELL_WIRE_ERROR;
    }
}
static dl_shell_wire_status shell_exchange(void *user,const char *script,size_t length,unsigned timeout,
    dl_shell_cancelled cancelled,void *cancel_user,dl_shell_receive receive,void *receive_user,int *code) {
    /* Block SIGPIPE only on this caller, consuming only a newly pending signal. */
    sigset_t set,old,pending;sigemptyset(&set);sigaddset(&set,SIGPIPE);
    if(pthread_sigmask(SIG_BLOCK,&set,&old))return DL_SHELL_WIRE_REFUSED;
    sigpending(&pending);int had=sigismember(&pending,SIGPIPE);
    dl_shell_wire_status result=shell_exchange_inner(user,script,length,timeout,cancelled,cancel_user,receive,receive_user,code);
    sigpending(&pending);
    if(!had&&!sigismember(&old,SIGPIPE)&&sigismember(&pending,SIGPIPE)){int caught;sigwait(&set,&caught);}
    pthread_sigmask(SIG_SETMASK,&old,NULL);return result;
}
workspace_local_shell *workspace_local_shell_open(const workspace_local_bundle *helpers,int directory,dl_shell_transport_v1 *out) {
    struct stat info;
    if(!helpers||!out||helpers->supervisor[0]!='/'||helpers->runner[0]!='/'||fstat(directory,&info)||!S_ISDIR(info.st_mode))return NULL;
    workspace_local_shell *s=calloc(1,sizeof *s);if(!s)return NULL;
    s->helpers=*helpers;s->directory=fcntl(directory,F_DUPFD_CLOEXEC,dc_command_shell_fd+1);
    s->input=s->output=s->lifetime=s->state=(command_pipe){-1,-1};
    if(s->directory<0||fcntl(s->directory,F_GETPATH,s->root_path)<0){
        if(s->directory>=0)close(s->directory);
        free(s);return NULL;
    }
    *out=(dl_shell_transport_v1){s,shell_entropy,shell_exchange,shell_reset};return s;
}
int workspace_local_shell_close(workspace_local_shell *s) {
    if(!s)return 1;
    if(!shell_reset(s))return 0;
    close(s->directory);free(s);return 1;
}
