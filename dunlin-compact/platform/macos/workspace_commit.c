#include "workspace_commit.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    const workspace_change_plan *plan;
    struct stat *created;
    struct stat latest;
    int live;
    int staged;
    const char *target_path;
    int parent;
    int (*guard)(void *);
    void *guard_context;
} commit_context;

static int failed(int error) {
    errno = error;
    return -1;
}

static int same_inode(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int open_parent(int root, const char *relative, const char **base) {
    if (!relative || !*relative || *relative == '/') return failed(EINVAL);
    int dir = openat(root, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return -1;
    const char *separator;
    while ((separator = strchr(relative, '/'))) {
        size_t length = (size_t)(separator - relative);
        char component[NAME_MAX + 1];
        if (!length || length >= sizeof component ||
            (length == 1 && relative[0] == '.') ||
            (length == 2 && relative[0] == '.' && relative[1] == '.')) {
            close(dir);
            return failed(EINVAL);
        }
        memcpy(component, relative, length);
        component[length] = 0;
        int next = openat(dir, component, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int error = errno;
        close(dir);
        if (next < 0) return failed(error);
        dir = next;
        relative = separator + 1;
    }
    if (!*relative || !strcmp(relative, ".") || !strcmp(relative, "..") || strlen(relative) > NAME_MAX) {
        close(dir);
        return failed(EINVAL);
    }
    *base = relative;
    return dir;
}

int workspace_commit_open_directory(int root, const char *relative) {
    const char *base;
    int parent = open_parent(root, relative, &base);
    if (parent < 0) return -1;
    int directory = openat(parent, base, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int error = errno;
    close(parent);
    return directory < 0 ? failed(error) : directory;
}

static int resolve_target(commit_context *context, const workspace_change *change,
                          uint32_t index, workspace_effect *effect) {
    if (change->created_target != SIZE_MAX) {
        if (change->created_target >= index) return failed(EINVAL);
        effect->expected = context->created + change->created_target;
    } else if (change->target_present) {
        effect->expected = &change->expected;
    }
    /* Earlier child steps may have changed an existing directory's times.
     * Require its original identity and mode, then pin its current revision
     * for the per-step publisher's post-prepare checks. */
    if (effect->expected && S_ISDIR(effect->expected->st_mode)) {
        if (fstatat(effect->parent, effect->target, &context->latest, AT_SYMLINK_NOFOLLOW)) return -1;
        if (!same_inode(effect->expected, &context->latest) ||
            effect->expected->st_mode != context->latest.st_mode)
            return failed(ESTALE);
        effect->expected = &context->latest;
    }
    return 0;
}

static int recheck_parent(void *opaque) {
    commit_context *context = opaque;
    if (context->guard && context->guard(context->guard_context)) return -1;
    const char *base;
    int fd = open_parent(context->live, context->target_path, &base);
    if (fd < 0) return -1;
    struct stat actual, wanted;
    int status = fstat(fd, &actual) || fstat(context->parent, &wanted)
        ? -1 : same_inode(&actual, &wanted) ? 0 : failed(ESTALE);
    int error = errno;
    close(fd);
    return status ? failed(error) : 0;
}

static int resolve(void *opaque, uint32_t index, workspace_effect *effect) {
    commit_context *context = opaque;
    if (context->guard && context->guard(context->guard_context)) return -1;
    const workspace_change *change = context->plan->items + index;
    *effect = (workspace_effect){.parent = -1, .stage = -1};
    const struct stat *parent = &change->parent;
    if (change->created_parent != SIZE_MAX) {
        if (change->created_parent >= index) return failed(EINVAL);
        parent = context->created + change->created_parent;
    }
    effect->parent = open_parent(context->live, change->path, &effect->target);
    if (effect->parent < 0) return -1;
    struct stat actual;
    int error = ESTALE;
    if (fstat(effect->parent, &actual)) error = errno;
    else if (same_inode(parent, &actual)) {
        context->target_path = change->path;
        context->parent = effect->parent;
        effect->recheck = recheck_parent;
        effect->recheck_context = context;
        switch (change->kind) {
        case WORKSPACE_ADD_DIRECTORY:
            effect->kind = WORKSPACE_EFFECT_MKDIR;
            effect->created = context->created + index;
            return 0;
        case WORKSPACE_SET_DIRECTORY_MODE:
            effect->kind = WORKSPACE_EFFECT_CHMOD;
            effect->mode = change->mode;
            break;
        case WORKSPACE_REMOVE_ENTRY:
            effect->kind = WORKSPACE_EFFECT_REMOVE;
            break;
        case WORKSPACE_PUT_FILE:
        case WORKSPACE_PUT_SYMLINK:
            effect->kind = WORKSPACE_EFFECT_PUT;
            effect->source = &change->staged;
            effect->stage = open_parent(context->staged, change->path, &effect->source_name);
            if (effect->stage < 0) goto reject;
            break;
        }
        if (effect->kind == WORKSPACE_EFFECT_CHMOD && !change->target_present &&
            change->created_target == SIZE_MAX) {
            errno = EINVAL;
            goto reject;
        }
        if (!resolve_target(context, change, index, effect)) return 0;
    reject:
        error = errno;
    }
    if (effect->stage >= 0) close(effect->stage);
    close(effect->parent);
    return failed(error);
}

static void release(void *opaque, workspace_effect *effect) {
    (void)opaque;
    if (effect->stage >= 0) close(effect->stage);
    close(effect->parent);
}

int workspace_commit_plan_guarded(int live, int staged, int recovery, const char *operation,
                          const workspace_change_plan *plan,
                          const workspace_snapshot_limits *limits,
                          int (*guard)(void *), void *guard_context,
                          workspace_batch_receipt *result) {
    if (!result) return failed(EINVAL);
    *result = (workspace_batch_receipt){.state = WORKSPACE_BATCH_UNKNOWN};
    if (!plan || !limits || (plan->count && !plan->items)) return failed(EINVAL);
    if (plan->count > UINT32_MAX || plan->count > limits->entries) return failed(EFBIG);
    commit_context context = {.plan = plan, .live = live, .staged = staged,
        .guard = guard, .guard_context = guard_context};
    if (plan->count && !(context.created = calloc(plan->count, sizeof *context.created))) return -1;
    int status = workspace_batch_apply_resolved(recovery, operation, (uint32_t)plan->count,
        resolve, release, &context, limits, result);
    int error = errno;
    free(context.created);
    return status ? failed(error) : 0;
}

int workspace_commit_plan(int live, int staged, int recovery, const char *operation,
                          const workspace_change_plan *plan,
                          const workspace_snapshot_limits *limits,
                          workspace_batch_receipt *result) {
    return workspace_commit_plan_guarded(live, staged, recovery, operation, plan,
        limits, NULL, NULL, result);
}
