#define _POSIX_C_SOURCE 200809L
#include "workspace_guest_command.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { header_size = 4 + workspace_guest_job_id_size, result_size = header_size + 2 };
static const unsigned char request_magic[] = {'D', 'W', 'Q', 1};
static const unsigned char result_magic[] = {'D', 'W', 'R', 1};

static int bad(int error) { errno = error; return -1; }

static int exact_read(int fd, void *buffer, size_t size, off_t offset) {
    unsigned char *at = buffer;
    for (size_t pos = 0; pos < size;) {
        ssize_t n = pread(fd, at + pos, size - pos, offset + (off_t)pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n < 0 ? -1 : bad(EINVAL);
        pos += (size_t)n;
    }
    return 0;
}

static int exact_write(int fd, const void *buffer, size_t size) {
    const unsigned char *at = buffer;
    for (size_t pos = 0; pos < size;) {
        ssize_t n = write(fd, at + pos, size - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n < 0 ? -1 : bad(EIO);
        pos += (size_t)n;
    }
    return 0;
}

static int regular_size(int fd, off_t minimum, off_t maximum, size_t *size) {
    struct stat info;
    if (fstat(fd, &info)) return -1;
    if (!S_ISREG(info.st_mode) || info.st_size < minimum || info.st_size > maximum)
        return bad(EINVAL);
    *size = (size_t)info.st_size;
    return 0;
}

static int write_request(int fd, const unsigned char job[workspace_guest_job_id_size],
                         const char *const argv[], int merge_output) {
    if (!job || !argv || !argv[0] || argv[0][0] != '/') return bad(EINVAL);
    size_t count = 0, bytes = 0;
    while (argv[count]) {
        if (count == workspace_guest_arg_limit) return bad(E2BIG);
        size_t length = strnlen(argv[count], workspace_guest_arg_bytes - bytes);
        if (length == workspace_guest_arg_bytes - bytes) return bad(E2BIG);
        bytes += length + 1;
        ++count;
    }
    unsigned char magic[sizeof request_magic];
    memcpy(magic, request_magic, sizeof magic);
    if (merge_output) magic[3] = 2;
    if (exact_write(fd, magic, sizeof magic) ||
        exact_write(fd, job, workspace_guest_job_id_size)) return -1;
    for (size_t i = 0; i < count; ++i)
        if (exact_write(fd, argv[i], strlen(argv[i]) + 1)) return -1;
    return 0;
}

int workspace_guest_request_write(int fd, const unsigned char job[workspace_guest_job_id_size],
                                  const char *const argv[]) {
    return write_request(fd, job, argv, 0);
}

int workspace_guest_request_write_merged(int fd, const unsigned char job[workspace_guest_job_id_size],
                                         const char *const argv[]) {
    return write_request(fd, job, argv, 1);
}

int workspace_guest_request_read(int fd, workspace_guest_request *request) {
    if (!request) return bad(EINVAL);
    *request = (workspace_guest_request){0};
    size_t total;
    if (regular_size(fd, header_size + 2, header_size + workspace_guest_arg_bytes, &total))
        return -1;
    unsigned char header[header_size];
    if (exact_read(fd, header, sizeof header, 0)) return -1;
    if (memcmp(header, request_magic, sizeof request_magic - 1) ||
        (header[3] != 1 && header[3] != 2)) return bad(EINVAL);
    size_t length = total - sizeof header;
    char *data = malloc(length);
    if (!data) return -1;
    if (exact_read(fd, data, length, sizeof header)) { free(data); return -1; }
    if (data[0] != '/' || data[length - 1] != '\0') { free(data); return bad(EINVAL); }
    size_t count = 0;
    for (size_t pos = 0; pos < length; pos += strlen(data + pos) + 1) {
        if (count == workspace_guest_arg_limit) {
            free(data);
            *request = (workspace_guest_request){0};
            return bad(E2BIG);
        }
        request->argv[count++] = data + pos;
    }
    request->storage = data;
    request->merge_output = header[3] == 2;
    memcpy(request->job, header + sizeof request_magic, sizeof request->job);
    return 0;
}

void workspace_guest_request_free(workspace_guest_request *request) {
    if (request) {
        free(request->storage);
        *request = (workspace_guest_request){0};
    }
}

int workspace_guest_result_write(int fd, const unsigned char job[workspace_guest_job_id_size],
                                 workspace_guest_result result) {
    if (!job || (result.signalled != 0 && result.signalled != 1) ||
        result.code > 255 || (result.signalled && !result.code)) return bad(EINVAL);
    unsigned char data[result_size];
    memcpy(data, result_magic, sizeof result_magic);
    memcpy(data + sizeof result_magic, job, workspace_guest_job_id_size);
    data[header_size] = (unsigned char)result.signalled;
    data[header_size + 1] = (unsigned char)result.code;
    return exact_write(fd, data, sizeof data);
}

int workspace_guest_result_read(int fd, const unsigned char job[workspace_guest_job_id_size],
                                workspace_guest_result *result) {
    if (!job || !result) return bad(EINVAL);
    unsigned char data[result_size];
    size_t size;
    if (regular_size(fd, sizeof data, sizeof data, &size) || exact_read(fd, data, size, 0))
        return -1;
    if (memcmp(data, result_magic, sizeof result_magic) ||
        memcmp(data + sizeof result_magic, job, workspace_guest_job_id_size) ||
        data[header_size] > 1 || (data[header_size] && !data[header_size + 1]))
        return bad(EINVAL);
    *result = (workspace_guest_result){data[header_size], data[header_size + 1]};
    return 0;
}
