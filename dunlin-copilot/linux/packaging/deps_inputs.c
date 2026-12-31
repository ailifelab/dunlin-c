#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/json.h"
#include <json-c/json.h>
#include <openssl/evp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { hex_size = 64, patch_limit = 1024 * 1024 };

static const char *field(struct json_object *object, const char *key) {
    struct json_object *value;
    if (!object || !json_object_object_get_ex(object, key, &value) ||
        !json_object_is_type(value, json_type_string)) return NULL;
    const char *text = json_object_get_string(value);
    return strlen(text) == (size_t)json_object_get_string_len(value) ? text : NULL;
}

static bool checksum(const char *hex) {
    return hex && strlen(hex) == hex_size && strspn(hex, "0123456789abcdef") == hex_size;
}

static bool digest_matches(const unsigned char *digest, unsigned length, const char *hex) {
    if (length != hex_size / 2 || !checksum(hex)) return false;
    const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < length; ++i) {
        if (hex[2 * i] != digits[digest[i] >> 4] || hex[2 * i + 1] != digits[digest[i] & 15])
            return false;
    }
    return true;
}

static bool verify_archive(const char *algorithm, const char *hex, const char *path) {
    const EVP_MD *md = NULL;
    if (strcmp(algorithm, "sha256") == 0) md = EVP_sha256();
    if (strcmp(algorithm, "sha3_256") == 0) md = EVP_sha3_256();
    if (!md || !checksum(hex)) return false;
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    unsigned char buffer[32768], digest[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    bool ok = ctx && EVP_DigestInit_ex(ctx, md, NULL) == 1;
    size_t count;
    while (ok && (count = fread(buffer, 1, sizeof buffer, file)) != 0)
        ok = EVP_DigestUpdate(ctx, buffer, count) == 1;
    ok = ok && !ferror(file) && EVP_DigestFinal_ex(ctx, digest, &length) == 1 &&
         digest_matches(digest, length, hex);
    EVP_MD_CTX_free(ctx);
    if (fclose(file) != 0) ok = false;
    return ok;
}

static bool package_pin(struct json_object *entry, const char *name, const char *algorithm) {
    const char *version = field(entry, "version");
    const char *url = field(entry, "url");
    const char *hex = field(entry, algorithm);
    const char *slash = url ? strrchr(url, '/') : NULL;
    const char *filename = slash ? slash + 1 : NULL;
    const char token[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-";
    if (!version || !*version || strspn(version, token) != strlen(version) ||
        !url || strncmp(url, "https://", 8) != 0 || strpbrk(url, " \t\n\r?#") ||
        !slash || slash <= url + 8 || !*filename || filename[0] == '.' ||
        strspn(filename, token) != strlen(filename) || !checksum(hex)) return false;
    return printf("%s\t%s\t%s\t%s\t%s\n", name, version, url, algorithm, hex) > 0;
}

static struct json_object *named_pin(struct json_object *array, const char *name) {
    if (!json_object_is_type(array, json_type_array)) return NULL;
    struct json_object *match = NULL;
    for (size_t i = 0; i < (size_t)json_object_array_length(array); ++i) {
        struct json_object *item = json_object_array_get_idx(array, i);
        const char *key = field(item, "name");
        if (key && strcmp(key, name) == 0) {
            if (match) return NULL;
            match = item;
        }
    }
    return match;
}

static char *read_source(const char *path);

static struct json_object *read_json(const char *path) {
    char *input = read_source(path);
    struct json_object *parsed = input ? dunlin_json_parse(input, strlen(input)) : NULL;
    free(input);
    return parsed;
}

static bool write_plan(const char *sqlite_path, const char *native_path, const char *curl_path) {
    struct json_object *sqlite = read_json(sqlite_path);
    struct json_object *native = read_json(native_path);
    struct json_object *curl = read_json(curl_path);
    struct json_object *array = NULL;
    bool ok = native && json_object_object_get_ex(native, "dependencies", &array) &&
        package_pin(sqlite, "sqlite", "sha3_256") &&
        package_pin(named_pin(array, "json-c"), "json-c", "sha256") &&
        package_pin(curl, "curl", "sha256") &&
        package_pin(named_pin(array, "openssl"), "openssl", "sha256") &&
        fflush(stdout) == 0;
    json_object_put(sqlite);
    json_object_put(native);
    json_object_put(curl);
    return ok;
}

static char *read_source(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    char *source = malloc(patch_limit + 1);
    size_t count = source ? fread(source, 1, patch_limit + 1, file) : 0;
    bool ok = count > 0 && count <= patch_limit && !ferror(file) && !memchr(source, 0, count);
    if (fclose(file) != 0) ok = false;
    if (!ok) {
        free(source);
        return NULL;
    }
    source[count] = '\0';
    return source;
}

static bool source_digest(const char *source, size_t size, const char *hex) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    return EVP_Digest(source, size, digest, &length, EVP_sha256(), NULL) == 1 &&
           digest_matches(digest, length, hex);
}

static bool patch_source(char **bytes, struct json_object *step) {
    const char *before = field(step, "original_sha256"), *after = field(step, "patched_sha256");
    const char *old = field(step, "old"), *replacement = field(step, "new");
    const char *source = *bytes;
    if (!source || !checksum(before) || !checksum(after) || !old || !*old || !replacement ||
        strlen(replacement) > patch_limit) return false;
    if (source_digest(source, strlen(source), after)) return true;
    if (!source_digest(source, strlen(source), before)) return false;
    const char *position = strstr(source, old);
    if (!position || strstr(position + strlen(old), old)) return false;
    size_t offset = (size_t)(position - source);
    size_t replacement_size = strlen(replacement);
    size_t old_size = strlen(old);
    size_t size = strlen(source) - old_size + replacement_size;
    if (size > patch_limit) return false;
    char *patched = malloc(size + 1);
    if (!patched) return false;
    memcpy(patched, source, offset);
    memcpy(patched + offset, replacement, replacement_size);
    strcpy(patched + offset + replacement_size, source + offset + old_size);

    if (!source_digest(patched, size, after)) {
        free(patched);
        return false;
    }
    free(*bytes);
    *bytes = patched;
    return true;
}

static bool patch_json_c(const char *spec, const char *path) {
    struct json_object *patch = read_json(spec);
    struct json_object *ownership = NULL;
    if (patch) json_object_object_get_ex(patch, "root_ownership", &ownership);
    const char *intermediate = field(patch, "patched_sha256");
    const char *previous = field(ownership, "original_sha256");
    const char *after = field(ownership, "patched_sha256");
    char *source = read_source(path);
    bool ok = false;
    if (source && checksum(intermediate) && checksum(previous) &&
        !strcmp(intermediate, previous) && checksum(after)) {
        if (source_digest(source, strlen(source), after)) ok = true;
        else if (patch_source(&source, patch) && patch_source(&source, ownership)) {
            /* 两阶段摘要都通过后才写入本轮私有构建源目录。 */
            size_t size = strlen(source);
            FILE *file = fopen(path, "wb");
            if (file) {
                ok = fwrite(source, 1, size, file) == size;
                if (fclose(file) != 0) ok = false;
            }
        }
    }
    free(source);
    json_object_put(patch);
    return ok;
}

int main(int argc, char **argv) {
    if (argc == 5 && strcmp(argv[1], "plan") == 0) {
        if (write_plan(argv[2], argv[3], argv[4])) return 0;
        fputs("Invalid dependency pin set\n", stderr);
    } else if (argc == 5 && strcmp(argv[1], "verify") == 0) {
        if (verify_archive(argv[2], argv[3], argv[4])) return 0;
        fprintf(stderr, "Dependency checksum mismatch or unreadable input: %s\n", argv[4]);
    } else if (argc == 4 && strcmp(argv[1], "patch") == 0) {
        if (patch_json_c(argv[2], argv[3])) return 0;
        fprintf(stderr, "json-c patch input/output does not match pinned source: %s\n", argv[3]);
    } else {
        fputs("usage: deps-inputs plan SQLITE NATIVE CURL | verify ALGORITHM DIGEST ARCHIVE | patch SPEC SOURCE\n", stderr);
        return 2;
    }
    return 1;
}
