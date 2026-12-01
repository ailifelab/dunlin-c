#include "workspace_receipt.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

enum { magic_size = 6, kind_offset = magic_size, device_offset = kind_offset + 1,
       inode_offset = device_offset + 8, size_offset = inode_offset + 8,
       header_size = size_offset + 1, record_max = header_size + 255 + 1 };
static const unsigned char magic[magic_size] = {'D', 'L', 'W', 'R', 0, 1};
/* DLWR v1 stores two little-endian identities, a length-prefixed basename,
 * then an optional terminal byte. Never rewrite or truncate a prepared ID. */

static int error_result(int error) {
    errno = error;
    return -1;
}

static int step_name(const char *prefix, const char *operation, uint32_t index,
                     char *output, size_t capacity) {
    if (!operation || strlen(operation) != 64 ||
        strspn(operation, "0123456789abcdef") != 64 || !output || !capacity)
        return error_result(EINVAL);
    int length = snprintf(output, capacity, "%s-%s-%08" PRIx32, prefix, operation, index);
    return length > 0 && (size_t)length < capacity ? 0 : error_result(ENAMETOOLONG);
}

int workspace_effect_backup_name(const char *operation, uint32_t index,
                                 char *output, size_t capacity) {
    return step_name("backup", operation, index, output, capacity);
}

static bool valid_target(const char *name, size_t length) {
    return length && length <= 255 && !memchr(name, 0, length) &&
           !memchr(name, '/', length) && !(length == 1 && name[0] == '.') &&
           !(length == 2 && name[0] == '.' && name[1] == '.');
}

static int private_inode(int fd, bool directory) {
    struct stat info;
    if (fstat(fd, &info)) return -1;
    bool type_ok = directory ? S_ISDIR(info.st_mode) : S_ISREG(info.st_mode);
    mode_t mode = directory ? 0700 : 0600;
    if (!type_ok || info.st_uid != geteuid() || (info.st_mode & 0777) != mode ||
        (!directory && info.st_nlink != 1))
        return error_result(EINVAL);
    return 0;
}

static int write_all(int fd, const void *bytes, size_t size) {
    const unsigned char *cursor = bytes;
    while (size) {
        ssize_t n = write(fd, cursor, size);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (!n) return error_result(EIO);
        cursor += n;
        size -= (size_t)n;
    }
    return 0;
}

static void encode(unsigned char *bytes, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i)
        bytes[i] = (unsigned char)(value >> (i * 8));
}

static uint64_t decode(const unsigned char *bytes) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i)
        value |= (uint64_t)bytes[i] << (i * 8);
    return value;
}

static int prepare(int fd, int recovery, const workspace_effect *effect,
                   struct stat parent, size_t length) {
    unsigned char record[record_max];
    memcpy(record, magic, sizeof magic);
    record[kind_offset] = (unsigned char)effect->kind;
    encode(record + device_offset, (uint64_t)parent.st_dev);
    encode(record + inode_offset, (uint64_t)parent.st_ino);
    record[size_offset] = (unsigned char)length;
    memcpy(record + header_size, effect->target, length);
    if (fchmod(fd, 0600) || write_all(fd, record, header_size + length) ||
        fsync(fd) || fsync(recovery))
        return -1;
    return 0;
}

static workspace_publish_result publish(int recovery, const char *slot,
                                        const workspace_effect *effect,
                                        const workspace_snapshot_limits *limits) {
    if (limits->cancelled && limits->cancelled(limits->context))
        return error_result(ECANCELED);
    if (effect->recheck && effect->recheck(effect->recheck_context))
        return WORKSPACE_PUBLISH_UNCHANGED;
    if (effect->kind == WORKSPACE_EFFECT_MKDIR)
        return workspace_publish_mkdir_guarded(effect->parent, effect->target, recovery, slot,
            effect->created, effect->recheck, effect->recheck_context);
    if (effect->kind == WORKSPACE_EFFECT_CHMOD)
        return workspace_publish_chmod(effect->parent, effect->target, effect->expected, effect->mode);
    if (effect->kind == WORKSPACE_EFFECT_REMOVE)
        return workspace_publish_remove(effect->parent, effect->target, effect->expected,
                                        recovery, slot, limits);
    if (!effect->recheck)
        return workspace_publish_put(effect->parent, effect->target, effect->expected,
            effect->stage, effect->source_name, effect->source, recovery, slot, limits);
    return workspace_publish_put_guarded(effect->parent, effect->target, effect->expected,
                                        effect->stage, effect->source_name, effect->source,
                                        recovery, slot, limits, effect->recheck, effect->recheck_context);
}

