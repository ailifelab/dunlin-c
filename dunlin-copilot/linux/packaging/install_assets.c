#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include "dunlin/compact/json.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <limits.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

enum { manifest_limit = 4 * 1024 * 1024, asset_limit = 16384 };
typedef struct json_object Json;

static int reject(const char *message, const char *path) {
    fprintf(stderr, "%s: %s\n", message, path);
    return 0;
}

static const char *string_field(Json *object, const char *key) {
    Json *value;
    if (!json_object_is_type(object, json_type_object) ||
        !json_object_object_get_ex(object, key, &value) ||
        !json_object_is_type(value, json_type_string)) return NULL;
    const char *text = json_object_get_string(value);
    return strlen(text) == (size_t)json_object_get_string_len(value) ? text : NULL;
}

static int valid_path(const char *path) {
    if (!path || strlen(path) >= PATH_MAX || strchr(path, '\\')) return 0;
    for (const char *part = path;;) {
        size_t count = strcspn(part, "/");
        if (!count || count > NAME_MAX ||
            (count == 1 && part[0] == '.') ||
            (count == 2 && !memcmp(part, "..", 2))) return 0;
        if (!part[count]) return 1;
        part += count + 1;
    }
}

static int mkdir_parents(char *path) {
    char *slash = strrchr(path, '/');
    if (slash && slash != path) {
        *slash = '\0';
        int ok = mkdir_parents(path);
        *slash = '/';
        if (!ok) return 0;
    }
    return mkdir(path, 0777) == 0 || errno == EEXIST;
}

/* The roots have been resolved. Walk asset subdirectories without following aliases. */
static int parent_fd(int root, char *path, int create, char **name) {
    int fd = dup(root);
    *name = path;
    for (char *slash; fd >= 0 && (slash = strchr(*name, '/')); *name = slash + 1) {
        *slash = '\0';
        if (create && mkdirat(fd, *name, 0777) && errno != EEXIST) {
            close(fd);
            return -1;
        }
        int next = openat(fd, *name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(fd);
        fd = next;
    }
    return fd;
}

static int regular_at(int parent, const char *name, struct stat *info) {
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0 && (fstat(fd, info) || !S_ISREG(info->st_mode))) {
        close(fd);
        return -1;
    }
    return fd;
}

static ssize_t read_retry(int fd, void *data, size_t size) {
    ssize_t count;
    do count = read(fd, data, size);
    while (count < 0 && errno == EINTR);
    return count;
}

static int write_all(int fd, const void *data, size_t size) {
    const unsigned char *next = data;
    while (size) {
        ssize_t count = write(fd, next, size);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return 0;
        next += count;
        size -= (size_t)count;
    }
    return 1;
}

static char *read_manifest(int source, size_t *length) {
    struct stat info;
    int file = regular_at(source, "assets.json", &info);
    if (file < 0) return NULL;
    char *bytes = NULL;
    if (info.st_size > 0 && info.st_size <= manifest_limit) {
        *length = (size_t)info.st_size;
        bytes = malloc(*length);
        size_t used = 0;
        while (bytes && used < *length) {
            ssize_t count = read_retry(file, bytes + used, *length - used);
            if (count <= 0) break;
            used += (size_t)count;
        }
        char extra;
        if (used != *length || read_retry(file, &extra, 1) != 0) {
            free(bytes);
            bytes = NULL;
        }
    }
    close(file);
    return bytes;
}

static int scan_output(int fd, char path[PATH_MAX], size_t prefix, Json *expected) {
    int copy = dup(fd);
    if (copy < 0) return 0;
    DIR *directory = fdopendir(copy);
    if (!directory) {
        close(copy);
        return 0;
    }
    int ok = 1;
    while (ok) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        size_t length = prefix + (prefix != 0) + strlen(name);
        struct stat info;
        if (length >= PATH_MAX || fstatat(fd, name, &info, AT_SYMLINK_NOFOLLOW)) {
            ok = 0;
            break;
        }
        if (prefix) path[prefix] = '/';
        strcpy(path + prefix + (prefix != 0), name);
        if (json_object_object_get_ex(expected, path, NULL)) {
            ok = S_ISREG(info.st_mode) && (strcmp(path, "assets.json") || info.st_nlink == 1);
            if (!ok) reject("Invalid destination asset", path);
        } else if (S_ISDIR(info.st_mode)) {
            int child = openat(fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            ok = child >= 0 && scan_output(child, path, length, expected);
            if (child >= 0) close(child);
        } else if (S_ISREG(info.st_mode) && !strcmp(name, ".DS_Store")) {
            ok = unlinkat(fd, name, 0) == 0 || errno == ENOENT;
        } else {
            ok = reject("Stale files in output asset directory", path);
        }
    }
    closedir(directory);
    return ok;
}

