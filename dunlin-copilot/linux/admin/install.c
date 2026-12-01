#define _GNU_SOURCE
#include "dunlin/compact/json.h"
#include "../../../dunlin-compact/platform/closefrom.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define PACKAGE "dunlin-copilot"
#define RECEIPTS "/var/lib/dunlin-admin-install"
#define MAX_PACKAGE (256u * 1024 * 1024)

static char *const system_environment[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL=C", NULL};

struct package {
    const char *series, *sha256;
    char architecture[8];
    char version[81];
};

static int refuse(const char *reason)
{
    fprintf(stderr, "Installer stopped: %s\n", reason);
    return 0;
}

static int write_all(int fd, const void *data, size_t length)
{
    const char *cursor = data;
    while (length) {
        ssize_t count = write(fd, cursor, length);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return 0;
        cursor += count;
        length -= (size_t)count;
    }
    return 1;
}

/* A full buffer is rejected. Metadata and old receipts are small and textual. */
static int read_text(int fd, char *buffer, size_t capacity)
{
    size_t used = 0;
    while (used < capacity - 1) {
        ssize_t count = read(fd, buffer + used, capacity - 1 - used);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return 0;
        if (!count) {
            buffer[used] = '\0';
            return memchr(buffer, '\0', used) == NULL;
        }
        used += (size_t)count;
    }
    return 0;
}

/* Run absolute system tools with no inherited installation options. */
static int invoke(char *const args[], char *output, size_t capacity)
{
    int channel[2];
    if (output && pipe2(channel, O_CLOEXEC)) return -1;
    pid_t child = fork();
    if (!child) {
        int sink = output ? open("/dev/null", O_WRONLY | O_CLOEXEC) : STDERR_FILENO;
        if (sink < 0 || dup2(output ? channel[1] : sink, STDOUT_FILENO) < 0 ||
            (output && dup2(sink, STDERR_FILENO) < 0)) _exit(127);
        close_from(STDERR_FILENO + 1);
        execve(args[0], args, system_environment);
        _exit(127);
    }
    int good = child > 0;
    if (output) {
        close(channel[1]);
        good = good && read_text(channel[0], output, capacity);
        close(channel[0]);
    }
    if (child <= 0) return -1;
    int status;
    pid_t reaped;
    do { reaped = waitpid(child, &status, 0); } while (reaped < 0 && errno == EINTR);
    if (reaped != child || !good) return -1;
    if (WIFSIGNALED(status)) return -WTERMSIG(status);
    if (!WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);
}

static int stage_package(const char *source, const char *target, const char *approved)
{
    int input = open(source, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    if (input < 0) return refuse("cannot open package");
    if (fstat(input, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        st.st_size > MAX_PACKAGE) {
        close(input);
        return refuse("expected a bounded regular package");
    }

    int output = open(target, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    EVP_MD_CTX *hash = EVP_MD_CTX_new();
    int good = output >= 0 && hash && EVP_DigestInit_ex(hash, EVP_sha256(), NULL) == 1;
    unsigned char bytes[65536], digest[EVP_MAX_MD_SIZE];
    size_t total = 0;
    int oversized = 0;
    while (good) {
        ssize_t count = read(input, bytes, sizeof bytes);
        if (count < 0 && errno == EINTR) continue;
        if (!count) break;
        if (count < 0) { good = 0; break; }
        if ((size_t)count > MAX_PACKAGE - total) {
            oversized = 1;
            good = 0;
            break;
        }
        total += (size_t)count;
        good = EVP_DigestUpdate(hash, bytes, (size_t)count) == 1 &&
               write_all(output, bytes, (size_t)count);
    }
    unsigned length = 0;
    good = good && EVP_DigestFinal_ex(hash, digest, &length) == 1 && length == 32;
    EVP_MD_CTX_free(hash);
    close(input);
    if (output >= 0 && close(output)) good = 0;
    if (oversized) return refuse("package exceeds size limit");
    if (!good) return refuse("cannot stage and hash package");
    char hex[65];
    for (unsigned i = 0; i < length; ++i)
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return strcmp(hex, approved) == 0 ||
           refuse("package bytes do not match the independently approved SHA-256");
}

/* Return a field in an already bounded line-oriented metadata buffer. */
static char *field(char *text, const char *key, const char *separator)
{
    size_t key_size = strlen(key), separator_size = strlen(separator);
    char *value = NULL;
    for (char *line = text; *line;) {
        char *end = strchr(line, '\n');
        size_t length = end ? (size_t)(end - line) : strlen(line);
        if (length >= key_size + separator_size && !strncmp(line, key, key_size) &&
            !strncmp(line + key_size, separator, separator_size)) {
            value = line + key_size + separator_size;
            if (end) *end = '\0';
            break;
        }
        if (!end) break;
        line = end + 1;
    }
    return value;
}

static int valid_series(const char *text)
{
    return text && (!strcmp(text, "18.04") || !strcmp(text, "24.04"));
}

static int valid_version(const char *version)
{
    return version && *version >= '0' && *version <= '9' && strlen(version) < 81 &&
           strspn(version, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz.+~:-") ==
               strlen(version);
}

static char *unquote(char *value)
{
    size_t size = value ? strlen(value) : 0;
    if (size >= 2 && value[0] == '"' && value[size - 1] == '"') {
        value[size - 1] = '\0';
        return value + 1;
    }
    return value ? value : "";
}

static int inspect(char *path, struct package *info)
{
    char release[8192], copy[8192], fields[8192], arch[32];
    int fd = open("/etc/os-release", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return refuse("cannot read host release");
    int ok = read_text(fd, release, sizeof release);
    close(fd);
    if (!ok) return refuse("cannot read host release");

    strcpy(copy, release);
    char *series = unquote(field(copy, "VERSION_ID", "="));
    if (strcmp(unquote(field(release, "ID", "=")), "ubuntu") || !valid_series(series))
        return refuse("only Ubuntu 18.04 and 24.04 are supported");
    if (strcmp(series, info->series))
        return refuse("host release differs from the independently approved Ubuntu target");

    char *const inspect_args[] = {"/usr/bin/dpkg-deb", "--field", path, "Package", "Version",
                                  "Architecture", "X-Dunlin-Ubuntu-Series", NULL};
    char *const architecture_args[] = {"/usr/bin/dpkg", "--print-architecture", NULL};
    if (invoke(inspect_args, fields, sizeof fields) ||
        invoke(architecture_args, arch, sizeof arch))
        return refuse("cannot inspect package metadata");
    arch[strcspn(arch, "\r\n")] = '\0';
    strcpy(copy, fields);
    const char *name = field(copy, "Package", ": ");
    if (!name || strcmp(name, PACKAGE) || (strcmp(arch, "arm64") && strcmp(arch, "amd64")))
        return refuse("package or architecture is outside this installer scope");
    strcpy(copy, fields);
    const char *package_arch = field(copy, "Architecture", ": ");
    if (!package_arch || strcmp(arch, package_arch))
        return refuse("package or architecture is outside this installer scope");
    strcpy(copy, fields);
    const char *target = field(copy, "X-Dunlin-Ubuntu-Series", ": ");
    if (target && strcmp(target, info->series))
        return refuse("package metadata declares a different Ubuntu target");
    const char *version = field(fields, "Version", ": ");
    if (!valid_version(version)) return refuse("invalid package version");
    strcpy(info->architecture, arch);
    strcpy(info->version, version);
    return 1;
}

/* An empty successful observation represents no installed package. */
static int installed(char version[81])
{
    char output[256];
    char *const args[] = {"/usr/bin/dpkg-query", "-W", "-f=${Status}\t${Version}", PACKAGE, NULL};
    version[0] = '\0';
    int status = invoke(args, output, sizeof output);
    if (status == 1 && !*output) return 1;
    if (status) return refuse("cannot determine installed version");
    char *value = strchr(output, '\t');
    if (!value) return refuse("existing dpkg state requires administrator review");
    *value++ = '\0';
    const char *state = strrchr(output, ' ');
    if (state && (!strcmp(state, " not-installed") || !strcmp(state, " config-files"))) return 1;
    if (strcmp(output, "install ok installed") || !valid_version(value))
        return refuse("existing dpkg state requires administrator review");
    strcpy(version, value);
    return 1;
}

static int settled_receipts(int directory)
{
    int fd = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *scan = fd >= 0 ? fdopendir(fd) : NULL;
    if (!scan) {
        if (fd >= 0) close(fd);
        return refuse("cannot enumerate administrator receipts");
    }
    int good = 1;
    while (good) {
        errno = 0;
        struct dirent *item = readdir(scan);
        if (!item) { good = errno == 0; break; }
        size_t size = strlen(item->d_name);
        if (size < 5 || strcmp(item->d_name + size - 5, ".json")) continue;
        char buffer[8192];
        struct stat st;
        int input = openat(directory, item->d_name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        good = input >= 0 && fstat(input, &st) == 0 && S_ISREG(st.st_mode) &&
               read_text(input, buffer, sizeof buffer);
        if (input >= 0) close(input);
        struct json_object *receipt = good ? dunlin_json_parse(buffer, strlen(buffer)) : NULL;
        struct json_object *value = NULL;
        good = json_object_object_get_ex(receipt, "status", &value) &&
               json_object_is_type(value, json_type_string) &&
               json_object_get_string_len(value) == 9 && !strcmp(json_object_get_string(value), "installed");
        json_object_put(receipt);
    }
    closedir(scan);
    return good || refuse("an administrator install is pending or unknown; inspect it before proceeding");
}

static int add(struct json_object *object, const char *key, struct json_object *value)
{
    if (!value) return 0;
    if (json_object_object_add(object, key, value) == 0) return 1;
    json_object_put(value);
    return 0;
}

static struct json_object *receipt(const struct package *info, const char *status,
                                   const char *previous, int *code)
{
    struct json_object *object = json_object_new_object();
    if (object && add(object, "package", json_object_new_string(PACKAGE)) &&
        add(object, "ubuntu", json_object_new_string(info->series)) &&
        add(object, "architecture", json_object_new_string(info->architecture)) &&
        add(object, "version", json_object_new_string(info->version)) &&
        add(object, "sha256", json_object_new_string(info->sha256)) &&
        add(object, "status", json_object_new_string(status)) &&
        (!previous || (*previous ? add(object, "previous_version", json_object_new_string(previous)) :
                       json_object_object_add(object, "previous_version", NULL) == 0)) &&
        (!code || add(object, "installer_exit", json_object_new_int(*code)))) return object;
    json_object_put(object);
    return NULL;
}

static int write_receipt(int directory, const char *name, struct json_object *object)
{
    if (!object) return refuse("cannot generate administrator receipt");
    const char *text = json_object_to_json_string_ext(object, JSON_C_TO_STRING_SPACED);
    if (!text) return refuse("cannot encode administrator receipt");
    int fd = openat(directory, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return errno == EEXIST
        ? refuse("receipt exists; inspect the previous result instead of replaying")
        : refuse("cannot create administrator receipt");
    int ok = write_all(fd, text, strlen(text)) && write_all(fd, "\n", 1) && fsync(fd) == 0;
    if (close(fd)) ok = 0;
    return ok || refuse("cannot persist administrator receipt");
}

static struct json_object *install_locked(int directory, char *path, const struct package *info)
{
    char previous[81], current[81], final[72], next[72];
    if (!settled_receipts(directory) || !installed(previous)) return NULL;
    char *const compare[] = {"/usr/bin/dpkg", "--compare-versions", (char *)info->version, "lt", previous, NULL};
    if (*previous && invoke(compare, NULL, 0) != 1) {
        refuse("downgrade or invalid comparison requires a separate administrator workflow");
        return NULL;
    }
    snprintf(final, sizeof final, "%s.json", info->sha256);
    snprintf(next, sizeof next, "%s.next", info->sha256);
    struct json_object *pending = receipt(info, "pending", previous, NULL);
    int reserved = write_receipt(directory, final, pending) && fsync(directory) == 0;
    json_object_put(pending);
    if (!reserved) return NULL;

    char *const args[] = {"/usr/bin/dpkg", "--refuse-downgrade", "--install", path, NULL};
    int code = invoke(args, NULL, 0);
    int confirmed = code == 0 && installed(current) && !strcmp(current, info->version);
    struct json_object *result = receipt(info, confirmed ? "installed" : "unknown", previous, &code);
    if (write_receipt(directory, next, result) && !renameat(directory, next, directory, final) &&
        fsync(directory) == 0) return result;
    json_object_put(result);
    refuse("cannot finalize administrator receipt; inspect the installation result");
    return NULL;
}

static struct json_object *apply(char *path, const struct package *info)
{
    if (mkdir(RECEIPTS, 0700) && errno != EEXIST) {
        refuse("cannot create administrator receipt directory");
        return NULL;
    }
    int directory = open(RECEIPTS, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (directory < 0 || fstat(directory, &st) || st.st_uid != 0 || (st.st_mode & 07777) != 0700) {
        if (directory >= 0) close(directory);
        refuse("unsafe receipt directory");
        return NULL;
    }
    int parent = open("/var/lib", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int durable = parent >= 0 && fsync(parent) == 0;
    if (parent >= 0) close(parent);
    if (!durable) {
        close(directory);
        refuse("cannot persist administrator receipt directory");
        return NULL;
    }
    int lock = openat(directory, ".lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    struct json_object *result = NULL;
    if (lock < 0 || fstat(lock, &st) || !S_ISREG(st.st_mode))
        refuse("unsafe administrator lock");
    else if (flock(lock, LOCK_EX | LOCK_NB))
        refuse("another administrator install is active");
    else
        result = install_locked(directory, path, info);
    if (lock >= 0) close(lock);
    close(directory);
    return result;
}

static void usage(FILE *stream)
{
    fputs("usage: dunlin-admin-install DEB --approve-sha256 SHA256 --ubuntu {18.04|24.04} [--apply]\n",
          stream);
}

int main(int argc, char **argv)
{
    struct package info = {0};
    const char *source = NULL;
    int install = 0, positional = 0, valid = 1;
    for (int i = 1; i < argc; ++i) {
        if (positional || argv[i][0] != '-') {
            if (source) valid = 0;
            source = argv[i];
        } else if (!strcmp(argv[i], "--")) {
            positional = 1;
        } else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(stdout);
            return 0;
        } else if (!strcmp(argv[i], "--apply")) {
            install = 1;
        } else if (!strcmp(argv[i], "--ubuntu") && i + 1 < argc) {
            info.series = argv[++i];
        } else if (!strncmp(argv[i], "--ubuntu=", sizeof "--ubuntu=" - 1)) {
            info.series = argv[i] + sizeof "--ubuntu=" - 1;
        } else if (!strcmp(argv[i], "--approve-sha256") && i + 1 < argc) {
            info.sha256 = argv[++i];
        } else if (!strncmp(argv[i], "--approve-sha256=", sizeof "--approve-sha256=" - 1)) {
            info.sha256 = argv[i] + sizeof "--approve-sha256=" - 1;
        } else {
            valid = 0;
        }
    }
    if (!valid || !source || !valid_series(info.series) || !info.sha256 ||
        strlen(info.sha256) != 64 || strspn(info.sha256, "0123456789abcdef") != 64) {
        usage(stderr);
        return 2;
    }
    if (install && geteuid() != 0) {
        refuse("--apply requires an administrator invoking the host adapter directly");
        return 2;
    }

    umask(077);
    char staging[] = "/var/tmp/dunlin-admin-XXXXXX";
    if (!mkdtemp(staging)) {
        refuse("cannot create private staging directory");
        return 1;
    }
    char path[sizeof staging + sizeof "/approved.deb"];
    snprintf(path, sizeof path, "%s/approved.deb", staging);
    struct json_object *result = NULL;
    if (stage_package(source, path, info.sha256) && inspect(path, &info))
        result = install ? apply(path, &info) : receipt(&info, "verified-only", NULL, NULL);
    unlink(path);
    rmdir(staging);
    if (!result) return 1;
    struct json_object *status = NULL;
    json_object_object_get_ex(result, "status", &status);
    int unknown = !strcmp(json_object_get_string(status), "unknown");
    puts(json_object_to_json_string_ext(result, JSON_C_TO_STRING_SPACED));
    json_object_put(result);
    return unknown;
}
