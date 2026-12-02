#ifndef DUNLIN_MACOS_BUILD_CACHE_H
#define DUNLIN_MACOS_BUILD_CACHE_H

#include "macos-build-files.h"

#include <CoreFoundation/CoreFoundation.h>
#include <json-c/json.h>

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
