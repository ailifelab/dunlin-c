#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

enum { invalid = 2, missing = 3, json_limit = 64 * 1024 };
static const int directory_flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
static const char pin_path[] = "vendor/native-macos/pcre2.json";
static const char producer_path[] = "scripts/build-macos-pcre2.py";

static int open_file(int directory, const char *name) {
    int fd = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    struct stat info;
    if (fd >= 0 && (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode))) {
        close(fd);
        return -1;
    }
    return fd;
}

static ssize_t read_retry(int fd, void *buffer, size_t size) {
    ssize_t count;
    do count = read(fd, buffer, size);
    while (count < 0 && errno == EINTR);
    return count;
}

static void hex_digest(const unsigned char *bytes, char result[65]) {
    const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < CC_SHA256_DIGEST_LENGTH; ++i) {
        result[2 * i] = digits[bytes[i] >> 4];
        result[2 * i + 1] = digits[bytes[i] & 15];
    }
    result[64] = '\0';
}

static bool file_digest(int directory, const char *name, char result[65]) {
    int fd = open_file(directory, name);
    if (fd < 0) return false;
    CC_SHA256_CTX context;
    CC_SHA256_Init(&context);
    unsigned char buffer[32768];
    ssize_t count;
    while ((count = read_retry(fd, buffer, sizeof buffer)) > 0)
        CC_SHA256_Update(&context, buffer, (CC_LONG)count);
    close(fd);
    if (count < 0) return false;
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(digest, &context);
    hex_digest(digest, result);
    return true;
}

static struct json_object *read_json(int directory, const char *name, char *hash) {
    int fd = open_file(directory, name);
    if (fd < 0) return NULL;
    char bytes[json_limit + 1];
    size_t length = 0;
    ssize_t count;
    while (length < sizeof bytes &&
           (count = read_retry(fd, bytes + length, sizeof bytes - length)) > 0)
        length += (size_t)count;
    close(fd);
    if (length == sizeof bytes || count < 0 || memchr(bytes, '\0', length)) return NULL;
    // json-c represents object keys as C strings. Reject a decoded NUL before
    // parsing so an object name cannot be mistaken for a shorter required key.
    for (size_t i = 0; i + 1 < length; ++i) {
        if (bytes[i] == '\\' && length - i >= 6 && memcmp(bytes + i, "\\u0000", 6) == 0)
            return NULL;
        if (bytes[i] == '\\') ++i;
    }

