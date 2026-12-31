#include "workspace_local_execute.h"
#include "../readonly_command_internal.h"
#include "workspace_local_operation.h"
#include "workspace_local_publication.h"
#include "workspace_local_bundle.h"
#include "workspace_local_command.h"
#include "../workspace_registry.h"

#include <errno.h>
#include <json-c/json.h>
#include <fcntl.h>
#include <removefile.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/acl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct json_object J;

static int private_directory(int fd) {
    struct stat info;
    if (fstat(fd, &info) || !S_ISDIR(info.st_mode) || info.st_uid != geteuid() ||
        (info.st_mode & 07777) != 0700) return 0;
    acl_t acl = acl_get_fd_np(fd, ACL_TYPE_EXTENDED);
    if (!acl) return errno == ENOENT;
    acl_free(acl);
    return 0;
}

static int store_directory(int parent, const char *name) {
    if (mkdirat(parent, name, 0700) && errno != EEXIST) return -1;
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0 && private_directory(fd) && fsync(parent) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

void workspace_local_host_store_close(workspace_local_host_store *store) {
    const int descriptors[] = {store->tasks, store->journal, store->registry};
    for (size_t i = 0; i < sizeof descriptors / sizeof descriptors[0]; i++)
        if (descriptors[i] >= 0) close(descriptors[i]);
    *store = (workspace_local_host_store){.tasks = -1, .journal = -1, .registry = -1};
}

int workspace_local_host_store_open(workspace_local_host_store *store, const char *state) {
    *store = (workspace_local_host_store){.tasks = -1, .journal = -1,
        .registry = -1};
    if (!state || state[0] != '/') return 0;
    int base = open(state, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    // 沿用已有日志目录，避免升级后重复派发已保留的操作。
    int root = base >= 0 && private_directory(base)
        ? store_directory(base, "workspace-guest") : -1;
    if (base >= 0) close(base);
    if (root < 0) goto fail;
    store->tasks = store_directory(root, "tasks");
    store->journal = store_directory(root, "journal");
    close(root);
    store->registry = workspace_registry_dir();
    if (store->tasks >= 0 && store->journal >= 0 && store->registry >= 0) return 1;
fail:
    workspace_local_host_store_close(store);
    return 0;
}

static int has_ancestor(int fd, int ancestor) {
    struct stat target, current;
    if (fstat(ancestor, &target) || !S_ISDIR(target.st_mode) || fstat(fd, &current) ||
        !S_ISDIR(current.st_mode)) return -1;
    int parent = openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parent < 0) return -1;
    for (;;) {
        if (current.st_dev == target.st_dev && current.st_ino == target.st_ino) {
            close(parent);
            return 1;
        }
        int next = openat(parent, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        close(parent);
        if (next < 0) return -1;
        struct stat info;
        if (fstat(next, &info)) { close(next); return -1; }
        if (info.st_dev == current.st_dev && info.st_ino == current.st_ino) {
            close(next);
            return 0;
        }
        current = info;
        parent = next;
    }
}

static int child_directory(int parent, const char *name) {
    if (mkdirat(parent, name, 0700)) return -1;
    return openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

static int valid_operation(const char *operation) {
    return operation && strlen(operation) == 64 &&
        strspn(operation, "0123456789abcdef") == 64;
}

static int prepare_attempt(const workspace_local_host_store *store, int workspace,
    const char *operation, const ah_hooks *hooks, ah_status *status, const char **reason) {
    if (hooks->cancelled && hooks->cancelled(hooks->user)) {
        *status = AH_CANCELLED;
        *reason = "cancelled before command preparation";
        return -1;
    }
    workspace_local_start_receipt existing;
    *status = AH_UNKNOWN;
    *reason = "command operation journal could not be verified";
    if (workspace_local_operation_inspect(store->journal, operation, &existing)) return -1;
    *reason = "command operation already reserved";
    if (existing.state != WORKSPACE_LOCAL_START_MISSING) return -1;
    const int external[] = {workspace, store->journal, store->registry};
    *status = AH_DENIED;
    *reason = "command task storage must be private";
    if (!private_directory(store->tasks)) return -1;
    *reason = "command task storage overlaps a protected directory";
    for (size_t i = 0; i < sizeof external / sizeof external[0]; ++i)
        if (external[i] >= 0 && (has_ancestor(store->tasks, external[i]) || has_ancestor(external[i], store->tasks)))
            return -1;
    if (mkdirat(store->tasks, operation, 0700)) {
        *status = errno == EEXIST ? AH_UNKNOWN : AH_FAILED;
        *reason = errno == EEXIST ? "command operation already reserved" : "could not reserve command operation";
        return -1;
    }
    int attempt = openat(store->tasks, operation, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (attempt < 0 || fsync(store->tasks)) {
        if (attempt >= 0) close(attempt);
        *status = AH_FAILED;
        *reason = "could not sync command operation reservation";
        return -1;
    }
    return attempt;
}

static int cleanup_attempt(int attempt) {
    /* Clean only per-attempt scratch after the helper has stopped. The
     * attempt directory itself is the durable reservation. */
    const removefile_flags_t flags = REMOVEFILE_RECURSIVE;
    int job_ok = !removefileat(attempt, "job", NULL, flags) || errno == ENOENT;
    int host_ok = !removefileat(attempt, "host", NULL, flags) || errno == ENOENT;
    return job_ok && host_ok;
}

static ah_status message(char **out, size_t cap, ah_status status, const char *text) {
    *out = strndup(text, cap);
    return *out ? status : AH_UNKNOWN;
}

static size_t text_prefix(const char *text, size_t size, size_t max) {
    if (size <= max) return size;
    while (max && ((unsigned char)text[max] & 0xc0) == 0x80) --max;
    return max;
}

static int stream_text(const char *bytes, size_t *size, int potentially_cut) {
    if (ah_utf8_text(bytes, *size)) return 1;
    if (!potentially_cut) return 0;
    /* A cap may split the final scalar. Try only the incomplete suffix,
     * and require a valid lead byte and continuation prefix. */
    size_t at = *size;
    while (at && *size - at < 3 && ((unsigned char)bytes[at - 1] & 0xc0) == 0x80) --at;
    if (!at) return 0;
    unsigned char lead = (unsigned char)bytes[at - 1];
    size_t width = lead >= 0xc2 && lead <= 0xdf ? 2 : lead >= 0xe0 && lead <= 0xef ? 3
        : lead >= 0xf0 && lead <= 0xf4 ? 4 : 0;
    if (!width || *size - at + 1 >= width || !ah_utf8_text(bytes, at - 1)) return 0;
    *size = at - 1;
    return 1;
}

static int contains_text(const char *text, size_t size, const char *needle) {
    size_t n = strlen(needle);
    if (!n || n > size) return 0;
    for (size_t i = 0; i + n <= size; i++)
        if (!memcmp(text + i, needle, n)) return 1;
    return 0;
}
static ah_status project(unsigned code, const char *output, size_t size, int include_status,const char *cwd, const char *scope,
    const ah_hooks *hooks, size_t cap, char **out) {
    static const char truncated[] = "\n[output truncated]\n";
    static const char omitted[] = "[non-UTF-8 output omitted]\n";
    static const char missing_hint[] =
        "note=command or executable path was not found in the sandboxed runner; "
        "check capabilities or host_exec resolvedProgram when authorized. "
        "/usr/bin/python3 may be an xcrun launcher and cannot be assumed usable inside App Sandbox. "
        "Use a verified executable within the permitted scope. Do not guess /opt/homebrew paths\n";
    int failed = code != 0;
    char label[6*PATH_MAX+96];
    size_t header = (size_t)snprintf(label, sizeof label,
        "exit_code=%u\n", code);
    if(cwd){
        struct json_object *path=json_object_new_string(cwd);
        if(!path)return AH_UNKNOWN;
        const char *encoded=json_object_to_json_string_ext(path,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE);
        if(!encoded){json_object_put(path);return AH_UNKNOWN;}
        header+=(size_t)snprintf(label+header,sizeof label-header,"cwd=%s\n",
            encoded);
        json_object_put(path);
    }
    if (scope) header += (size_t)snprintf(label+header, sizeof label-header, "%s", scope);
    if (code == 127 && output && size &&
        (contains_text(output, size, "No such file or directory") || contains_text(output, size, "not found")))
        header += (size_t)snprintf(label+header, sizeof label-header, "%s", missing_hint);
    if (code && output && contains_text(output, size, "xcrun: error: cannot be used within an App Sandbox"))
        header += (size_t)snprintf(label+header, sizeof label-header,
            "note=xcrun launcher unavailable in App Sandbox. For a file digest, use a plain single-file cat and check its sha256 field. Keep the same workspace and approval limits.\n");
    size_t prefix = include_status || failed || cwd ? header : 0;
    if (prefix > cap) return message(out, cap, AH_UNKNOWN, "command exit status exceeds output limit");
    size_t a = size > cap ? cap : size;
    if (!stream_text(output, &a, size > cap)) {
        output = omitted;
        a = sizeof omitted - 1;
    }
    size_t room = cap - prefix;
    int cut = size > cap || a > room;
    size_t marker = cut && room >= sizeof truncated - 1 ? sizeof truncated - 1 : 0;
    a = text_prefix(output, a, room - marker);
    size_t body = a + marker;
    char *text = malloc(header + body + 1);
    if (!text) return AH_UNKNOWN;
    memcpy(text, label, header);
    memcpy(text + header, output, a);
    memcpy(text + header + a, truncated, marker);
    text[header + body] = 0;
    if (hooks->event) hooks->event(hooks->user, "exec.result", text, header + body);
    if (!prefix) memmove(text, text + header, body + 1);
    *out = text;
    return failed ? AH_EXEC_FAILED : AH_DONE;
}

typedef struct {
    workspace_local_command command;
    const ah_hooks *hooks;
    uint64_t deadline;
    char *output;
    size_t output_size;
    char cwd[PATH_MAX];
    size_t receipt_cap;
    const char *scope;
} local_job;

static unsigned local_remaining(const local_job *job) {
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / UINT64_C(1000000);
    return now < job->deadline ? (unsigned)(job->deadline - now) : 0;
}

static int local_cancelled(void *context) {
    const local_job *job = context;
    return (job->hooks->cancelled && job->hooks->cancelled(job->hooks->user)) || !local_remaining(job);
}

static int local_output(void *context, const void *bytes, size_t size) {
    local_job *job = context;
    memcpy(job->output + job->output_size, bytes, size);
    job->output_size += size;
    return 1;
}

static int run_local(void *context, int stage, int *code) {
    local_job *job = context;
    job->command.timeout_ms = local_remaining(job);
    if (!job->command.timeout_ms) { errno = ETIMEDOUT; return -1; }
    if(fcntl(stage,F_GETPATH,job->cwd)<0)return -1;
    struct json_object *path=json_object_new_string(job->cwd);
    const char *encoded=path?json_object_to_json_string_ext(path,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE):NULL;
    if(!encoded){json_object_put(path);errno=ENOMEM;return -1;}
    size_t required=strlen(encoded)+sizeof("exit_code=255\ncwd=\n\n[output truncated]\n");
    json_object_put(path);
    if(job->scope)required+=strlen(job->scope);
    if(required>job->receipt_cap){errno=EOVERFLOW;return -1;}
    return workspace_local_command_run_observed(&job->command, stage, code, job->hooks);
}

/* 只识别单个字面脚本操作数，不解析 shell 代码。保留相对层级和同目录依赖。 */
static int script_scope(const char *root, const char *const argv[], const char **mapped,
                        char *relative, char *directory) {
    const char *program = strrchr(argv[0], '/');
    program = program ? program + 1 : argv[0];
    int python = !strcmp(program, "python3") || !strcmp(program, "python");
    if (!python && strcmp(program, "sh") && strcmp(program, "bash") &&
        strcmp(program, "zsh") && strcmp(program, "node") && strcmp(program, "ruby")) return 0;
    int i = python && argv[1] && !strcmp(argv[1], "-B") ? 2 : 1;
    const char *file = argv[i];
    if (!file || argv[i+1] || *file == '-') return 0;
    if (*file == '/') {
        size_t n = strlen(root);
        if (strncmp(file, root, n) || file[n] != '/') return 0;
        file += n + 1;
    }
    while (!strncmp(file, "./", 2)) file += 2;
    if (!*file || strlen(file) >= PATH_MAX - 2) return 0;
    for (int j = 0; j < i; ++j) mapped[j] = argv[j];
    snprintf(relative, PATH_MAX, "./%s", file);
    mapped[i] = relative;
    mapped[i+1] = NULL;
    const char *slash = strrchr(file, '/');
    size_t len = slash ? (size_t)(slash - file) : strlen(file);
    memcpy(directory, file, len);
    directory[len] = 0;
    return 1;
}


#define INFERRED_INPUT_MAX 64
static int inferred_add(char **inputs,size_t *count,const char *relative){
 if(!relative||!*relative||!strcmp(relative,".")||!strcmp(relative,"./"))return 1;
 if(*count>=INFERRED_INPUT_MAX)return 1;
 for(size_t i=0;i<*count;i++)if(!strcmp(inputs[i],relative))return 1;
 inputs[*count]=strdup(relative);
 if(!inputs[*count])return 0;
 (*count)++;return 1;
}
static int inferred_rel(int workspace,const char *root,const char *token,char relative[PATH_MAX]){
 if(!token||token[0]=='-'||strstr(token,"../")||!strcmp(token,"..")||strstr(token,"/.."))return 0;
 if(token[0]=='/'){
  size_t n=strlen(root);
  if(strncmp(token,root,n)||(token[n]&&token[n]!='/'))return 0;
  const char *p=token+n;if(*p=='/')p++;if(!*p)return 0;
  if(snprintf(relative,PATH_MAX,"%s",p)<0||strlen(relative)>=PATH_MAX)return 0;
 }else{
  const char *p=token;while(!strncmp(p,"./",2))p+=2;
  if(!*p)return 0;
  snprintf(relative,PATH_MAX,"%s",p);
 }
 struct stat st;
 return !fstatat(workspace,relative,&st,AT_SYMLINK_NOFOLLOW);
}
static int inferred_inputs(int workspace,const char *const argv[],char **inputs,size_t *count){
 char root[PATH_MAX];
 if(!argv||fcntl(workspace,F_GETPATH,root)<0)return 0;
 const char *command=(argv[0]&&argv[1]&&!strcmp(argv[1],"-c")&&argv[2])?argv[2]:NULL;
 if(command){
  J *segments=dc_literal_shell_segments(command);
  if(!segments)return 0;
  int ok=1;
  for(size_t i=0;i<json_object_array_length(segments);i++){
   J *segment=json_object_array_get_idx(segments,i),*words=NULL;
   if(!json_object_is_type(segment,json_type_object)||json_object_object_get_ex(segment,"argv",&words)!=TRUE||
      !json_object_is_type(words,json_type_array)){ok=0;break;}
   for(size_t j=1;j<json_object_array_length(words);j++){
    char relative[PATH_MAX];
    const char *token=json_object_get_string(json_object_array_get_idx(words,j));
    if(inferred_rel(workspace,root,token,relative)&&!inferred_add(inputs,count,relative)){ok=0;break;}
   }
   if(!ok)break;
  }
  json_object_put(segments);
  if(!ok)return 0;
 }else{
  for(size_t i=1;argv[i];i++){
   char relative[PATH_MAX];
   if(inferred_rel(workspace,root,argv[i],relative)&&!inferred_add(inputs,count,relative))return 0;
  }
 }
 return *count>0;
}
ah_status workspace_local_host_execute(void *context, int workspace, const char *operation,
    const char *const argv[], int include_status, const ah_hooks *hooks, size_t cap,
    unsigned timeout, char **out) {
    const workspace_local_host_store *store = context;
    *out = NULL;
    uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / UINT64_C(1000000);
    char path[PATH_MAX];
    workspace_local_bundle bundle;
    if (!valid_operation(operation) || workspace_fd_path(workspace, path))
        return message(out, cap, AH_DENIED, "Local command workspace identity changed");
    if (!workspace_local_bundle_resolve(&bundle))
        return message(out, cap, AH_DENIED, "Local project command helper failed code signature validation");
    ah_status status = AH_FAILED;
    const char *reason = NULL;
    int attempt = prepare_attempt(store, workspace, operation, hooks, &status, &reason);
    if (attempt < 0) return message(out, cap, status, reason);
    int job_fd = child_directory(attempt, "job");
    int gate = openat(store->registry, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    local_job job = {.hooks = hooks, .deadline = start + timeout, .output = malloc(cap + 1),.receipt_cap=cap};
    status = AH_FAILED;
    reason = "Could not prepare private local command workspace";
    if (job_fd >= 0 && gate >= 0 && job.output) {
        char relative[PATH_MAX], directory[PATH_MAX];
        const char *mapped[4], *single[] = {directory, NULL};
        const char *const *inputs = store->scoped ? store->inputs : NULL;
        if (script_scope(path, argv, mapped, relative, directory)) {
            argv = mapped;
            if (!inputs) {
                inputs = single;
                job.scope = strchr(relative+2, '/') ? "workspace_inputs=script_directory_only\n"
                                                   : "workspace_inputs=script_file_only\n";
            }
        }
        if (store->scoped) {
            if (inputs[0] && !strcmp(inputs[0], ".") && !inputs[1]) inputs = NULL;
            else job.scope = "workspace_inputs=explicit_only\n";
        }
        job.command = (workspace_local_command){
            bundle.supervisor, bundle.runner, argv, timeout, cap + 1, local_cancelled, local_output, &job};
        workspace_local_worktree pending = {workspace, job_fd, store->journal, gate, path, operation, timeout, inputs};
        workspace_snapshot_limits limits = {
            .bytes = UINT64_C(1073741824), .entries = 100000, .depth = 64,
            .cancelled = local_cancelled, .context = &job};
        workspace_local_worktree_result result;
        int snapshot_error = 0;
        int rc = workspace_run_local_worktree_checked(&pending, &limits, run_local, &job, &result, &snapshot_error);
        int error = errno;
        gate = -1;
        /* 完整快照超限时，若命令里能解析出已存在的项目内文件/目录操作数，
         * 用推断出的最小输入重试一次；解析不出仍保留原拒绝证据。 */
        if (rc && snapshot_error == EFBIG && !store->scoped && !inputs &&
            result.exit_code == -1 && !job.cwd[0] &&
            !result.publication.applied && !result.publication.uncertain && !local_cancelled(&job)) {
            char *inferred[INFERRED_INPUT_MAX] = {0};
            size_t inferred_count = 0;
            if (inferred_inputs(workspace, argv, inferred, &inferred_count)) {
                // 第一次超限时三份视图已经建好。仅清理未派发的临时工作树，
                // 保留独占操作目录和原截止时间。复用旧目录会在建基线时收到 EEXIST。
                close(job_fd);
                job_fd = -1;
                if (cleanup_attempt(attempt) && !local_cancelled(&job))
                    job_fd = child_directory(attempt, "job");
                if (job_fd >= 0)
                    gate = openat(store->registry, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
                unsigned remaining = local_remaining(&job);
                if (gate >= 0 && remaining && !local_cancelled(&job)) {
                    workspace_local_worktree retry = {workspace, job_fd, store->journal, gate, path, operation, remaining,
                        (const char *const *)inferred};
                    workspace_local_worktree_result retry_result;
                    int retry_snapshot_error = 0;
                    job.scope = "workspace_inputs=inferred_operands\n";
                    rc = workspace_run_local_worktree_checked(&retry, &limits, run_local, &job, &retry_result, &retry_snapshot_error);
                    error = errno; snapshot_error = retry_snapshot_error; result = retry_result;
                    gate = -1;
                }
            }
            for (size_t i = 0; i < inferred_count; i++) free(inferred[i]);
        }
        if (!rc) {
            status = project((unsigned)result.exit_code, job.output, job.output_size,
                include_status, job.cwd, job.scope, hooks, cap, out);
            reason = "Local command output could not be collected";
        } else if (result.publication.applied || result.publication.uncertain) {
            status = AH_UNKNOWN;
            reason = "Local project changes may have been partly applied; check the existing operation before retrying";
        } else if (snapshot_error) {
            /* 只消费本次事务在启动前给出的明确证据。已启动或旧操作仍走原有待核对路径。 */
            if (snapshot_error == ECANCELED || snapshot_error == ETIMEDOUT || local_cancelled(&job)) {
                int expired = snapshot_error == ETIMEDOUT || !local_remaining(&job);
                status = expired ? AH_TOOL_TIMEOUT_BEFORE_EFFECT : AH_CANCELLED;
                reason = expired ? "项目快照准备超时，命令未启动。" : "项目快照准备已取消，命令未启动。";
            } else {
                status = AH_TOOL_REPORTED_FAILURE;
                reason = snapshot_error == EFBIG ?
                    "项目快照超出限制（1 GiB、10 万项或 64 层），命令未启动。请通过 workspace_inputs 指定所需的项目相对路径，或直接用文件工具读取。命令内切换目录无效，请勿原样重试。" :
                    snapshot_error == ENOENT && inputs ?
                    "指定的命令输入不存在，命令未启动。请核对 workspace_inputs 中的项目相对路径。" :
                    snapshot_error == ENOTSUP ?
                    "项目快照包含不支持的文件类型，命令未启动。请用文件工具直接读取所需输入，或将较小的子目录单独设为项目。命令内切换目录无效，请勿原样重试。" :
                    snapshot_error == ENOSPC ?
                    "磁盘空间不足，无法建立项目快照，命令未启动。" :
                    "无法建立项目快照，命令未启动。请检查目录权限和文件变化，或改用文件读取工具。";
            }
        } else if (error == ECANCELED || error == ETIMEDOUT) {
            status = error == ETIMEDOUT || !local_remaining(&job) ? AH_TIMEOUT : AH_CANCELLED;
            reason = status == AH_TIMEOUT ? "Local project command timed out" : "Local project command cancelled";
        } else if ((error == EACCES || error == ENOENT) && result.exit_code < 0) {
            /* 受签 runner 在启动子进程前拒绝或找不到被执行文件：没有派发任何命令
             * 效果，结算为可继续的失败回执，不能留下 pending 未知状态。 */
            status = AH_TOOL_REPORTED_FAILURE;
            reason = error == ENOENT ?
                "Local command runner could not find the executable or path; command was not started" :
                "Local command runner refused to start the command (permission or security-scope check); command was not started";
        } else if (error == EOVERFLOW) {
            status=AH_BUDGET;
            reason="Command not started: output budget cannot retain absolute cwd and exit_code";
        } else if (error == ESTALE) {
            reason = "Project changed while the local command was running; staged edits could not be applied";
        } else {
            status = AH_UNKNOWN;
            reason = error == EALREADY ? "Local command operation already reserved"
                                       : "Local project command outcome could not be collected";
        }
    }
    if (gate >= 0) close(gate);
    if (job_fd >= 0) close(job_fd);
    free(job.output);
    if (status != AH_UNKNOWN) (void)cleanup_attempt(attempt);
    close(attempt);
    return *out ? status : message(out, cap, status, reason);
}

/* Copy only requested syntax input/configuration into the private sandbox.
 * No source symlinks, hard links or publication path are accepted. */
static int probe_copy_input(int source,int snapshot,const char *path,int required,size_t *remaining){
    if(!path||!*path||path[0]=='/'||strlen(path)>=PATH_MAX)return 0;
    char copy[PATH_MAX];snprintf(copy,sizeof copy,"%s",path);
    int from=dup(source),to=dup(snapshot),ok=0,in=-1,out=-1;
    if(from<0||to<0)goto done;
    char *leaf=copy;
    for(char *slash; (slash=strchr(leaf,'/')); leaf=slash+1){
        *slash=0;
        if(!*leaf||!strcmp(leaf,".")||!strcmp(leaf,".."))goto done;
        int next=openat(from,leaf,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(next<0)goto done;
        close(from);from=next;
        if(mkdirat(to,leaf,0700)&&errno!=EEXIST)goto done;
        next=openat(to,leaf,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(next<0)goto done;
        close(to);to=next;
    }
    if(!*leaf||!strcmp(leaf,".")||!strcmp(leaf,".."))goto done;
    in=openat(from,leaf,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
    if(in<0){ok=!required&&errno==ENOENT;goto done;}
    struct stat before,after;
    if(fstat(in,&before)||!S_ISREG(before.st_mode)||before.st_nlink!=1||before.st_size<0||
       before.st_size>1048576||(uintmax_t)before.st_size>*remaining)goto done;
    out=openat(to,leaf,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if(out<0)goto done;
    char bytes[8192];size_t used=0;
    for(;;){
        ssize_t n=read(in,bytes,sizeof bytes);
        if(n<0&&errno==EINTR)continue;
        if(n<0||used+(size_t)n>(size_t)before.st_size)goto done;
        if(!n)break;
        size_t at=0;
        while(at<(size_t)n){ssize_t wrote=write(out,bytes+at,(size_t)n-at);if(wrote<0&&errno==EINTR)continue;if(wrote<=0)goto done;at+=(size_t)wrote;}
        used+=(size_t)n;
    }
    if(used!=(size_t)before.st_size||fstat(in,&after)||before.st_dev!=after.st_dev||
       before.st_ino!=after.st_ino||before.st_size!=after.st_size||
       before.st_mtimespec.tv_sec!=after.st_mtimespec.tv_sec||before.st_mtimespec.tv_nsec!=after.st_mtimespec.tv_nsec||
       before.st_ctimespec.tv_sec!=after.st_ctimespec.tv_sec||before.st_ctimespec.tv_nsec!=after.st_ctimespec.tv_nsec)goto done;
    *remaining-=used;ok=1;
done:
    if(in>=0)close(in);if(out>=0)close(out);if(from>=0)close(from);if(to>=0)close(to);
    return ok;
}

static int probe_add(struct json_object *object,const char *key,struct json_object *value){
    if(value&&!json_object_object_add(object,key,value))return 1;
    json_object_put(value);return 0;
}

static ah_status local_host_probe(const workspace_local_host_store *store,int workspace,
    const char *const argv[],const char *input,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out,
    int discovery,int (*include_name)(const char *)){
    if(!out)return AH_INVALID_ARGUMENTS;
    *out=NULL;
    if(!store||!argv||!argv[0]||argv[0][0]!='/'||!hooks||!hooks->now_ms||!timeout||
       !cap||cap>16*1024*1024||!private_directory(store->tasks))return AH_INVALID_ARGUMENTS;
    if(hooks->cancelled&&hooks->cancelled(hooks->user))return AH_CANCELLED;
    workspace_local_bundle bundle;
    if(!workspace_local_bundle_resolve(&bundle))return message(out,cap,AH_TOOL_UNAVAILABLE,
        "Authenticated private probe helper unavailable. 请在设置中检查本机命令组件。若应用刚更新或重建，请重新打开应用");
    if(has_ancestor(store->tasks,workspace)!=0||has_ancestor(workspace,store->tasks)!=0)
        return message(out,cap,AH_DENIED,"Probe snapshot must be disjoint from the project");
    uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/UINT64_C(1000000);
    unsigned char random[16];arc4random_buf(random,sizeof random);
    char name[40]="probe-";
    for(size_t i=0;i<sizeof random;i++)snprintf(name+6+2*i,3,"%02x",random[i]);
    if(mkdirat(store->tasks,name,0700))return message(out,cap,AH_FAILED,"Could not create private probe input");
    int snapshot=openat(store->tasks,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    ah_status status=AH_READ_FAILED;const char *reason="Could not copy a stable, bounded syntax input";
    char cwd[PATH_MAX];size_t remaining=4*1024*1024;
    local_job job={.hooks=hooks,.deadline=start+timeout};
    if(snapshot<0||!private_directory(snapshot)||fcntl(snapshot,F_GETPATH,cwd)<0)goto finish;
    if(discovery||!strcmp(argv[0],"/Library/Developer/CommandLineTools/usr/bin/git")||!strcmp(argv[0],"/usr/bin/find")||!strcmp(argv[0],"/usr/bin/du")||!strcmp(argv[0],"/usr/bin/grep")){
        workspace_snapshot_limits limits={.bytes=UINT64_C(1073741824),.entries=100000,.depth=64,.cancelled=local_cancelled,.context=&job};
        reason="Could not retain a bounded private read input snapshot; source was not executed or modified";
        workspace_peers peers={.gate=-1};
        int gate=openat(store->registry,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        if(workspace_peers_load_at(workspace,gate,1,&peers))goto finish;
        int copied=include_name
            ? workspace_snapshot_copy_filtered(workspace,snapshot,peers.descriptors,peers.count,&limits,include_name)
            : workspace_snapshot_copy(workspace,snapshot,peers.descriptors,peers.count,&limits);
        workspace_peers_free(&peers);
        if(copied)goto finish;
    }
    if(input){
        if(!strncmp(input,"./",2))input+=2;
        if(!probe_copy_input(workspace,snapshot,input,1,&remaining))goto finish;
        char package[PATH_MAX];
        if(strcmp(input,"package.json")&&!probe_copy_input(workspace,snapshot,"package.json",0,&remaining))goto finish;
        const char *slash=input;
        while((slash=strchr(slash,'/'))){
            size_t prefix=(size_t)(++slash-input);
            if(prefix+sizeof "package.json">sizeof package)goto finish;
            memcpy(package,input,prefix);memcpy(package+prefix,"package.json",sizeof "package.json");
            if(strcmp(input,package)&&!probe_copy_input(workspace,snapshot,package,0,&remaining))goto finish;
        }
    }
    /* 先预留元数据，再按实际转义成本计费，避免把普通输出压缩到六分之一。 */
    size_t overhead=6*strlen(cwd)+512;
    if(cap<=overhead){status=AH_BUDGET;reason="No output budget for absolute probe cwd";goto finish;}
    size_t capture=cap-overhead+1;
    job.output=malloc(capture+1);
    if(!job.output){status=AH_FAILED;reason="Could not allocate probe output";goto finish;}
    job.command=(workspace_local_command){bundle.supervisor,bundle.runner,argv,local_remaining(&job),
        capture,local_cancelled,local_output,&job};
    if(!job.command.timeout_ms){status=AH_TIMEOUT;reason="Probe timed out before launch";goto finish;}
    int code=-1;
    if(workspace_local_command_run(&job.command,snapshot,&code)){
        status=errno==ETIMEDOUT||!local_remaining(&job)?AH_TIMEOUT:
            errno==ECANCELED?AH_CANCELLED:AH_READ_FAILED;
        reason="Private probe process did not return a verified result";goto finish;
    }
    size_t shown=0,budget=cap-overhead;
    while(shown<job.output_size){
        unsigned char c=(unsigned char)job.output[shown];
        size_t cost=c<32?6:(c=='"'||c=='\\'||c=='/')?2:1;
        if(cost>budget)break;
        budget-=cost;
        shown++;
    }
    shown=text_prefix(job.output,job.output_size,shown);
    if(!ah_utf8_text(job.output,shown)){reason="Private probe output is not UTF-8";goto finish;}
    struct json_object *receipt=json_object_new_object();
    if(!receipt){status=AH_FAILED;reason="Could not retain private probe result";goto finish;}
    if(!probe_add(receipt,"exit_code",json_object_new_int(code))||
       !probe_add(receipt,"cwd",json_object_new_string(cwd))||
       !probe_add(receipt,"inputSnapshot",json_object_new_boolean(1))||
       !probe_add(receipt,"outputLimitReached",json_object_new_boolean(shown<job.output_size))||
       !probe_add(receipt,"output",json_object_new_string_len(job.output,(int)shown))){
        json_object_put(receipt);status=AH_FAILED;reason="Could not retain probe receipt fields";goto finish;
    }
    const char *encoded=json_object_to_json_string_ext(receipt,JSON_C_TO_STRING_PLAIN);
    status=encoded?message(out,cap,code?AH_EXEC_FAILED:AH_DONE,encoded):AH_FAILED;
    json_object_put(receipt);
finish:
    free(job.output);
    if(snapshot>=0)close(snapshot);
    if(removefileat(store->tasks,name,NULL,REMOVEFILE_RECURSIVE)){
        free(*out);*out=NULL;return message(out,cap,AH_UNKNOWN,"Private probe cleanup failed; retained input needs host inspection");
    }
    return *out?status:message(out,cap,status,reason);
}

ah_status workspace_local_host_probe(const workspace_local_host_store *s,int root,const char *const a[],const char *input,const ah_hooks *h,size_t cap,unsigned timeout,char **out){return local_host_probe(s,root,a,input,h,cap,timeout,out,0,NULL);}
ah_status workspace_local_host_discovery(const workspace_local_host_store *s,int root,const char *const a[],const char *input,const ah_hooks *h,size_t cap,unsigned timeout,char **out){return local_host_probe(s,root,a,input,h,cap,timeout,out,1,NULL);}
ah_status workspace_local_host_project_probe(const workspace_local_host_store *store,int root,
    const char *const argv[],int (*include_name)(const char *),const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
    if(!include_name)return AH_INVALID_ARGUMENTS;
    return local_host_probe(store,root,argv,NULL,hooks,cap,timeout,out,1,include_name);
}
