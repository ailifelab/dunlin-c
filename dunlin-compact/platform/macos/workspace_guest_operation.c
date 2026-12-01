#include "workspace_guest_operation.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/acl.h>
#endif

static const unsigned char magic[] = {'D', 'G', 'O', 1};
enum { header_size = sizeof magic + workspace_guest_job_id_size };

static int reject(int error) {
    errno = error;
    return -1;
}

static int private_inode(int fd, int directory) {
    struct stat info;
    if (fstat(fd, &info)) return -1;
    if (info.st_uid != geteuid() || (info.st_mode & 07777) != (directory ? 0700 : 0600) ||
        (directory ? !S_ISDIR(info.st_mode) : (!S_ISREG(info.st_mode) || info.st_nlink != 1)))
        return reject(EACCES);
#ifdef __APPLE__
    acl_t acl = acl_get_fd_np(fd, ACL_TYPE_EXTENDED);
    if (acl) {
        acl_free(acl);
        return reject(EACCES);
    }
    if (errno != ENOENT) return -1;
#endif
    return 0;
}

static int receipt_name(int journal, const char *operation, char name[71]) {
    if (!operation || strlen(operation) != 64 ||
        strspn(operation, "0123456789abcdef") != 64) return reject(EINVAL);
    if (private_inode(journal, 1)) return -1;
    snprintf(name, 71, "start-%s", operation);
    return 0;
}

static int write_at(int fd, const unsigned char *bytes, size_t size, off_t offset) {
    while (size) {
        ssize_t n = pwrite(fd, bytes, size, offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n ? -1 : reject(EIO);
        bytes += n;
        size -= (size_t)n;
        offset += n;
    }
    return 0;
}

int workspace_guest_operation_begin(int journal, const char *operation,
    const unsigned char job[workspace_guest_job_id_size]) {
    char name[71];
    if (!job) return reject(EINVAL);
    if (receipt_name(journal, operation, name)) return -1;
    int fd = openat(journal, name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return errno == EEXIST ? reject(EALREADY) : -1;
    unsigned char bytes[header_size];
    memcpy(bytes, magic, sizeof magic);
    memcpy(bytes + sizeof magic, job, workspace_guest_job_id_size);
    if (!flock(fd, LOCK_EX) && !fchmod(fd, 0600) && !private_inode(fd, 0) &&
        !write_at(fd, bytes, sizeof bytes, 0) && !fsync(fd) && !fsync(journal)) return fd;
    int error = errno;
    close(fd);
    return reject(error);
}

int workspace_guest_operation_finish(int lease, int settled) {
    struct stat info;
    if (private_inode(lease, 0) || fstat(lease, &info)) return -1;
    if (info.st_size != header_size) return reject(EALREADY);
    const unsigned char state = settled ? 'S' : 'I';
    return write_at(lease, &state, 1, header_size) || fsync(lease) ? -1 : 0;
}

int workspace_guest_operation_inspect(int journal, const char *operation,
    workspace_guest_start_receipt *receipt) {
    if (!receipt) return reject(EINVAL);
    *receipt = (workspace_guest_start_receipt){.state = WORKSPACE_GUEST_START_UNKNOWN};
    char name[71];
    if (receipt_name(journal, operation, name)) return -1;
    int fd = openat(journal, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno != ENOENT) return -1;
        receipt->state = WORKSPACE_GUEST_START_MISSING;
        return 0;
    }
    int error = 0;
    if (private_inode(fd, 0)) error = errno;
    else if (flock(fd, LOCK_SH | LOCK_NB)) {
        if (errno == EWOULDBLOCK) receipt->state = WORKSPACE_GUEST_START_ACTIVE;
        else error = errno;
    } else {
        unsigned char bytes[header_size + 2];
        ssize_t length;
        do { length = pread(fd, bytes, sizeof bytes, 0); } while (length < 0 && errno == EINTR);
        if (length < 0) error = errno;
        else if ((length == header_size || length == header_size + 1) &&
            !memcmp(bytes, magic, sizeof magic)) {
            memcpy(receipt->job, bytes + sizeof magic, workspace_guest_job_id_size);
            if (length == header_size + 1 && bytes[header_size] == 'S')
                receipt->state = WORKSPACE_GUEST_START_SETTLED;
            else if (length == header_size + 1 && bytes[header_size] == 'I')
                receipt->state = WORKSPACE_GUEST_START_INCOMPLETE;
        }
    }
    if (close(fd) && !error) error = errno;
    if (error) receipt->state = WORKSPACE_GUEST_START_UNKNOWN;
    return error ? reject(error) : 0;
}