    bytes[length] = '\0';
    struct json_tokener *parser = json_tokener_new();
    if (!parser) return NULL;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    struct json_object *value = json_tokener_parse_ex(parser, bytes, (int)length + 1);
    bool ok = json_tokener_get_error(parser) == json_tokener_success &&
              json_object_is_type(value, json_type_object);
    json_tokener_free(parser);
    if (!ok) {
        json_object_put(value);
        return NULL;
    }
    if (hash) {
        unsigned char digest[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256(bytes, (CC_LONG)length, digest);
        hex_digest(digest, hash);
    }
    return value;
}

static struct json_object *member(struct json_object *object, const char *name) {
    struct json_object *value = NULL;
    return json_object_object_get_ex(object, name, &value) ? value : NULL;
}

static const char *string_member(struct json_object *object, const char *name) {
    struct json_object *value = member(object, name);
    return json_object_is_type(value, json_type_string) ? json_object_get_string(value) : NULL;
}

static bool string_matches(struct json_object *object, const char *name, const char *expected) {
    const char *value = string_member(object, name);
    return value && strcmp(value, expected) == 0;
}

static bool version_component(const char *value) {
    return value && value[0] >= '0' && value[0] <= '9' &&
           value[strspn(value, "0123456789.")] == '\0';
}

// Match json.dumps(..., sort_keys=True) with ensure_ascii and default separators.
static bool write_key_string(FILE *out, const char *value) {
    const char bom[] = "\xef\xbb\xbf";
    fputc('"', out);
    while (strncmp(value, bom, sizeof bom - 1) == 0) {
        fputs("\\ufeff", out);
        value += sizeof bom - 1;
    }
    CFStringRef string = CFStringCreateWithBytes(NULL, (const UInt8 *)value,
                                                 (CFIndex)strlen(value),
                                                 kCFStringEncodingUTF8, false);
    if (!string) return false;
    CFIndex length = CFStringGetLength(string);
    for (CFIndex i = 0; i < length; ++i) {
        UniChar ch = CFStringGetCharacterAtIndex(string, i);
        switch (ch) {
        case '"': fputs("\\\"", out); break;
        case '\\': fputs("\\\\", out); break;
        case '\b': fputs("\\b", out); break;
        case '\f': fputs("\\f", out); break;
        case '\n': fputs("\\n", out); break;
        case '\r': fputs("\\r", out); break;
        case '\t': fputs("\\t", out); break;
        default:
            if (ch < 0x20 || ch >= 0x7f) fprintf(out, "\\u%04x", (unsigned)ch);
            else fputc(ch, out);
        }
    }
    CFRelease(string);
    fputc('"', out);
    return !ferror(out);
}

struct key_field {
    const char *name;
    const char *value;
};

static bool derive_identity(const struct key_field *fields, size_t count, char identity[65]) {
    char *bytes = NULL;
    size_t length = 0;
    FILE *out = open_memstream(&bytes, &length);
    if (!out) return false;
    fputc('{', out);
    bool ok = true;
    for (size_t i = 0; i < count && ok; ++i) {
        fprintf(out, "%s\"%s\": ", i ? ", " : "", fields[i].name);
        ok = write_key_string(out, fields[i].value);
    }
    fputc('}', out);
    if (fclose(out) != 0) ok = false;
    if (ok) {
        unsigned char digest[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256(bytes, (CC_LONG)length, digest);
        hex_digest(digest, identity);
    }
    free(bytes);
    return ok;
}

// Python's strip() includes Unicode spaces; splitlines() uses only line separators.
static size_t tool_boundary(const char *text, bool line) {
    if (!*text) return 0;
    if (strchr("\r\n\v\f\x1c\x1d\x1e", *text)) return 1;
    if (strncmp(text, "\xc2\x85", 2) == 0) return 2;
    if (strncmp(text, "\xe2\x80\xa8", 3) == 0 ||
        strncmp(text, "\xe2\x80\xa9", 3) == 0) return 3;
    if (line) return 0;
    if (strchr(" \t\x1f", *text)) return 1;
    if (strncmp(text, "\xc2\xa0", 2) == 0) return 2;
    if (strncmp(text, "\xe2\x80", 2) == 0 &&
        ((unsigned char)text[2] >= 0x80 && (unsigned char)text[2] <= 0x8a)) return 3;
    if (strncmp(text, "\xe1\x9a\x80", 3) == 0 ||
        strncmp(text, "\xe2\x80\xaf", 3) == 0 ||
        strncmp(text, "\xe2\x81\x9f", 3) == 0 ||
        strncmp(text, "\xe3\x80\x80", 3) == 0) return 3;
    return 0;
}

static char *tool_value(char *text, bool first_line) {
    size_t width;
    while ((width = tool_boundary(text, false)) != 0) text += width;
    char *end = text;
    for (char *next = text; *next;) {
        width = tool_boundary(next, false);
        if (width) next += width;
        else end = ++next;
    }
    *end = '\0';
    if (first_line) {
        char *newline = text;
        while (*newline && !tool_boundary(newline, true)) ++newline;
        *newline = '\0';
    }
    return *text ? text : NULL;
}

static bool directory_entries(int fd, const char *const *names, size_t count, bool exact) {
    int copy = dup(fd);
    if (copy < 0) return false;
    DIR *directory = fdopendir(copy);
    if (!directory) {
        close(copy);
        return false;
    }
    size_t seen = 0;
    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry) {
            ok = errno == 0 && seen == count;
            break;
        }
        const char *name = entry->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        size_t i = 0;
        while (i < count && strcmp(name, names[i]) != 0) ++i;
        if (i == count && exact) {
            ok = false;
            break;
        }
        if (i < count) ++seen;
    }
    closedir(directory);
    return ok;
}

