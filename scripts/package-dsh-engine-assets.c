#define _POSIX_C_SOURCE 200809L
#include "dunlin/compact/json.h"

#include <fcntl.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    manifest_limit = 4 * 1024 * 1024,
    member_limit = 64 * 1024 * 1024,
    archive_limit = 128 * 1024 * 1024,
    count_limit = 16384,
    path_limit = 512
};

typedef struct json_object Json;

typedef struct {
    FILE *file;
    EVP_MD_CTX *hash;
    size_t size;
} Archive;

static const char *field(Json *object, const char *key) {
    Json *value;
    if (!json_object_is_type(object, json_type_object) ||
        !json_object_object_get_ex(object, key, &value) ||
        !json_object_is_type(value, json_type_string)) return NULL;
    const char *text = json_object_get_string(value);
    return strlen(text) == (size_t)json_object_get_string_len(value) ? text : NULL;
}

static bool canonical_path(const char *path) {
    if (!path || strlen(path) > path_limit || strchr(path, '\\')) return false;
    for (const char *part = path;;) {
        size_t n = strcspn(part, "/");
        if (!n || (n == 1 && part[0] == '.') ||
            (n == 2 && part[0] == '.' && part[1] == '.')) return false;
        if (!part[n]) return true;
        part += n + 1;
    }
}

static FILE *open_member(int root, const char *path, struct stat *info) {
    char scratch[path_limit + 1];
    strcpy(scratch, path);
    char *name = scratch;
    int parent = dup(root);
    if (parent < 0) return NULL;
    for (char *slash; (slash = strchr(name, '/')); name = slash + 1) {
        *slash = '\0';
        int child = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(parent);
        if (child < 0) return NULL;
        parent = child;
    }
    int file = openat(parent, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    close(parent);
    if (file < 0) return NULL;
    FILE *stream = NULL;
    if (!fstat(file, info) && S_ISREG(info->st_mode) && info->st_size >= 0)
        stream = fdopen(file, "rb");
    if (!stream) close(file);
    return stream;
}

static Json *read_manifest(int root) {
    struct stat info;
    FILE *file = open_member(root, "assets.json", &info);
    if (!file) return NULL;
    Json *manifest = NULL;
    if (info.st_size > 0 && info.st_size <= manifest_limit) {
        size_t size = (size_t)info.st_size;
        char *raw = malloc(size);
        if (raw && fread(raw, 1, size, file) == size && fgetc(file) == EOF && !ferror(file))
            manifest = dunlin_json_parse(raw, size);
        free(raw);
    }
    fclose(file);
    return manifest;
}

static bool append(Archive *out, const void *bytes, size_t size) {
    if (size > archive_limit - out->size) return false;
    out->size += size;
    return fwrite(bytes, 1, size, out->file) == size &&
           EVP_DigestUpdate(out->hash, bytes, size) == 1;
}

static bool record_length(Archive *out, size_t size) {
    unsigned char bytes[] = {size >> 24, size >> 16, size >> 8, size};
    return append(out, bytes, sizeof bytes);
}

static bool to_hex(const unsigned char *digest, unsigned size, char hex[65]) {
    if (size != 32) return false;
    for (size_t i = 0; i < size; ++i)
        snprintf(hex + 2 * i, 3, "%02x", (unsigned int)digest[i]);
    return true;
}

static bool finish_hash(EVP_MD_CTX *hash, char hex[65]) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned size = 0;
    return EVP_DigestFinal_ex(hash, digest, &size) == 1 && to_hex(digest, size, hex);
}

static bool write_member(Archive *out, int root, Json *row) {
    const char *path = field(row, "path");
    struct stat info;
    FILE *input = open_member(root, path, &info);
    if (!input) return false;
    Json *mode = NULL;
    json_object_object_get_ex(row, "executable", &mode);
    EVP_MD_CTX *hash = EVP_MD_CTX_new();
    bool ok = hash && info.st_size <= member_limit &&
              !!(info.st_mode & S_IXUSR) == json_object_get_boolean(mode) &&
              EVP_DigestInit_ex(hash, EVP_sha256(), NULL) == 1 &&
              record_length(out, (size_t)info.st_size);
    unsigned char buffer[32768];
    size_t remaining = (size_t)info.st_size;
    while (ok && remaining) {
        size_t chunk = remaining > sizeof buffer ? sizeof buffer : remaining;
        ok = fread(buffer, 1, chunk, input) == chunk && append(out, buffer, chunk) &&
             EVP_DigestUpdate(hash, buffer, chunk) == 1;
        remaining -= chunk;
    }
    char hex[65];
    ok = ok && fgetc(input) == EOF && !ferror(input) && finish_hash(hash, hex) &&
         strcmp(hex, field(row, "sha256")) == 0;
    EVP_MD_CTX_free(hash);
    if (fclose(input) != 0) ok = false;
    return ok;
}

