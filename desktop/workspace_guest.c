#ifdef __APPLE__
#include "workspace_guest.h"
#include "internal.h"
#include "package_store.h"
#include "project_files.h"
#include "authorization_v2.h"
#include "background_jobs.h"
#include "remote_ssh.h"
#include "../dunlin-compact/platform/macos/workspace_guest_host_execute.h"
#include "../dunlin-compact/platform/macos/workspace_local_bundle.h"
#include "dunlin/compact/json.h"
#include "dunlin/content_hash.h"
#include <json-c/json.h>
#include <errno.h>
#include <fcntl.h>
#include <removefile.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct dc_workspace_guest {
    atomic_uint references;
    workspace_guest_host_store store;
};

struct dc_workspace_guest *dc_workspace_guest_retain(struct dc_workspace_guest *guest) {
    if (guest) atomic_fetch_add_explicit(&guest->references, 1, memory_order_relaxed);
    return guest;
}

void dc_workspace_guest_release(struct dc_workspace_guest *guest) {
    if (!guest || atomic_fetch_sub_explicit(&guest->references, 1, memory_order_acq_rel) != 1) return;
    workspace_guest_host_store_close(&guest->store);
    free(guest);
}

int dc_configure_workspace_guest(dc_store *owner, const char *template_directory) {
    if (!owner || owner->workspace_guest || !template_directory || template_directory[0] != '/') return 0;
    struct dc_workspace_guest *guest = malloc(sizeof *guest);
    if (!guest) return 0;
    atomic_init(&guest->references, 1);
    if (!workspace_guest_host_store_open(&guest->store, owner->directory, template_directory, NULL)) {
        free(guest);
        return 0;
    }
    owner->workspace_guest = guest;
    return 1;
}

static int fill_random(void *user, void *bytes, size_t size) {
    (void)user;
    arc4random_buf(bytes, size);
    return 1;
}

int dc_workspace_local_command_available(void) {
    return workspace_local_bundle_available();
}

static int command_status_add(struct json_object *object,const char *key,struct json_object *value){
    if(!value)return 0;
    if(!json_object_object_add(object,key,value))return 1;
    json_object_put(value);return 0;
}

struct json_object *dc_workspace_command_environment_status(dc_store *owner){
    if(!owner)return NULL;
    workspace_local_bundle paths;const char *reason=NULL;
    int local_available=workspace_local_bundle_resolve_with_reason(&paths,&reason);
    int guest_configured=owner->workspace_guest!=NULL;
    struct json_object *root=json_object_new_object(),*local=json_object_new_object(),*guest=json_object_new_object();
    if(!root||!local||!guest)goto failed;
    if(!command_status_add(local,"available",json_object_new_boolean(local_available)))goto failed;
    if(reason){if(!command_status_add(local,"reason",json_object_new_string(reason)))goto failed;}
    else if(json_object_object_add(local,"reason",NULL))goto failed;
    if(!command_status_add(guest,"configured",json_object_new_boolean(guest_configured))||
       !command_status_add(root,"backend",json_object_new_string(guest_configured?"guest":local_available?"local":"unavailable")))goto failed;
    if(json_object_object_add(root,"local",local))goto failed;local=NULL;
    if(json_object_object_add(root,"guest",guest))goto failed;guest=NULL;
    return root;
failed:
    json_object_put(root);json_object_put(local);json_object_put(guest);return NULL;
}

static ah_status local_probe_unavailable(char **out){
    *out=strdup("可通过 设置 → 命令执行环境 启用本机执行器");
    return AH_TOOL_UNAVAILABLE;
}