static bool verify_prefix(int prefix, struct json_object *pin,
                          const struct key_field *fields, size_t count) {
    struct json_object *manifest = read_json(prefix, "manifest.json", NULL);
    if (!manifest) return false;
    struct json_object *key = member(manifest, "key");
    struct json_object *artifacts = member(manifest, "artifacts");
    bool ok = json_object_is_type(key, json_type_object) &&
              (size_t)json_object_object_length(key) == count &&
              json_object_equal(member(manifest, "pin"), pin) &&
              json_object_is_type(artifacts, json_type_array) &&
              json_object_array_length(artifacts) == 3;
    for (size_t i = 0; ok && i < count; ++i)
        ok = string_matches(key, fields[i].name, fields[i].value);

    int include = -1;
    int lib = -1;
    if (ok) {
        include = openat(prefix, "include", directory_flags);
        lib = openat(prefix, "lib", directory_flags);
        const char *const entries[] = {"LICENSE", "manifest.json", "include", "lib"};
        const char *const headers[] = {"pcre2.h"};
        const char *const libraries[] = {"libpcre2-8.a"};
        ok = include >= 0 && lib >= 0 && directory_entries(prefix, entries, 4, true) &&
             directory_entries(include, headers, 1, true) &&
             directory_entries(lib, libraries, 1, true);
    }
    const struct { int dir; const char *path; const char *name; } expected[] = {
        {prefix, "LICENSE", "LICENSE"},
        {include, "include/pcre2.h", "pcre2.h"},
        {lib, "lib/libpcre2-8.a", "libpcre2-8.a"}
    };
    for (size_t i = 0; ok && i < sizeof expected / sizeof *expected; ++i) {
        char digest[65];
        struct json_object *artifact = json_object_array_get_idx(artifacts, i);
        ok = string_matches(artifact, "path", expected[i].path) &&
             file_digest(expected[i].dir, expected[i].name, digest) &&
             string_matches(artifact, "sha256", digest);
    }
    if (lib >= 0) close(lib);
    if (include >= 0) close(include);
    json_object_put(manifest);
    return ok;
}

static int find_prefix(int root, const char *root_path, const char *name,
                       struct json_object *pin, const struct key_field *fields, size_t count) {
    int build = openat(root, "build", directory_flags);
    if (build < 0) return errno == ENOENT ? missing : invalid;
    int base = openat(build, "native-deps", directory_flags);
    int error = errno;
    close(build);
    if (base < 0) return error == ENOENT ? missing : invalid;
    int prefix = openat(base, name, directory_flags);
    error = errno;
    // Darwin volumes can resolve a differently cased directory name.
    bool exact_name = prefix >= 0 && directory_entries(base, &name, 1, false);
    close(base);
    if (prefix < 0) return error == ENOENT ? missing : invalid;
    bool ok = exact_name && verify_prefix(prefix, pin, fields, count);
    close(prefix);
    if (!ok) return invalid;
    return printf("%s/build/native-deps/%s\n", root_path, name) < 0 || fflush(stdout) != 0
           ? invalid : 0;
}

int main(int argc, char **argv) {
    struct utsname host;
    if (argc != 7 || uname(&host) != 0 || strcmp(host.sysname, "Darwin") != 0 ||
        (strcmp(host.machine, "arm64") != 0 && strcmp(host.machine, "x86_64") != 0)) {
        fputs("PCRE2 cache verifier requires a Darwin toolchain and repository root\n", stderr);
        return invalid;
    }

    int root = open(argv[1], directory_flags);
    if (root < 0) {
        perror("PCRE2 repository root");
        return invalid;
    }
    char pin_hash[65], builder_hash[65], identity[65];
    struct json_object *pin = read_json(root, pin_path, pin_hash);
    const char *version = string_member(pin, "version");
    const char *deployment = string_member(pin, "deployment");
    char *sdk = tool_value(argv[2], false);
    char *sdk_arg = tool_value(argv[3], false);
    char *sdk_path = sdk_arg ? realpath(sdk_arg, NULL) : NULL;
    char *clang = tool_value(argv[4], false);
    char *compiler = tool_value(argv[5], true);
    char *cmake = tool_value(argv[6], true);
    const struct key_field fields[] = {
        {"arch", host.machine},
        {"builder_sha256", builder_hash},
        {"clang", clang},
        {"cmake", cmake},
        {"compiler", compiler},
        {"pin_sha256", pin_hash},
        {"sdk", sdk},
        {"sdk_path", sdk_path}
    };
    size_t count = sizeof fields / sizeof *fields;
    int result = invalid;
    if (string_matches(pin, "name", "pcre2") && version_component(version) &&
        version_component(deployment) && sdk && sdk_path && clang && compiler && cmake &&
        file_digest(root, producer_path, builder_hash) &&
        derive_identity(fields, count, identity)) {
        char name[128];
        int length = snprintf(name, sizeof name, "pcre2-%s-macos%s-%s-%.16s",
                              version, deployment, host.machine, identity);
        if (length > 0 && (size_t)length < sizeof name) {
            result = find_prefix(root, argv[1], name, pin, fields, count);
            if (result != 0)
                fprintf(stderr, "PCRE2 cache %s: %s/build/native-deps/%s\n",
                        result == missing ? "missing" : "invalid", argv[1], name);
        }
    } else {
        fputs("Invalid PCRE2 pin, producer or toolchain inputs\n", stderr);
    }
    free(sdk_path);
    json_object_put(pin);
    close(root);
    return result;
}