static bool verify_members(int root, Json *files) {
    Json *seen = json_object_new_object();
    if (!seen) return false;
    bool ok = json_object_object_add(seen, "assets.json", NULL) == 0;
    for (size_t i = 0; ok && i < (size_t)json_object_array_length(files); ++i) {
        Json *row = json_object_array_get_idx(files, i);
        const char *path = field(row, "path"), *hex = field(row, "sha256");
        if (!canonical_path(path) || json_object_object_get_ex(seen, path, NULL) ||
            !hex || strlen(hex) != 64 || strspn(hex, "0123456789abcdef") != 64) {
            ok = false;
            break;
        }
        struct stat info;
        FILE *file = open_member(root, path, &info);
        ok = file && !fclose(file) && info.st_size <= member_limit &&
             json_object_object_add(seen, path, NULL) == 0;
        if (ok) {
            json_object_object_del(row, "executable");
            if (info.st_mode & S_IXUSR) {
                Json *enabled = json_object_new_boolean(true);
                ok = enabled && json_object_object_add(row, "executable", enabled) == 0;
                if (!ok) json_object_put(enabled);
            }
        }
    }
    json_object_put(seen);
    return ok;
}

/* Preserve the historical JSON encoder's ASCII escapes in signed bytes. */
static char *encode_manifest(Json *manifest) {
    const unsigned char *json = (const unsigned char *)json_object_to_json_string_ext(
        manifest, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
    if (!json) return NULL;
    char *result = malloc(manifest_limit);
    if (!result) return NULL;
    size_t length = 0;
    while (*json) {
        unsigned cp = *json++;
        if (cp < 0x7f) {
            if (length + 1 >= manifest_limit) break;
            result[length++] = (char)cp;
        } else {
            if (cp >= 0x80) {
                unsigned following = cp < 0xe0 ? 1 : cp < 0xf0 ? 2 : 3;
                cp &= 0x7f >> (following + 1);
                while (following--) cp = (cp << 6) | (*json++ & 0x3f);
            }
            size_t escaped = cp <= 0xffff ? 6 : 12;
            if (length + escaped >= manifest_limit) break;
            if (escaped == 6) snprintf(result + length, 7, "\\u%04x", cp);
            else {
                cp -= 0x10000;
                snprintf(result + length, 13, "\\u%04x\\u%04x", 0xd800 | ((cp >> 10) & 0x3ff),
                         0xdc00 | (cp & 0x3ff));
            }
            length += escaped;
        }
        if (!*json) {
            result[length] = '\0';
            return result;
        }
    }
    free(result);
    return NULL;
}

static bool write_archive(Archive *out, int root, Json *manifest, Json *files, char manifest_hash[65]) {
    const char magic[] = "DUNEAS1\n";
    char *encoded = encode_manifest(manifest);
    if (!encoded) return false;
    size_t length = strlen(encoded);
    EVP_MD_CTX *hash = EVP_MD_CTX_new();
    bool ok = hash && EVP_DigestInit_ex(hash, EVP_sha256(), NULL) == 1 &&
        EVP_DigestUpdate(hash, encoded, length) == 1 &&
        EVP_DigestUpdate(hash, "\n", 1) == 1 && finish_hash(hash, manifest_hash);
    EVP_MD_CTX_free(hash);

    ok = ok && append(out, magic, sizeof magic - 1) && record_length(out, length + 1) &&
         append(out, encoded, length) && append(out, "\n", 1);
    free(encoded);
    for (size_t i = 0; ok && i < (size_t)json_object_array_length(files); ++i)
        ok = write_member(out, root, json_object_array_get_idx(files, i));
    return ok;
}

static bool encode(int root, const char *target, Json *manifest, Json *files) {
    char *temporary = malloc(strlen(target) + sizeof ".XXXXXXXX");
    if (!temporary) return false;
    sprintf(temporary, "%s.XXXXXXXX", target);
    int fd = mkstemp(temporary);
    if (fd < 0) {
        free(temporary);
        return false;
    }
    FILE *stream = fdopen(fd, "wb");
    Archive out = {stream, EVP_MD_CTX_new(), 0};
    char digest[65], manifest_digest[65];
    bool ok = stream && out.hash && EVP_DigestInit_ex(out.hash, EVP_sha256(), NULL) == 1 &&
         write_archive(&out, root, manifest, files, manifest_digest) && finish_hash(out.hash, digest);
    EVP_MD_CTX_free(out.hash);
    mode_t mask = umask(0);
    umask(mask);
    if (ok && fchmod(fd, 0666 & ~mask) != 0) ok = false;
    if (stream) {
        if (fclose(stream) != 0) ok = false;
    } else close(fd);
    /* Publish in the target directory without replacing an existing archive. */
    ok = ok && link(temporary, target) == 0;
    unlink(temporary);
    free(temporary);
    if (ok) printf("{\"format\":\"dunlin.engine-files.v1\",\"digest\":\"%s\",\"manifestDigest\":\"%s\"}\n",
                   digest, manifest_digest);
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s ASSETS_DIRECTORY OUTPUT\n", argv[0]);
        return 2;
    }
    int root = open(argv[1], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    Json *manifest = root >= 0 ? read_manifest(root) : NULL;
    const char *protocol = field(manifest, "protocol");
    Json *files = NULL;
    bool ok = protocol && !strcmp(protocol, "dunlin.dsh.assets") &&
         json_object_object_get_ex(manifest, "files", &files) &&
         json_object_is_type(files, json_type_array) &&
         json_object_array_length(files) > 10 && json_object_array_length(files) <= count_limit &&
         verify_members(root, files) && encode(root, argv[2], manifest, files);
    json_object_put(manifest);
    if (root >= 0) close(root);
    if (!ok) fputs("Unable to package pinned DSH engine assets\n", stderr);
    return ok ? 0 : 1;
}