ah_status dc_workspace_local_probe(void *user,int workspace,const char *const argv[],const char *input,
    const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
    if(!out)return AH_FAILED;
    *out=NULL;
    dc_workspace_guest_route *route=user;
    workspace_local_bundle paths;
    if(!route||!route->local_state||!workspace_local_bundle_resolve(&paths))
        return local_probe_unavailable(out);
    workspace_guest_host_store local;
    if(!workspace_local_host_store_open(&local,route->local_state)){
        *out=strdup("Private probe runner unavailable");return AH_READ_FAILED;
    }
    ah_status status=workspace_local_host_probe(&local,workspace,argv,input,hooks,cap,timeout,out);
    workspace_guest_host_store_close(&local);
    return status;
}
ah_status dc_workspace_local_discovery(void *user,int workspace,const char *const argv[],const char *input,
    const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
    if(!out)return AH_FAILED;
    *out=NULL;
    dc_workspace_guest_route *route=user;
    workspace_local_bundle paths;
    if(!route||!route->local_state||!workspace_local_bundle_resolve(&paths))
        return local_probe_unavailable(out);
    workspace_guest_host_store local;
    if(!workspace_local_host_store_open(&local,route->local_state)){
        *out=strdup("Private probe runner unavailable");return AH_READ_FAILED;
    }
    ah_status status=workspace_local_host_discovery(&local,workspace,argv,input,hooks,cap,timeout,out);
    workspace_guest_host_store_close(&local);
    return status;
}

static ah_status execute(void *user, const ah_tool_service *tools, const char *operation,
    const char *name, struct json_object *args, const ah_hooks *hooks, size_t cap,
    unsigned timeout, char **out) {
    dc_workspace_guest_route *route = user;
    if (strcmp(name, "exec") && strcmp(name, "shell"))
        return tools->call(tools->ctx, name, args, hooks, cap, timeout, out);
    const dc_file_history_run *turn=route->turn;
    if(turn&&route->auto_node_grant&&*route->auto_node_grant>0&&*route->auto_node_grant==turn->grant){
        if(!dc_authorization_host_rule(turn->store,turn->grant,DC_NODE_SNAPSHOT_RULE)||!dc_exact_tool_approval(turn,name,args)){
            *out=strdup("Missing exact Node snapshot authorization");
            return *out?AH_DENIED:AH_FAILED;
        }
        return dc_project_node_snapshot(route->project,name,args,hooks,cap,timeout,out);
    }
    if (!route->guest && route->project && route->local_state) {
        char ssh_error[192];
        int ssh = dc_remote_ssh_request(name, args);
        if (ssh < 0) {
            dc_remote_ssh_request_detail(name, args, ssh_error, sizeof ssh_error);
            char reason[320];
            snprintf(reason,sizeof reason,"SSH request not executed: %s. No local helper fallback.",ssh_error);
            *out = strndup(reason, cap);
            return *out ? AH_DENIED : AH_FAILED;
        }
        if (ssh) {
            workspace_local_bundle authenticated;
            if (!workspace_local_bundle_resolve(&authenticated)) {
                const char *reason = "Local project command helper failed code signature validation. 可通过 设置 → 命令执行环境 启用本机执行器";
                size_t length = strlen(reason);
                if (length > cap) {
                    length = cap;
                    while (length && ((unsigned char)reason[length] & 0xc0) == 0x80) --length;
                }
                *out = strndup(reason, length);
                return *out ? AH_DENIED : AH_FAILED;
            }
        }
        workspace_guest_host_store local;
        if (!workspace_local_host_store_open(&local, route->local_state)) {
            *out = strndup("Could not open private local command storage", cap);
            return *out ? AH_FAILED : AH_UNKNOWN;
        }
        ah_status status = dc_project_tools_approved_process(route->project, operation, name, args,
            hooks, cap, timeout, ssh ? dc_remote_ssh_execute : workspace_local_host_execute,
            ssh ? NULL : &local, out);
        workspace_guest_host_store_close(&local);
        return status;
    }
    return workspace_guest_host_dispatch(&route->guest->store,
        route->project ? dc_project_tools_approved_process : ah_posix_approved_process,
        route->project ? route->project : tools, operation, name, args, hooks, cap, timeout, out);
}

ah_approved_effects_v1 dc_workspace_guest_effects(dc_workspace_guest_route *route) {
    return (ah_approved_effects_v1){route, fill_random, execute};
}

static ah_status run_background(void *user, const ah_tool_service *tools, const char *operation,
    const char *name, struct json_object *args, const ah_hooks *hooks, unsigned timeout,
    const ah_process_output_v1 *sink, char **out) {
    struct dc_workspace_guest *guest = user;
    return workspace_guest_host_dispatch_output(&guest->store, ah_posix_approved_process,
        tools, operation, name, args, hooks, 512 * 1024, timeout, sink, out);
}

