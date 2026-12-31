#if defined(__APPLE__)
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "worker_guest_macos.h"
#include "worker_guest_package.h"
#include "../dunlin-compact/platform/macos/worker_guest_bundle.h"
#include "../dunlin-compact/platform/macos/worker_guest_helper.h"
#include "dunlin/compact/json.h"
#include "dunlin/workflow_worker.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char guest_lease[] = "dunlin-worker-guest-v1.lease";
static const char *const guest_assets[] = {
    DUNLIN_WORKER_HELPER_NAME, DUNLIN_WORKER_KERNEL_NAME, DUNLIN_WORKER_RAMDISK_NAME
};

static int private_directory_fd(int fd, struct stat *info)
{
    return !fstat(fd, info) && S_ISDIR(info->st_mode) &&
        info->st_uid == geteuid() && (info->st_mode & 0777) == 0700;
}

static int private_regular(const struct stat *info)
{
    return S_ISREG(info->st_mode) && info->st_uid == geteuid() &&
        !(info->st_mode & 077) && info->st_nlink == 1;
}

static int same_file(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int guest_asset_name(const char *name)
{
    for (size_t i = 0; i < sizeof guest_assets / sizeof guest_assets[0]; ++i)
        if (!strcmp(name, guest_assets[i])) return 1;
    return 0;
}

static int known_guest_contents(DIR *entries)
{
    int task = dirfd(entries);
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(entries);
        if (!entry) return errno == 0;
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") || !strcmp(name, guest_lease)) continue;
        struct stat info;
        if (!guest_asset_name(name) || fstatat(task, name, &info, AT_SYMLINK_NOFOLLOW) ||
            !private_regular(&info)) return 0;
    }
}

