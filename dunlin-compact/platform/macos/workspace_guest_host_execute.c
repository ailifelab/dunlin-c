#include "workspace_guest_host_execute.h"
#include "workspace_guest_log.h"
#include "workspace_guest_host_launch.h"
#include "workspace_guest_operation.h"
#include "workspace_guest_publication.h"
#include "workspace_guest_xcode.h"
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

static int has_ancestor(int fd, int ancestor);

static int separate_from_workspace(int state, int template_dir, const char *workspace_path) {
    int workspace = open(workspace_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (workspace < 0) return 0;
    int separate = has_ancestor(state, workspace) == 0 && has_ancestor(workspace, state) == 0 &&
        (template_dir < 0 || (has_ancestor(template_dir, workspace) == 0 &&
                              has_ancestor(workspace, template_dir) == 0));
    close(workspace);
    return separate;
}

void workspace_guest_host_store_close(workspace_guest_host_store *store) {
    const int descriptors[] = {store->tasks, store->template_dir, store->journal, store->registry};
    for (size_t i = 0; i < sizeof descriptors / sizeof descriptors[0]; i++)
        if (descriptors[i] >= 0) close(descriptors[i]);
    *store = (workspace_guest_host_store){.tasks = -1, .template_dir = -1, .journal = -1, .registry = -1};
}

static int open_store(workspace_guest_host_store *store, const char *state,
    const char *template_path, const char *workspace_path) {
    *store = (workspace_guest_host_store){.tasks = -1, .template_dir = -1, .journal = -1,
        .registry = -1, .cpus = 2, .memory = UINT64_C(4) << 30};
    if (!state || state[0] != '/' || (template_path && template_path[0] != '/')) return 0;
    struct stat template, data;
    if (template_path) {
        struct stat marker;
        store->template_dir = open(template_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (store->template_dir < 0 || !private_directory(store->template_dir) ||
            fstat(store->template_dir, &template) ||
            fstatat(store->template_dir, "installed", &marker, AT_SYMLINK_NOFOLLOW) ||
            !S_ISREG(marker.st_mode) || marker.st_uid != geteuid() || marker.st_nlink != 1 ||
            !(marker.st_mode & 0400) || (marker.st_mode & 07133) ||
            marker.st_size <= 0 || marker.st_size > 256) goto fail;
    }
    int base = open(state, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int root = base >= 0 && private_directory(base) && !fstat(base, &data) &&
        (!template_path || data.st_dev == template.st_dev) &&
        (!workspace_path || separate_from_workspace(base, store->template_dir, workspace_path))
        ? store_directory(base, "workspace-guest") : -1;
    if (base >= 0) close(base);
    if (root < 0) goto fail;
    store->tasks = store_directory(root, "tasks");
    store->journal = store_directory(root, "journal");
    close(root);
    store->registry = workspace_registry_dir();
    if (store->tasks >= 0 && store->journal >= 0 && store->registry >= 0) return 1;
fail:
    workspace_guest_host_store_close(store);
    return 0;
}

int workspace_guest_host_store_open(workspace_guest_host_store *store, const char *state,
    const char *template_path, const char *workspace_path) {
    return open_store(store, template_path ? state : NULL, template_path, workspace_path);
}

int workspace_local_host_store_open(workspace_guest_host_store *store, const char *state) {
    return open_store(store, state, NULL, NULL);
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

static int prepare_attempt(const workspace_guest_host_store *store, int workspace,
    const char *operation, const ah_hooks *hooks, ah_status *status, const char **reason) {
    if (hooks->cancelled && hooks->cancelled(hooks->user)) {
        *status = AH_CANCELLED;
        *reason = "cancelled before guest preparation";
        return -1;
    }
    workspace_guest_start_receipt existing;
    *status = AH_UNKNOWN;
    *reason = "guest operation journal could not be verified";
    if (workspace_guest_operation_inspect(store->journal, operation, &existing)) return -1;
    *reason = "guest operation already reserved";
    if (existing.state != WORKSPACE_GUEST_START_MISSING) return -1;
    const int external[] = {workspace, store->template_dir, store->journal, store->registry};
    *status = AH_DENIED;
    *reason = "guest task storage must be private";
    if (!private_directory(store->tasks)) return -1;
    *reason = "guest task storage overlaps a protected directory";
    for (size_t i = 0; i < sizeof external / sizeof external[0]; ++i)
        if (external[i] >= 0 && (has_ancestor(store->tasks, external[i]) || has_ancestor(external[i], store->tasks)))
            return -1;
    if (mkdirat(store->tasks, operation, 0700)) {
        *status = errno == EEXIST ? AH_UNKNOWN : AH_FAILED;
        *reason = errno == EEXIST ? "guest operation already reserved" : "could not reserve guest operation";
        return -1;
    }
    int attempt = openat(store->tasks, operation, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (attempt < 0 || fsync(store->tasks)) {
        if (attempt >= 0) close(attempt);
        *status = AH_FAILED;
        *reason = "could not sync guest operation reservation";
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

static ah_status launch_attempt(int attempt, const workspace_guest_host_store *store, int workspace,
    workspace_guest_host_job request, const char *operation, const char *const argv[],
    const ah_hooks *hooks, size_t cap, unsigned timeout_ms, uint64_t start,
    workspace_guest_host_output *result) {
    int stage = child_directory(attempt, "host");
    if (stage < 0) return AH_FAILED;
    int job = child_directory(attempt, "job");
    ah_status status = AH_FAILED;
    if (job >= 0) {
        request.staging_parent = stage;
        request.job = job;
        request.workspace = workspace;
        request.template_dir = store->template_dir;
        request.registry = store->registry;
        request.journal = store->journal;
        request.cpus = store->cpus;
        request.memory = store->memory;
        uint64_t used = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start) / UINT64_C(1000000);
        status = used >= timeout_ms ? AH_TIMEOUT : workspace_guest_host_launch(
            &request, operation, argv, hooks, timeout_ms - (unsigned)used, cap, result);
        close(job);
    }
    close(stage);
    return status;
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

static ah_status project(const workspace_guest_host_output *result, int include_status,const char *cwd,
    const ah_hooks *hooks, size_t cap, char **out) {
    static const char truncated[] = "\n[output truncated]\n";
    static const char omitted[] = "[non-UTF-8 output omitted]\n";
    int failed = result->command.code != 0 || result->command.signalled;
    char label[6*PATH_MAX+96];
    size_t header = (size_t)snprintf(label, sizeof label,
        result->command.signalled ? "signal=%u\n" : "exit_code=%u\n", result->command.code);
    if(cwd){
        struct json_object *path=json_object_new_string(cwd);
        if(!path)return AH_UNKNOWN;
        const char *encoded=json_object_to_json_string_ext(path,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE);
        if(!encoded){json_object_put(path);return AH_UNKNOWN;}
        header+=(size_t)snprintf(label+header,sizeof label-header,"cwd=%s\n",
            encoded);
        json_object_put(path);
    }
    size_t prefix = include_status || failed || cwd ? header : 0;
    if (prefix > cap) return message(out, cap, AH_UNKNOWN, "command exit status exceeds output limit");
    const char *first = result->out ? result->out : "";
    const char *second = result->err ? result->err : "";
    size_t a = result->out_size, b = result->err_size;
    int stdout_cut = result->truncated && a == cap;
    if (!stream_text(first, &a, stdout_cut) ||
        !stream_text(second, &b, result->truncated && !stdout_cut)) {
        first = omitted; second = ""; a = sizeof omitted - 1; b = 0;
    }
    size_t room = cap - prefix;
    int cut = result->truncated || a + b > room;
    size_t marker = cut && room >= sizeof truncated - 1 ? sizeof truncated - 1 : 0;
    room -= marker;
    size_t available = a;
    a = text_prefix(first, available, room);
    b = a == available ? text_prefix(second, b, room - a) : 0;
    size_t body = a + b + marker;
    char *text = malloc(header + body + 1);
    if (!text) return AH_UNKNOWN;
    memcpy(text, label, header);
    memcpy(text + header, first, a);
    memcpy(text + header + a, second, b);
    memcpy(text + header + a + b, truncated, marker);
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
    if(required>job->receipt_cap){errno=EOVERFLOW;return -1;}
    return workspace_local_command_run(&job->command, stage, code);
}

ah_status workspace_local_host_execute(void *context, int workspace, const char *operation,
    const char *const argv[], int include_status, const ah_hooks *hooks, size_t cap,
    unsigned timeout, char **out) {
    const workspace_guest_host_store *store = context;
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
        job.command = (workspace_local_command){
            bundle.supervisor, bundle.runner, argv, timeout, cap + 1, local_cancelled, local_output, &job};
        workspace_local_worktree pending = {workspace, job_fd, store->journal, gate, path, operation, timeout};
        workspace_snapshot_limits limits = {
            .bytes = UINT64_C(1073741824), .entries = 100000, .depth = 64,
            .cancelled = local_cancelled, .context = &job};
        workspace_local_worktree_result result;
        int rc = workspace_run_local_worktree(&pending, &limits, run_local, &job, &result);
        int error = errno;
        gate = -1;
        if (!rc) {
            workspace_guest_host_output output = {.command = {.code = (unsigned)result.exit_code},
                .out = job.output, .out_size = job.output_size > cap ? cap : job.output_size,
                .truncated = job.output_size > cap};
            status = project(&output, include_status,job.cwd, hooks, cap, out);
            reason = "Local command output could not be collected";
        } else if (result.publication.applied || result.publication.uncertain) {
            status = AH_UNKNOWN;
            reason = "Local project changes may have been partly applied; check the existing operation before retrying";
        } else if (error == ECANCELED || error == ETIMEDOUT) {
            status = error == ETIMEDOUT || !local_remaining(&job) ? AH_TIMEOUT : AH_CANCELLED;
            reason = status == AH_TIMEOUT ? "Local project command timed out" : "Local project command cancelled";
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

ah_status workspace_guest_host_execute_job_output(const workspace_guest_host_store *store, int workspace,
    const char *operation, const char *const argv[], int include_status, int xcode,
    const char *publish, const char *product, const char *log, int merge_log,
    const ah_hooks *hooks, size_t cap, unsigned timeout_ms, const ah_process_output_v1 *sink, char **out) {
    if (!out) return AH_INVALID_ARGUMENTS;
    *out = NULL;
    uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (!store || !valid_operation(operation) || !argv || !argv[0] || argv[0][0] != '/' || !hooks ||
        !timeout_ms || !cap || cap > 16 * 1024 * 1024 || !store->cpus || !store->memory ||
        (publish && (!xcode || !*publish)) || (product && !publish) || (log && !xcode) ||
        (merge_log && !log) || (sink && !sink->output))
        return message(out, cap, AH_INVALID_ARGUMENTS, "invalid approved guest command");
    if (xcode) {
        char path[PATH_MAX];
        if (fcntl(workspace, F_GETPATH, path) < 0 ||
            !workspace_guest_xcode_publication(argv, path, publish, product))
            return message(out, cap, AH_DENIED, "invalid approved Xcode command or output scope");
    }
    if (log) {
        log = workspace_guest_log_name(log);
        if (!log || (publish && !strcasecmp(log, publish)))
            return message(out, cap, AH_DENIED, "Xcode log must name a separate workspace-root .log file");
    }
    const char *reason = NULL;
    ah_status status = AH_FAILED;
    int attempt = prepare_attempt(store, workspace, operation, hooks, &status, &reason);
    if (attempt < 0) return message(out, cap, status, reason);
    workspace_guest_host_output result = {0};
    workspace_guest_host_job request = {.xcode = xcode, .publish = publish, .product = product,
        .log = log, .merge_log = merge_log, .sink = sink};
    status = launch_attempt(attempt, store, workspace, request, operation, argv,
        hooks, cap, timeout_ms, start, &result);
    if (status == AH_DONE) status = project(&result, sink || include_status,NULL, hooks, cap, out);
    workspace_guest_host_output_dispose(&result);
    if (status != AH_UNKNOWN && !cleanup_attempt(attempt) && hooks->event) {
        static const char detail[] = "guest scratch retained after cleanup failure";
        hooks->event(hooks->user, "exec.cleanup", detail, sizeof detail - 1);
    }
    close(attempt);
    if (*out) return status;
    return message(out, cap, status,
        status == AH_UNKNOWN ? "guest command outcome could not be collected"
        : status == AH_TIMEOUT ? "guest command timed out before startup"
        : status == AH_CANCELLED ? "cancelled before guest startup"
        : "could not prepare or launch guest command");
}

ah_status workspace_guest_host_execute_readonly(const workspace_guest_host_store *store, int snapshot,
    const char *operation, const char *const argv[], const ah_hooks *hooks, size_t cap,
    unsigned timeout_ms, workspace_guest_host_output *result) {
    if (!result) return AH_INVALID_ARGUMENTS;
    *result = (workspace_guest_host_output){0};
    if (!store || !valid_operation(operation) || !argv || !argv[0] || argv[0][0] != '/' ||
        !hooks || !cap || cap > 16 * 1024 * 1024 || !timeout_ms || !store->cpus || !store->memory)
        return AH_INVALID_ARGUMENTS;
    if (!private_directory(snapshot)) return AH_DENIED;
    const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const char *reason = NULL;
    ah_status status = AH_FAILED;
    int attempt = prepare_attempt(store, snapshot, operation, hooks, &status, &reason);
    if (attempt < 0) return status;
    status = launch_attempt(attempt, store, snapshot, (workspace_guest_host_job){.read_only = 1},
        operation, argv, hooks, cap, timeout_ms, start, result);
    if (status != AH_UNKNOWN && !cleanup_attempt(attempt)) {
        workspace_guest_host_output_dispose(result);
        status = AH_UNKNOWN;
    }
    close(attempt);
    return status;
}

ah_status workspace_guest_host_execute_job(const workspace_guest_host_store *store, int workspace,
    const char *operation, const char *const argv[], int include_status, int xcode,
    const char *publish, const char *product, const char *log, int merge_log,
    const ah_hooks *hooks, size_t cap, unsigned timeout_ms, char **out) {
    return workspace_guest_host_execute_job_output(store, workspace, operation, argv, include_status,
        xcode, publish, product, log, merge_log, hooks, cap, timeout_ms, NULL, out);
}

ah_status workspace_guest_host_execute(void *store, int workspace, const char *operation,
    const char *const argv[], int include_status, const ah_hooks *hooks, size_t cap,
    unsigned timeout_ms, char **out) {
    return workspace_guest_host_execute_job(store, workspace, operation, argv, include_status, 0,
        NULL, NULL, NULL, 0, hooks, cap, timeout_ms, out);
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

static ah_status local_host_probe(const workspace_guest_host_store *store,int workspace,
    const char *const argv[],const char *input,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out,int discovery){
    if(!out)return AH_INVALID_ARGUMENTS;
    *out=NULL;
    if(!store||!argv||!argv[0]||argv[0][0]!='/'||!hooks||!hooks->now_ms||!timeout||
       !cap||cap>16*1024*1024||!private_directory(store->tasks))return AH_INVALID_ARGUMENTS;
    if(hooks->cancelled&&hooks->cancelled(hooks->user))return AH_CANCELLED;
    workspace_local_bundle bundle;
    if(!workspace_local_bundle_resolve(&bundle))return message(out,cap,AH_TOOL_UNAVAILABLE,
        "Authenticated private probe helper unavailable. 可通过 设置 → 命令执行环境 启用本机执行器");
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
        int copied=workspace_snapshot_copy(workspace,snapshot,peers.descriptors,peers.count,&limits);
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
    /* Reserve worst-case JSON escaping before starting a process. */
    size_t overhead=6*strlen(cwd)+512;
    if(cap<=overhead){status=AH_BUDGET;reason="No output budget for absolute probe cwd";goto finish;}
    size_t capture=(cap-overhead)/6;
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
    if(!ah_utf8_text(job.output,job.output_size)){reason="Private probe output is not UTF-8";goto finish;}
    struct json_object *receipt=json_object_new_object();
    if(!receipt){status=AH_FAILED;reason="Could not retain private probe result";goto finish;}
    if(!probe_add(receipt,"exit_code",json_object_new_int(code))||
       !probe_add(receipt,"cwd",json_object_new_string(cwd))||
       !probe_add(receipt,"inputSnapshot",json_object_new_boolean(1))||
       !probe_add(receipt,"outputLimitReached",json_object_new_boolean(job.output_size==capture))||
       !probe_add(receipt,"output",json_object_new_string_len(job.output,(int)job.output_size))){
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

ah_status workspace_local_host_probe(const workspace_guest_host_store *s,int root,const char *const a[],const char *input,const ah_hooks *h,size_t cap,unsigned timeout,char **out){return local_host_probe(s,root,a,input,h,cap,timeout,out,0);}
ah_status workspace_local_host_discovery(const workspace_guest_host_store *s,int root,const char *const a[],const char *input,const ah_hooks *h,size_t cap,unsigned timeout,char **out){return local_host_probe(s,root,a,input,h,cap,timeout,out,1);}
