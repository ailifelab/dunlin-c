#ifndef DUNLIN_MACOS_BUILD_CACHE_H
#define DUNLIN_MACOS_BUILD_CACHE_H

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

#endif