static int temporary_file(int parent, char name[64]) {
    static unsigned sequence;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        snprintf(name, 64, ".dunlin-asset-%ld-%u", (long)getpid(), ++sequence);
        int file = openat(parent, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (file >= 0 || errno != EEXIST) return file;
    }
    return -1;
}

static int publish(int fd, int parent, const char *temporary, const char *name,
                   mode_t mode, int ok) {
    if (ok && fchmod(fd, mode)) ok = 0;
    if (close(fd)) ok = 0;
    if (ok && renameat(parent, temporary, parent, name) == 0) return 1;
    unlinkat(parent, temporary, 0);
    return 0;
}

static int inspect_binary(const unsigned char *header, size_t size, unsigned machine,
                          int esbuild, const char *path, unsigned *objects) {
    if (size >= 4 && !memcmp(header, "\177ELF", 4)) {
        if (size < 20 || header[4] != 2 || header[5] != 1 ||
            (unsigned)(header[18] | header[19] << 8) != machine)
            return reject("Foreign ELF binary", path);
        ++*objects;
    } else if (esbuild) {
        return reject("Target esbuild must be a Linux ELF executable", path);
    } else if ((size >= 2 && !memcmp(header, "MZ", 2)) ||
               (size >= 4 && (!memcmp(header, "\317\372\355\376", 4) ||
                              !memcmp(header, "\376\355\372\317", 4) ||
                              !memcmp(header, "\312\376\272\276", 4)))) {
        return reject("Non-Linux executable found", path);
    }
    return 1;
}

static int copy_asset(int source, int destination, const char *path, const char *hash,
                      unsigned machine, int esbuild, unsigned *objects) {
    char relative[PATH_MAX], *name, temporary[64];
    strcpy(relative, path);
    int origin = parent_fd(source, relative, 0, &name);
    struct stat info;
    int input = origin >= 0 ? regular_at(origin, name, &info) : -1;
    if (origin >= 0) close(origin);
    if (input < 0) return reject("Asset must be an ordinary file in the prepared directory", path);

    strcpy(relative, path);
    int parent = parent_fd(destination, relative, 1, &name);
    int output = parent >= 0 ? temporary_file(parent, temporary) : -1;
    unsigned char data[32768], header[20], digest[32];
    size_t header_size = 0;
    unsigned length = 0;
    EVP_MD_CTX *context = EVP_MD_CTX_new();
    int ok = output >= 0 && context && EVP_DigestInit_ex(context, EVP_sha256(), NULL) == 1;
    while (ok) {
        ssize_t count = read_retry(input, data, sizeof data);
        if (!count) break;
        if (count < 0) {
            ok = 0;
            break;
        }
        size_t copy = sizeof header - header_size;
        if (copy > (size_t)count) copy = (size_t)count;
        memcpy(header + header_size, data, copy);
        header_size += copy;
        ok = EVP_DigestUpdate(context, data, (size_t)count) == 1 &&
             write_all(output, data, (size_t)count);
    }
    if (ok) ok = EVP_DigestFinal_ex(context, digest, &length) == 1 && length == sizeof digest;
    EVP_MD_CTX_free(context);
    close(input);
    if (ok) {
        char hex[65];
        for (size_t i = 0; i < sizeof digest; ++i) snprintf(hex + i * 2, 3, "%02x", (unsigned)digest[i]);
        ok = !strcmp(hex, hash) || reject("Prepared asset checksum mismatch", path);
    }
    if (ok) ok = inspect_binary(header, header_size, machine, esbuild, path, objects);
    if (output >= 0)
        ok = publish(output, parent, temporary, name, esbuild || (info.st_mode & 0111) ? 0755 : 0644, ok);
    if (parent >= 0) close(parent);
    return ok || reject("Asset staging failed", path);
}