static void release_background(void *user) {
    dc_workspace_guest_release(user);
}

dl_workspace_job_runner dc_workspace_guest_job_runner(struct dc_workspace_guest *guest) {
    return (dl_workspace_job_runner){
        dc_workspace_guest_retain(guest), run_background, release_background
    };
}

static int trial_digest(const char *value) {
    return value && strlen(value) == 64 && strspn(value, "0123456789abcdef") == 64;
}

static int trial_field_matches(struct json_object *receipt, const char *name, const char *expected) {
    struct json_object *value;
    return json_object_object_get_ex(receipt, name, &value) &&
        json_object_is_type(value, json_type_string) &&
        (size_t)json_object_get_string_len(value) == strlen(expected) &&
        !memcmp(json_object_get_string(value), expected, strlen(expected));
}

static int trial_request_matches(int snapshot, const char *target, const char *expected_digest) {
    const size_t limit = 128 * 1024;
    int fd = openat(snapshot, "request.json", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat info;
    char *bytes = NULL;
    int matches = 0;
    if (!fstat(fd, &info) && S_ISREG(info.st_mode) && info.st_uid == geteuid() &&
        info.st_nlink == 1 && (info.st_mode & 07777) == 0600 &&
        info.st_size > 0 && (uintmax_t)info.st_size <= limit)
        bytes = malloc((size_t)info.st_size + 1);
    if (bytes) {
        size_t size = (size_t)info.st_size, used = 0;
        while (used <= size) {
            ssize_t got = read(fd, bytes + used, size + 1 - used);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) {
                matches = got == 0 && used == size;
                break;
            }
            used += (size_t)got;
        }
        if (matches) {
            char digest[65];
            dc_sha256(bytes, used, digest);
            struct json_object *request = dunlin_json_parse(bytes, used);
            matches = !strcmp(digest, expected_digest) && json_object_is_type(request, json_type_object) &&
                trial_field_matches(request, "id", target);
            json_object_put(request);
        }
    }
    free(bytes);
    close(fd);
    return matches;
}

static const char *run_python_trial(struct dc_workspace_guest *guest, int snapshot,
    const char *operation, const char *target, const char *request_sha256,
    const char *python_version, const char *runtime_digest, const ah_hooks *hooks, int *retain_snapshot) {
    if (!trial_request_matches(snapshot, target, request_sha256))
        return "extension_recovery_trial_input_changed";
    const char *const command[] = {
        DC_MANAGED_PYTHON_EXECUTABLE, "-I", "-S", "-B",
        "/usr/local/libexec/dunlin-python-recovery-trial.py",
        "/Volumes/DunlinWorkspace/request.json", NULL
    };
    workspace_guest_host_output output;
    ah_status status = workspace_guest_host_execute_readonly(&guest->store, snapshot, operation,
        command, hooks, 4096, 60000, &output);
    *retain_snapshot = status == AH_UNKNOWN;
    const char *error = "extension_recovery_trial_unavailable";
    if (status == AH_CANCELLED || (hooks->cancelled && hooks->cancelled(hooks->user)))
        error = "cancelled";
    else if (status == AH_DONE) {
        error = "extension_recovery_trial_failed";
        if (!output.command.signalled && !output.command.code && !output.truncated &&
            output.out && output.out_size && !output.err_size) {
            struct json_object *receipt = dunlin_json_parse(output.out, output.out_size), *version;
            if (json_object_is_type(receipt, json_type_object) &&
                json_object_object_length(receipt) == 7 &&
                json_object_object_get_ex(receipt, "version", &version) &&
                json_object_is_type(version, json_type_int) && json_object_get_int64(version) == 1 &&
                trial_field_matches(receipt, "target", target) &&
                trial_field_matches(receipt, "requestSHA256", request_sha256) &&
                trial_field_matches(receipt, "python", python_version) &&
                trial_field_matches(receipt, "runtimeDigest", runtime_digest) &&
                trial_field_matches(receipt, "arch", "arm64") &&
                trial_field_matches(receipt, "state", "inactive")) error = NULL;
            json_object_put(receipt);
        }
    }
    workspace_guest_host_output_dispose(&output);
    return error;
}