static void reclaim_guest(int root, const char *name)
{
    int task = openat(root, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (task < 0) return;
    DIR *entries = fdopendir(task);
    if (!entries) { close(task); return; }
    struct stat owned, current, marker, lease_info;
    int lease = -1;
    if (!private_directory_fd(task, &owned) ||
        fstatat(task, guest_lease, &marker, AT_SYMLINK_NOFOLLOW) ||
        !private_regular(&marker) || (marker.st_mode & 0777) != 0600 || marker.st_size != 0)
        goto done;
    lease = openat(task, guest_lease, O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (lease < 0 || fstat(lease, &lease_info) || !same_file(&marker, &lease_info) ||
        flock(lease, LOCK_EX | LOCK_NB) || !known_guest_contents(entries) ||
        fstatat(root, name, &current, AT_SYMLINK_NOFOLLOW) || !same_file(&owned, &current))
        goto done;
    for (size_t i = 0; i < sizeof guest_assets / sizeof guest_assets[0]; ++i)
        if (unlinkat(task, guest_assets[i], 0) && errno != ENOENT) goto done;
    if (!unlinkat(task, guest_lease, 0)) (void)unlinkat(root, name, AT_REMOVEDIR);
done:
    if (lease >= 0) close(lease);
    closedir(entries);
}

void dc_worker_guest_reclaim_macos(const char *task_root)
{
    int root = open(task_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root < 0) return;
    struct stat info;
    DIR *entries = private_directory_fd(root, &info) ? fdopendir(root) : NULL;
    if (!entries) { close(root); return; }
    static const char suffix[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    struct dirent *entry;
    while ((entry = readdir(entries))) {
        const char *name = entry->d_name;
        if (!strncmp(name, "guest.", 6) && strlen(name + 6) == 8 && strspn(name + 6, suffix) == 8)
            reclaim_guest(root, name);
    }
    closedir(entries);
}

static int sandbox_handshake(dc_worker *worker)
{
    char *raw = dc_worker_capabilities(worker);
    struct json_object *hello = raw ? dunlin_json_parse(raw, strlen(raw)) : NULL;
    struct json_object *runtime, *kind, *permission, *channel;
    int valid = hello && json_object_object_get_ex(hello, "runtime", &runtime) &&
        json_object_object_get_ex(runtime, "kind", &kind) &&
        json_object_is_type(kind, json_type_string) &&
        json_object_get_string_len(kind) == 6 && !strcmp(json_object_get_string(kind), "python") &&
        json_object_object_get_ex(runtime, "permissionModel", &permission) &&
        json_object_is_type(permission, json_type_string) &&
        json_object_get_string_len(permission) == 9 && !strcmp(json_object_get_string(permission), "sandboxed") &&
        json_object_object_get_ex(runtime, "resourceChannel", &channel) &&
        json_object_is_type(channel, json_type_int) && json_object_get_int64(channel) == 1;
    json_object_put(hello);
    free(raw);
    return valid;
}

int dc_worker_guest_close_macos(dc_worker *worker, const char *task_path)
{
    dc_worker_close(worker);
    if (!task_path[0]) return 1;
    int directory = open(task_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directory < 0) return errno == ENOENT;
    for (size_t i = 0; i < sizeof guest_assets / sizeof guest_assets[0]; ++i)
        (void)unlinkat(directory, guest_assets[i], 0);
    (void)unlinkat(directory, guest_lease, 0);
    close(directory);
    return !rmdir(task_path) || errno == ENOENT;
}

/* After mkdtemp, the caller owns cleanup even when startup is refused. */
static dc_worker *start_package_guest(const char *task_root, const char *package,
    struct json_object *files, char task_path[PATH_MAX], unsigned lifetime, dunlin_guest_worker_role role,
    char assets_sha256[65], const dc_hooks *hooks)
{
    task_path[0] = 0;
    if (hooks && hooks->cancelled && hooks->cancelled(hooks->user)) return NULL;
    char work[PATH_MAX];
    int length = snprintf(work, sizeof work, "%s/guest.XXXXXXXX", task_root);
    if (length < 0 || length >= (int)sizeof work || !mkdtemp(work)) return NULL;
    memcpy(task_path, work, (size_t)length + 1);
    int task = open(work, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int lease = task < 0 ? -1 : openat(task, guest_lease,
        O_CREAT | O_EXCL | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    dunlin_worker_guest_files boot;
    dc_worker *worker = NULL;
    if (lease >= 0 && !fchmod(lease, 0600) && !flock(lease, LOCK_EX | LOCK_NB) &&
        !dunlin_worker_guest_stage_from_self(task, &boot)) {
        int image = openat(task, DUNLIN_WORKER_RAMDISK_NAME, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (image >= 0) {
            int ready = dc_worker_guest_append_package(image, package, files, hooks);
            if (!close(image) && ready) {
                /* Apply the startup/RPC deadline and bound unattended lifetimes. */
                if (role == DUNLIN_GUEST_WORKER_PYTHON)
                    worker = dunlin_guest_worker_open_helper_leased(boot.helper, boot.kernel, boot.ramdisk,
                        10000, lifetime, lease, hooks, NULL);
                else
                    worker = dunlin_guest_worker_open_helper_leased_role(boot.helper, boot.kernel,
                        boot.ramdisk, role, 20000, lifetime, lease, hooks, NULL, boot.helper_cdhash);
                if (worker && assets_sha256) memcpy(assets_sha256, boot.assets_sha256, 65);
            }
        }
    }
    if (lease >= 0) close(lease);
    if (task >= 0) close(task);
    return worker;
}

dc_worker *dc_worker_guest_open_macos(const char *task_root, const char *package,
    struct json_object *files, char task_path[PATH_MAX], char assets_sha256[65], const dc_hooks *hooks)
{
    dc_worker *worker = start_package_guest(task_root, package, files, task_path,
        24U * 60 * 60 * 1000, DUNLIN_GUEST_WORKER_PYTHON, assets_sha256, hooks);
    if (!worker || !sandbox_handshake(worker)) {
        dc_worker_guest_close_macos(worker, task_path);
        task_path[0] = 0;
        return NULL;
    }
    return worker;
}

static struct json_object *guest_field(struct json_object *value, const char *key)
{
    struct json_object *result = NULL;
    if (value) json_object_object_get_ex(value, key, &result);
    return result;
}

static int guest_text(struct json_object *value, const char *expected)
{
    return expected && json_object_is_type(value, json_type_string) &&
        (size_t)json_object_get_string_len(value) == strlen(expected) &&
        !strcmp(json_object_get_string(value), expected);
}

static struct json_object *guest_runtime(dc_worker *worker)
{
    char *raw = dc_worker_capabilities(worker);
    struct json_object *hello = raw ? dunlin_json_parse(raw, strlen(raw)) : NULL;
    struct json_object *runtime = json_object_get(guest_field(hello, "runtime"));
    json_object_put(hello);
    free(raw);
    return runtime;
}

static int recovery_worker_matches(dc_worker *trial, dc_worker *active_host)
{
    struct json_object *actual = guest_runtime(trial), *expected = guest_runtime(active_host);
    /* A rehearsal must load the same pinned engine and compiler generation. */
    const char *const keys[] = {"dsh", "commit", "cordis"};
    int valid = guest_text(guest_field(actual, "kind"), "node-dsh") &&
        guest_text(guest_field(expected, "kind"), "node-dsh") &&
        guest_text(guest_field(actual, "node"), "26.13.0") &&
        guest_text(guest_field(expected, "node"), "26.13.0");
    for (size_t i = 0; valid && i < sizeof keys / sizeof *keys; ++i) {
        struct json_object *field = guest_field(expected, keys[i]);
        valid = json_object_is_type(field, json_type_string) &&
            guest_text(guest_field(actual, keys[i]), json_object_get_string(field));
    }
    json_object_put(actual);
    json_object_put(expected);
    return valid;
}

static int recovery_worker_state(dc_worker *worker, const char *method,
    struct json_object *args, const char *state, const char *identity, const dc_hooks *hooks)
{
    /* No grant-bearing callback or reverse native service is installed. */
    char *raw = dc_worker_call(worker, method,
        json_object_to_json_string_ext(args, JSON_C_TO_STRING_PLAIN), hooks);
    struct json_object *result = raw ? dunlin_json_parse(raw, strlen(raw)) : NULL;
    struct json_object *data = guest_field(result, "data");
    int confirmed = json_object_get_boolean(guest_field(result, "ok")) &&
        guest_text(guest_field(data, "state"), state) &&
        (!identity || guest_text(guest_field(data, "id"), identity));
    free(raw);
    json_object_put(result);
    return confirmed;
}

static const char *run_recovery_trial(const char *task_root, const char *package,
    struct json_object *files, const char *identity, const char *entry, struct json_object *config,
    dunlin_guest_worker_role role, dc_worker *active_host, char assets_sha256[65], const dc_hooks *hooks)
{
    char task_path[PATH_MAX];
    dc_worker *worker = start_package_guest(task_root, package, files, task_path, 60000,
        role, assets_sha256, hooks);
    int python = role == DUNLIN_GUEST_WORKER_PYTHON;
    const char *error = python ? "worker_os_sandbox_unavailable" : "extension_recovery_trial_unavailable";
    if (worker && (python ? sandbox_handshake(worker) : recovery_worker_matches(worker, active_host))) {
        struct json_object *activate = json_object_new_object(), *deactivate = json_object_new_object();
        if (activate && deactivate) {
            json_object_object_add(activate, "id", json_object_new_string(identity));
            json_object_object_add(activate, "root", json_object_new_string(DC_WORKER_GUEST_ROOT));
            json_object_object_add(activate, "entry", json_object_new_string(entry));
            json_object_object_add(activate, "config", json_object_get(config));
            json_object_object_add(deactivate, "id", json_object_new_string(identity));
            error = "extension_recovery_trial_failed";
            if (recovery_worker_state(worker, "plugins.activate", activate, "active", identity, hooks) &&
                recovery_worker_state(worker, "plugins.deactivate", deactivate, "inactive", NULL, hooks))
                error = NULL;
        }
        json_object_put(activate);
        json_object_put(deactivate);
    }
    if (!dc_worker_guest_close_macos(worker, task_path)) return "extension_recovery_trial_cleanup_failed";
    if (hooks && hooks->cancelled && hooks->cancelled(hooks->user)) return "cancelled";
    return error;
}

const char *dc_worker_guest_trial_macos(const char *task_root, const char *package,
    struct json_object *files, const char *identity, const char *entry, struct json_object *config,
    char assets_sha256[65], const dc_hooks *hooks)
{
    return run_recovery_trial(task_root, package, files, identity, entry, config,
        DUNLIN_GUEST_WORKER_PYTHON, NULL, assets_sha256, hooks);
}

const char *dc_worker_guest_trial_dsh_macos(const char *task_root, const char *package,
    struct json_object *files, const char *identity, const char *entry,
    struct json_object *config, dc_worker *active_host, const dc_hooks *hooks)
{
    if (!dc_worker_alive(active_host)) return "extension_recovery_trial_unavailable";
    return run_recovery_trial(task_root, package, files, identity, entry, config,
        DUNLIN_GUEST_WORKER_DSH_RECOVERY, active_host, NULL, hooks);
}
dc_worker *dc_worker_guest_open_script_macos(const char *task_path, int ptc,
    unsigned timeout, const dc_hooks *hooks, char **failure)
{
    if (failure) *failure = NULL;
    if (!timeout || timeout > 120000) {
        if (failure) *failure = strdup("invalid_workflow_worker_configuration");
        return NULL;
    }
    if (hooks && hooks->cancelled && hooks->cancelled(hooks->user)) {
        if (failure) *failure = strdup("cancelled");
        return NULL;
    }
    uint64_t staged_from = clock_gettime_nsec_np(CLOCK_MONOTONIC);
    int task = open(task_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    dunlin_worker_guest_files boot;
    int ready = task >= 0 && !dunlin_worker_guest_stage_script_from_self(task, &boot);
    if (task >= 0) close(task);
    if (!ready) {
        if (failure) *failure = strdup("workflow_guest_assets_unavailable");
        return NULL;
    }
    if (hooks && hooks->cancelled && hooks->cancelled(hooks->user)) {
        if (failure) *failure = strdup("cancelled");
        return NULL;
    }
    uint64_t staging_ms = (clock_gettime_nsec_np(CLOCK_MONOTONIC) - staged_from) / 1000000;
    if (staging_ms >= timeout) {
        if (failure) *failure = strdup("timeout");
        return NULL;
    }
    /* 与独立插件 Guest 一样使用这一次暂存并验签的助手。进程仍须在挂起时
     * 通过签名清单所绑定的 CDHash 核验，之后才能恢复并交接通道。 */
    dc_worker *worker = dunlin_guest_worker_open_helper_role(boot.helper, boot.kernel, boot.ramdisk,
        ptc ? DUNLIN_GUEST_WORKER_PTC : DUNLIN_GUEST_WORKER_WORKFLOW,
        timeout - (unsigned)staging_ms, 2 * timeout, hooks, failure, boot.helper_cdhash);
    if (worker && !dc_script_worker_matches(worker, ptc)) {
        dc_worker_close(worker);
        if (failure) *failure = strdup("workflow_worker_handshake_mismatch");
        return NULL;
    }
    return worker;
}

#else
typedef int dc_worker_guest_macos_unused;
#endif