static int inside(const char *parent, const char *child) {
    size_t length = strlen(parent);
    return !strncmp(parent, child, length) && (length == 1 || !child[length] || child[length] == '/');
}

static int stage(int source, int destination, const char *arch, unsigned machine) {
    size_t length = 0;
    char *raw = read_manifest(source, &length);
    Json *record = raw ? dunlin_json_parse(raw, length) : NULL;
    Json *files = NULL, *expected = json_object_new_object();
    const char *protocol = string_field(record, "protocol"), *node = string_field(record, "node");
    char esbuild[80];
    snprintf(esbuild, sizeof esbuild, "toolchain/node_modules/@esbuild/linux-%s/bin/esbuild", arch);

    int ok = expected && protocol && !strcmp(protocol, "dunlin.dsh.assets") &&
        node && !strcmp(node, "26.13.0") && json_object_object_get_ex(record, "files", &files) &&
        json_object_is_type(files, json_type_array) && json_object_array_length(files) <= asset_limit;
    if (!ok) reject("Unsupported DSH runtime manifest", "assets.json");
    size_t count = ok ? json_object_array_length(files) : 0;
    if (ok) ok = json_object_object_add(expected, "assets.json", NULL) == 0;
    for (size_t i = 0; ok && i < count; ++i) {
        Json *item = json_object_array_get_idx(files, i);
        const char *path = string_field(item, "path"), *hash = string_field(item, "sha256");
        if (!valid_path(path) || json_object_object_get_ex(expected, path, NULL) ||
            !hash || strlen(hash) != 64 || strspn(hash, "0123456789abcdef") != 64)
            ok = reject("Invalid asset path or checksum", path ? path : "assets.json");
        else
            ok = json_object_object_add(expected, path, NULL) == 0;
    }
    if (ok && !json_object_object_get_ex(expected, esbuild, NULL))
        ok = reject("Target esbuild missing", esbuild);
    char scan_path[PATH_MAX];
    if (ok) ok = scan_output(destination, scan_path, 0, expected);

    unsigned objects = 0;
    for (size_t i = 0; ok && i < count; ++i) {
        Json *item = json_object_array_get_idx(files, i);
        const char *path = string_field(item, "path");
        ok = copy_asset(source, destination, path, string_field(item, "sha256"),
                        machine, !strcmp(path, esbuild), &objects);
    }
    if (ok) {
        char temporary[64];
        int output = temporary_file(destination, temporary);
        ok = output >= 0 && publish(output, destination, temporary, "assets.json",
                                    0644, write_all(output, raw, length));
        if (!ok) reject("Unable to stage manifest", "assets.json");
    }
    if (ok) printf("Validated %zu files, %u Linux native binaries for %s\n", count + 1, objects, arch);
    json_object_put(expected);
    json_object_put(record);
    free(raw);
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 4 || (strcmp(argv[3], "x64") && strcmp(argv[3], "arm64"))) {
        fputs("usage: dunlin-install-assets SOURCE DESTINATION x64|arm64\n", stderr);
        return 2;
    }
    char source[PATH_MAX], destination[PATH_MAX], path[PATH_MAX];
    struct stat info;
    if (!realpath(argv[1], source) || strlen(argv[2]) >= sizeof path ||
        (lstat(argv[2], &info) == 0 && S_ISLNK(info.st_mode))) {
        reject("Invalid asset directory", argv[2]);
        return 1;
    }
    strcpy(path, argv[2]);
    if (!mkdir_parents(path) || !realpath(path, destination) ||
        inside(source, destination) || inside(destination, source)) {
        reject("The input and output asset locations must be separate directories", argv[2]);
        return 1;
    }
    int src = open(source, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int dst = open(destination, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int locked = -1;
    if (dst >= 0) {
        do locked = flock(dst, LOCK_EX);
        while (locked < 0 && errno == EINTR);
    }
    int ok = src >= 0 && locked == 0 &&
        stage(src, dst, argv[3], !strcmp(argv[3], "arm64") ? 183 : 62);
    if (src >= 0) close(src);
    if (dst >= 0) close(dst);
    if (!ok) reject("DSH asset installation failed", destination);
    return ok ? 0 : 1;
}