static workspace_publish_result effect_apply(
    int recovery, const char *operation, uint32_t index,
    const workspace_effect *effect, const workspace_snapshot_limits *limits)
{
    if (!effect || !effect->target || !limits ||
        (effect->kind < WORKSPACE_EFFECT_PUT || effect->kind > WORKSPACE_EFFECT_CHMOD))
        return error_result(EINVAL);
    size_t length = strlen(effect->target);
    if (!valid_target(effect->target, length)) return error_result(EINVAL);
    char receipt[96], slot[96];
    struct stat parent;
    if (private_inode(recovery, true) ||
        step_name("step", operation, index, receipt, sizeof receipt) ||
        workspace_effect_backup_name(operation, index, slot, sizeof slot) ||
        fstat(effect->parent, &parent))
        return WORKSPACE_PUBLISH_UNCHANGED;
    if (!S_ISDIR(parent.st_mode)) return error_result(ENOTDIR);

    int fd = openat(recovery, receipt, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return errno == EEXIST ? error_result(EALREADY) : WORKSPACE_PUBLISH_UNCHANGED;

    workspace_publish_result result = WORKSPACE_PUBLISH_UNCHANGED;
    int prepared = !flock(fd, LOCK_EX | LOCK_NB) && !prepare(fd, recovery, effect, parent, length);
    if (prepared) result = publish(recovery, slot, effect, limits);
    int error = result == WORKSPACE_PUBLISH_SYNCED ? 0 : errno;
    if (prepared) {
        const char state = result == WORKSPACE_PUBLISH_SYNCED ? 'A' :
                           result == WORKSPACE_PUBLISH_UNCHANGED ? 'N' : 'U';
        if (write_all(fd, &state, 1) || fsync(fd)) {
            error = errno;
            if (result != WORKSPACE_PUBLISH_UNCHANGED) result = WORKSPACE_PUBLISH_UNKNOWN;
        }
    }
    if (close(fd) && result == WORKSPACE_PUBLISH_SYNCED) {
        error = errno;
        result = WORKSPACE_PUBLISH_UNKNOWN;
    }
    errno = error;
    return result;
}

static ssize_t read_record(int fd, unsigned char buffer[record_max + 1]) {
    size_t length = 0;
    while (length < record_max + 1) {
        ssize_t n = read(fd, buffer + length, record_max + 1 - length);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (!n) break;
        length += (size_t)n;
    }
    return (ssize_t)length;
}

static int inspect_locked(int fd, workspace_receipt *result) {
    unsigned char record[record_max + 1];
    ssize_t n = read_record(fd, record);
    if (n < 0) return -1;
    if (n < header_size || n > record_max || memcmp(record, magic, sizeof magic))
        return 0;
    size_t length = record[size_offset];
    size_t body = header_size + length;
    if ((size_t)n < body || (size_t)n > body + 1 ||
        record[kind_offset] < WORKSPACE_EFFECT_PUT || record[kind_offset] > WORKSPACE_EFFECT_CHMOD ||
        !valid_target((const char *)record + header_size, length))
        return 0;
    result->kind = (workspace_effect_kind)record[kind_offset];
    result->parent_device = decode(record + device_offset);
    result->parent_inode = decode(record + inode_offset);
    memcpy(result->target, record + header_size, length);
    result->target[length] = 0;
    if ((size_t)n == body + 1) {
        if (record[body] == 'A') result->state = WORKSPACE_RECEIPT_APPLIED;
        if (record[body] == 'N') result->state = WORKSPACE_RECEIPT_UNCHANGED;
    }
    return 0;
}

int workspace_effect_inspect(int recovery, const char *operation, uint32_t index,
                             workspace_receipt *result) {
    if (!result) return error_result(EINVAL);
    *result = (workspace_receipt){.state = WORKSPACE_RECEIPT_UNKNOWN};
    char receipt[96];
    if (private_inode(recovery, true) ||
        step_name("step", operation, index, receipt, sizeof receipt))
        return -1;
    int fd = openat(recovery, receipt, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        if (errno != ENOENT) return -1;
        result->state = WORKSPACE_RECEIPT_MISSING;
        return 0;
    }
    int status = private_inode(fd, false);
    if (!status) {
        if (!flock(fd, LOCK_SH | LOCK_NB)) status = inspect_locked(fd, result);
        else if (errno == EWOULDBLOCK) result->state = WORKSPACE_RECEIPT_ACTIVE;
        else status = -1;
    }
    int error = errno;
    if (close(fd) && !status) {
        *result = (workspace_receipt){.state = WORKSPACE_RECEIPT_UNKNOWN};
        return -1;
    }
    return status ? error_result(error) : 0;
}

/* The batch reservation gates the entire sequence, including steps for
 * which the process never created an individual receipt. */
enum { batch_body = 10, batch_size = batch_body + 1 };
static const unsigned char batch_magic[magic_size] = {'D', 'L', 'W', 'B', 0, 1};

static int batch_name(int recovery, const char *operation, char name[96]) {
    if (private_inode(recovery, true)) return -1;
    return step_name("batch", operation, 0, name, 96);
}

workspace_publish_result workspace_effect_apply(
    int recovery, const char *operation, uint32_t index,
    const workspace_effect *effect, const workspace_snapshot_limits *limits)
{
    char name[96];
    if (batch_name(recovery, operation, name)) return WORKSPACE_PUBLISH_UNCHANGED;
    struct stat reservation;
    if (!fstatat(recovery, name, &reservation, AT_SYMLINK_NOFOLLOW))
        return error_result(EALREADY);
    if (errno != ENOENT) return WORKSPACE_PUBLISH_UNCHANGED;
    return effect_apply(recovery, operation, index, effect, limits);
}

static int prepare_batch(int fd, int recovery, uint32_t count) {
    unsigned char header[batch_body];
    memcpy(header, batch_magic, sizeof batch_magic);
    for (unsigned i = 0; i < 4; ++i)
        header[magic_size + i] = (unsigned char)(count >> (i * 8));
    if (fchmod(fd, 0600) || write_all(fd, header, sizeof header) || fsync(fd) || fsync(recovery))
        return -1;
    return 0;
}

static int observe_steps(int recovery, const char *operation, workspace_batch_receipt *result) {
    for (uint32_t i = 0; i < result->steps; ++i) {
        workspace_receipt step;
        if (workspace_effect_inspect(recovery, operation, i, &step)) return -1;
        switch (step.state) {
        case WORKSPACE_RECEIPT_MISSING: ++result->unstarted; break;
        case WORKSPACE_RECEIPT_UNCHANGED: ++result->unchanged; break;
        case WORKSPACE_RECEIPT_APPLIED: ++result->applied; break;
        case WORKSPACE_RECEIPT_ACTIVE:
        case WORKSPACE_RECEIPT_UNKNOWN: ++result->uncertain; break;
        }
    }
    return 0;
}

static int inspect_batch_locked(int fd, int recovery, const char *operation,
                                uint32_t cap, workspace_batch_receipt *result) {
    unsigned char record[record_max + 1];
    ssize_t length = read_record(fd, record);
    if (length < 0) return -1;
    if ((length != batch_body && length != batch_size) ||
        memcmp(record, batch_magic, sizeof batch_magic))
        return 0;
    uint32_t count = 0;
    for (unsigned i = 0; i < 4; ++i) count |= (uint32_t)record[magic_size + i] << (i * 8);
    if (count > cap) return error_result(EFBIG);
    result->steps = count;
    if (observe_steps(recovery, operation, result)) return -1;
    if (length != batch_size || result->uncertain) return 0;
    if (record[batch_body] == 'A' && result->applied == count)
        result->state = WORKSPACE_BATCH_COMPLETE;
    if (record[batch_body] == 'S' && result->applied < count)
        result->state = WORKSPACE_BATCH_STOPPED;
    return 0;
}

int workspace_batch_inspect(int recovery, const char *operation, uint32_t step_cap,
                            workspace_batch_receipt *result) {
    if (!result) return error_result(EINVAL);
    *result = (workspace_batch_receipt){.state = WORKSPACE_BATCH_UNKNOWN};
    char name[96];
    if (batch_name(recovery, operation, name)) return -1;
    int fd = openat(recovery, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (errno != ENOENT) return -1;
        result->state = WORKSPACE_BATCH_MISSING;
        return 0;
    }
    int status = private_inode(fd, false);
    if (!status) {
        if (!flock(fd, LOCK_SH | LOCK_NB))
            status = inspect_batch_locked(fd, recovery, operation, step_cap, result);
        else if (errno == EWOULDBLOCK) result->state = WORKSPACE_BATCH_ACTIVE;
        else status = -1;
    }
    int error = errno;
    if (close(fd) && !status) {
        result->state = WORKSPACE_BATCH_UNKNOWN;
        return -1;
    }
    return status ? error_result(error) : 0;
}

static char execute_batch(int recovery, const char *operation, uint32_t count,
                         workspace_effect_resolver resolve, workspace_effect_release release, void *context,
                         const workspace_snapshot_limits *limits) {
    workspace_snapshot_limits remaining = *limits;
    for (uint32_t i = 0; i < count; ++i) {
        if (limits->cancelled && limits->cancelled(limits->context)) return 'S';
        workspace_effect effect;
        if (resolve(context, i, &effect)) return 'S';
        workspace_publish_result status = effect_apply(recovery, operation, i, &effect, &remaining);
        int error = errno;
        if (status == WORKSPACE_PUBLISH_SYNCED && effect.kind == WORKSPACE_EFFECT_PUT)
            remaining.bytes -= (uint64_t)effect.source->st_size;
        if (release) release(context, &effect);
        if (status == WORKSPACE_PUBLISH_UNKNOWN || (status == WORKSPACE_PUBLISH_UNCHANGED && error == EALREADY))
            return 'U';
        if (status == WORKSPACE_PUBLISH_UNCHANGED) return 'S';
    }
    return 'A';
}

int workspace_batch_apply_resolved(int recovery, const char *operation, uint32_t count,
    workspace_effect_resolver resolve, workspace_effect_release release, void *context,
    const workspace_snapshot_limits *limits, workspace_batch_receipt *result) {
    if (!result) return error_result(EINVAL);
    *result = (workspace_batch_receipt){.state = WORKSPACE_BATCH_UNKNOWN};
    if (!limits || (count && !resolve)) return error_result(EINVAL);
    if (count > limits->entries) return error_result(EFBIG);
    char name[96];
    if (batch_name(recovery, operation, name)) return -1;
    int fd = openat(recovery, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return errno == EEXIST ? error_result(EALREADY) : -1;
    if (flock(fd, LOCK_EX | LOCK_NB) || prepare_batch(fd, recovery, count)) {
        int error = errno;
        close(fd);
        return error_result(error);
    }

    char terminal = execute_batch(recovery, operation, count, resolve, release, context, limits);
    int failed = write_all(fd, &terminal, 1) || fsync(fd);
    int error = errno;
    if (close(fd) && !failed) {
        failed = 1;
        error = errno;
    }
    int inspected = workspace_batch_inspect(recovery, operation, count, result);
    if (failed) {
        result->state = WORKSPACE_BATCH_UNKNOWN;
        return error_result(error);
    }
    return inspected;
}

static int array_effect(void *context, uint32_t index, workspace_effect *effect) {
    const workspace_effect *effects = context;
    *effect = effects[index];
    return 0;
}

int workspace_batch_apply(int recovery, const char *operation,
                          const workspace_effect *effects, uint32_t count,
                          const workspace_snapshot_limits *limits,
                          workspace_batch_receipt *result) {
    return workspace_batch_apply_resolved(recovery, operation, count,
        effects ? array_effect : NULL, NULL, (void *)effects, limits, result);
}
