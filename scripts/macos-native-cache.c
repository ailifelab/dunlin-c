#include "macos-build-files.h"

#include <CoreFoundation/CoreFoundation.h>
#include <limits.h>
#include <sqlite3.h>

static bool bind_text(sqlite3_stmt *query, int index, const char *text) {
    return sqlite3_bind_text(query, index, text, -1, SQLITE_TRANSIENT) == SQLITE_OK;
}

static bool column_matches(sqlite3_stmt *query, int index, const char *expected) {
    const char *text = (const char *)sqlite3_column_text(query, index);
    return text && (size_t)sqlite3_column_bytes(query, index) == strlen(expected) &&
           strcmp(text, expected) == 0;
}

static int read_manifest(int prefix, char bytes[json_limit + 1]) {
    struct stat info;
    if (fstatat(prefix, "manifest.json", &info, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT ? missing : invalid;
    int fd = open_file(prefix, "manifest.json");
    if (fd < 0) return invalid;
    size_t length = 0;
    ssize_t count = 0;
    while (length < json_limit + 1 &&
           (count = read_retry(fd, bytes + length, json_limit + 1 - length)) > 0)
        length += (size_t)count;
    close(fd);
    if (count < 0 || length > json_limit || memchr(bytes, 0, length)) return invalid;
    CFStringRef utf8 = CFStringCreateWithBytes(NULL, (const UInt8 *)bytes, (CFIndex)length,
                                               kCFStringEncodingUTF8, false);
    if (!utf8) return invalid;
    CFRelease(utf8);
    bytes[length] = 0;
    // SQLite string functions interpret an escaped NUL as a terminator.
    for (size_t i = 0; i + 1 < length; ++i) {
        if (bytes[i] != '\\') continue;
        if (length - i >= 6 && memcmp(bytes + i, "\\u0000", 6) == 0) return invalid;
        ++i;
    }
    return 0;
}

struct key_field { const char *name; const char *value; };

static bool verify_key(sqlite3 *db, const char *manifest, const struct key_field *fields, size_t n) {
    sqlite3_stmt *query = NULL;
    const char *sql = "SELECT key,value,type FROM json_each(?1,'$.key')";
    bool ok = sqlite3_prepare_v2(db, sql, -1, &query, NULL) == SQLITE_OK &&
              bind_text(query, 1, manifest);
    size_t matched = 0;
    int step = SQLITE_ERROR;
    while (ok && (step = sqlite3_step(query)) == SQLITE_ROW) {
        size_t i = 0;
        while (i < n && !column_matches(query, 0, fields[i].name)) ++i;
        ok = i < n && !(matched & (1U << i)) && column_matches(query, 2, "text");
        if (ok && !column_matches(query, 1, fields[i].value)) {
            /* Only print trusted inputs. The manifest may be corrupt. */
            fprintf(stderr, "error: Native dependency cache %s mismatch (expected %s). "
                    "See dunlin-copilot/macos/README.md for cache recovery.\n",
                    fields[i].name, fields[i].value);
            ok = false;
        }
        if (ok) matched |= 1U << i;
    }
    sqlite3_finalize(query);
    return ok && step == SQLITE_DONE && matched == (1U << n) - 1;
}

static bool load_artifacts(sqlite3 *db, const char *manifest) {
    sqlite3_stmt *query = NULL;
    const char *shape = "SELECT json_valid(?1) AND json_type(?1)='object' AND json_type(?1,'$.key')='object' "
        "AND json_type(?1,'$.artifacts')='array' "
        "AND (SELECT count(*) FROM json_each(?1) WHERE key IN ('key','artifacts'))=2";
    bool ok = sqlite3_prepare_v2(db, shape, -1, &query, NULL) == SQLITE_OK &&
              bind_text(query, 1, manifest) && sqlite3_step(query) == SQLITE_ROW &&
              sqlite3_column_int(query, 0) == 1;
    sqlite3_finalize(query);
    if (!ok || sqlite3_exec(db, "CREATE TABLE artifacts(path TEXT PRIMARY KEY NOT NULL,"
                               "digest TEXT NOT NULL CHECK(length(digest)=64)) WITHOUT ROWID",
                               NULL, NULL, NULL) != SQLITE_OK)
        return false;
    const char *insert = "INSERT INTO artifacts SELECT "
        "CASE WHEN type='object' AND json_type(value,'$.path')='text' "
        "AND (SELECT count(*) FROM json_each(item.value))=2 THEN json_extract(value,'$.path') END,"
        "CASE WHEN type='object' AND json_type(value,'$.sha256')='text' "
        "THEN json_extract(value,'$.sha256') END FROM json_each(?1,'$.artifacts') AS item";
    ok = sqlite3_prepare_v2(db, insert, -1, &query, NULL) == SQLITE_OK &&
         bind_text(query, 1, manifest) && sqlite3_step(query) == SQLITE_DONE &&
         sqlite3_changes(db) > 0;
    sqlite3_finalize(query);
    return ok;
}

static bool verify_artifact(sqlite3_stmt *match, int dir, const char *name, const char *path) {
    char digest[65];
    bool ok = bind_text(match, 1, path) && sqlite3_step(match) == SQLITE_ROW &&
              file_digest(dir, name, digest) && column_matches(match, 0, digest) &&
              sqlite3_step(match) == SQLITE_DONE;
    sqlite3_reset(match);
    return ok;
}

static bool verify_directory(sqlite3_stmt *match, int dir, const char *path, unsigned depth) {
    if (depth > 16) return false;
    int copy = dup(dir);
    if (copy < 0) return false;
    DIR *directory = fdopendir(copy);
    if (!directory) {
        close(copy);
        return false;
    }
    bool ok = true;
    while (ok) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        char child[PATH_MAX];
        int length = snprintf(child, sizeof child, "%s/%s", path, name);
        struct stat info;
        if (length < 0 || (size_t)length >= sizeof child ||
            fstatat(dir, name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
            ok = false;
        } else if (S_ISDIR(info.st_mode)) {
            int sub = openat(dir, name, directory_flags);
            ok = sub >= 0 && verify_directory(match, sub, child, depth + 1);
            if (sub >= 0) close(sub);
        } else {
            ok = S_ISREG(info.st_mode) && verify_artifact(match, dir, name, child);
        }
    }
    closedir(directory);
    return ok;
}

static bool verify_inventory(sqlite3 *db, int prefix) {
    const char *anchors = "SELECT count(*) FROM artifacts WHERE path IN ("
        "'include/json-c/json.h','include/openssl/ssl.h','lib/libjson-c.a',"
        "'lib/libssl.a','lib/libcrypto.a','licenses/json-c.txt','licenses/openssl.txt')";
    sqlite3_stmt *query = NULL;
    bool ok = sqlite3_prepare_v2(db, anchors, -1, &query, NULL) == SQLITE_OK &&
              sqlite3_step(query) == SQLITE_ROW && sqlite3_column_int(query, 0) == 7;
    sqlite3_finalize(query);
    if (!ok) return false;

    const char *pop = "DELETE FROM artifacts WHERE path=?1 RETURNING digest";
    ok = sqlite3_prepare_v2(db, pop, -1, &query, NULL) == SQLITE_OK;
    const char *const folders[] = {"include", "lib", "licenses"};
    for (size_t i = 0; ok && i < sizeof folders / sizeof *folders; ++i) {
        int dir = openat(prefix, folders[i], directory_flags);
        ok = dir >= 0 && verify_directory(query, dir, folders[i], 0);
        if (dir >= 0) close(dir);
    }
    sqlite3_finalize(query);
    if (!ok) return false;

    ok = sqlite3_prepare_v2(db, "SELECT 1 FROM artifacts LIMIT 1", -1, &query, NULL) == SQLITE_OK &&
         sqlite3_step(query) == SQLITE_DONE;
    sqlite3_finalize(query);
    return ok;
}

static int verify_prefix(int prefix, const struct key_field *fields, size_t count) {
    char manifest[json_limit + 1];
    int status = read_manifest(prefix, manifest);
    if (status != 0) return status;
    sqlite3 *db = NULL;
    bool ok = sqlite3_open(":memory:", &db) == SQLITE_OK &&
              load_artifacts(db, manifest) && verify_key(db, manifest, fields, count) &&
              verify_inventory(db, prefix);
    sqlite3_close(db);
    return ok ? 0 : invalid;
}

int main(int argc, char **argv) {
    struct utsname host;
    if (argc != 4 || uname(&host) != 0 || strcmp(host.sysname, "Darwin") != 0 ||
        (strcmp(host.machine, "arm64") != 0 && strcmp(host.machine, "x86_64") != 0))
        return invalid;

    int root = open(argv[1], directory_flags);
    if (root < 0) return invalid;
    char pins[65], builder[65], patch[65], patcher[65];
    const struct key_field fields[] = {
        {"pins_sha256", pins}, {"builder_sha256", builder}, {"json_patch_sha256", patch},
        {"patcher_sha256", patcher}, {"arch", host.machine}, {"sdk", argv[2]}, {"compiler", argv[3]}
    };
    int result = invalid;
    if (file_digest(root, "vendor/native-macos/pins.json", pins) &&
        file_digest(root, "scripts/build-macos-deps.py", builder) &&
        file_digest(root, "vendor/native-macos/json-c-release-free.json", patch) &&
        file_digest(root, "scripts/patch-json-c.py", patcher)) {
        int build = openat(root, "build", directory_flags);
        int base = build < 0 ? -1 : openat(build, "native-deps", directory_flags);
        int prefix = base < 0 ? -1 : openat(base, "macos26", directory_flags);
        result = prefix < 0 ? (errno == ENOENT ? missing : invalid) :
            verify_prefix(prefix, fields, sizeof fields / sizeof *fields);
        if (prefix >= 0) close(prefix);
        if (base >= 0) close(base);
        if (build >= 0) close(build);
    }
    close(root);

    if (result == 0) {
        if (printf("%s/build/native-deps/macos26\n", argv[1]) < 0 || fflush(stdout) != 0)
            return invalid;
    } else {
        fprintf(stderr, "Native dependency cache %s: %s/build/native-deps/macos26\n",
                result == missing ? "missing" : "invalid", argv[1]);
    }
    return result;
}