static int snapshot_entry(struct json_object *files, const char *entry) {
    if (!json_object_is_type(files, json_type_array)) return 0;
    for (size_t i = 0; i < json_object_array_length(files); ++i)
        if (trial_field_matches(json_object_array_get_idx(files, i), "path", entry)) return 1;
    return 0;
}

static int stage_request(int snapshot, const char *target, const char *entry,
    struct json_object *configuration, const char *runtime_digest, char digest[65]) {
    struct json_object *request = json_object_new_object();
    struct json_object *id = json_object_new_string(target);
    struct json_object *filename = json_object_new_string(entry);
    struct json_object *runtime = json_object_new_string(runtime_digest);
    if (!request || !id || !filename || !runtime) {
        json_object_put(request);
        json_object_put(id);
        json_object_put(filename);
        json_object_put(runtime);
        return 0;
    }
    json_object_object_add(request, "id", id);
    json_object_object_add(request, "entry", filename);
    json_object_object_add(request, "config", json_object_get(configuration));
    json_object_object_add(request, "runtimeDigest", runtime);
    const char *bytes = json_object_to_json_string_ext(request, JSON_C_TO_STRING_PLAIN);
    size_t length = bytes ? strlen(bytes) : 0;
    int file = length && length <= 128 * 1024 ? openat(snapshot, "request.json",
        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600) : -1;
    int ok = 0;
    if (file >= 0) {
        size_t used = 0;
        while (used < length) {
            ssize_t count = write(file, bytes + used, length - used);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) break;
            used += (size_t)count;
        }
        ok = used == length && !fsync(file);
        if (close(file)) ok = 0;
        if (ok) dc_sha256(bytes, length, digest);
    }
    json_object_put(request);
    return ok;
}

const char *dc_workspace_guest_python_trial(dc_store *owner, const char *directory,
    struct json_object *files, const char *target, const char *entry,
    struct json_object *configuration, const char *python_version, const char *runtime_digest,
    const ah_hooks *hooks) {
    if (!owner || !owner->directory || !owner->workspace_guest ||
        !python_version || !*python_version || strlen(python_version) > 32 ||
        !trial_digest(runtime_digest) || !hooks)
        return "trusted_python_recovery_environment_unavailable";
    if (!directory || !trial_digest(target) || !entry || !*entry || strlen(entry) > 512 ||
        !snapshot_entry(files, entry) || !json_object_is_type(configuration, json_type_object))
        return "extension_recovery_trial_input_changed";
    if (hooks->cancelled && hooks->cancelled(hooks->user)) return "cancelled";
    int parent = open(owner->directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (parent < 0) return "extension_recovery_trial_unavailable";
    struct stat info;
    unsigned char random[32];
    char operation[65], name[96], digest[65];
    arc4random_buf(random, sizeof random);
    dc_sha256(random, sizeof random, operation);
    snprintf(name, sizeof name, "python-trial-%s", operation);
    if (fstat(parent, &info) || info.st_uid != geteuid() || (info.st_mode & 07777) != 0700 ||
        mkdirat(parent, name, 0700)) {
        close(parent);
        return "extension_recovery_trial_unavailable";
    }
    int snapshot = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int package = snapshot >= 0 && !mkdirat(snapshot, "package", 0700) ?
        openat(snapshot, "package", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    const char *error = "extension_recovery_trial_input_changed";
    int retained = 0;
    if (package >= 0 && dc_package_copy_verified(directory, files, package) &&
        stage_request(snapshot, target, entry, configuration, runtime_digest, digest))
        error = run_python_trial(owner->workspace_guest, snapshot, operation, target, digest,
            python_version, runtime_digest, hooks, &retained);
    if (package >= 0) close(package);
    if (snapshot >= 0) close(snapshot);
    if (!retained && removefileat(parent, name, NULL, REMOVEFILE_RECURSIVE))
        error = "extension_recovery_trial_cleanup_failed";
    close(parent);
    return error;
}
#else
typedef int dc_workspace_guest_macos_only;
#endif
