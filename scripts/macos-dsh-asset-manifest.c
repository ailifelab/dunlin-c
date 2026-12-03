#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <copyfile.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <limits.h>
#include <sqlite3.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

// Python's ensure_ascii=True escapes UTF-16 code units, including both
// surrogates of supplementary characters. Darwin filenames use UTF-8.
static bool json_string(FILE *out, const char *value) {
    // CoreFoundation drops a leading UTF-8 BOM. In a filename it is data.
    size_t leading_boms = 0;
    while (strncmp(value, "\xef\xbb\xbf", 3) == 0) {
        ++leading_boms;
        value += 3;
    }
    size_t bytes = strlen(value);
    if (bytes >= PATH_MAX) return false;
    CFStringRef string = CFStringCreateWithBytes(NULL, (const UInt8 *)value, (CFIndex)bytes,
                                                kCFStringEncodingUTF8, false);
    if (!string) return false;
    UniChar chars[PATH_MAX];
    CFIndex length = CFStringGetLength(string);
    CFStringGetCharacters(string, CFRangeMake(0, length), chars);
    CFRelease(string);
    fputc('"', out);
    for (size_t i = 0; i < leading_boms; ++i) fputs("\\ufeff", out);
    for (CFIndex i = 0; i < length; ++i) {
        switch (chars[i]) {
        case '"': fputs("\\\"", out); break;
        case '\\': fputs("\\\\", out); break;
        case '\b': fputs("\\b", out); break;
        case '\f': fputs("\\f", out); break;
        case '\n': fputs("\\n", out); break;
        case '\r': fputs("\\r", out); break;
        case '\t': fputs("\\t", out); break;
        default:
            if (chars[i] < 0x20 || chars[i] >= 0x7f)
                fprintf(out, "\\u%04x", (unsigned)chars[i]);
            else
                fputc(chars[i], out);
        }
    }
    fputc('"', out);
    return !ferror(out);
}

static bool same_file(const struct stat *left, const struct stat *right) {
    return left->st_dev == right->st_dev && left->st_ino == right->st_ino;
}

static ssize_t read_retry(int fd, void *buffer, size_t size) {
    ssize_t count;
    do count = read(fd, buffer, size);
    while (count < 0 && errno == EINTR);
    return count;
}

static bool file_digest(const FTSENT *entry, unsigned char digest[CC_SHA256_DIGEST_LENGTH]) {
    int fd = open(entry->fts_accpath, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat info;
    bool ok = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
        same_file(&info, entry->fts_statp);
    if (ok) {
        CC_SHA256_CTX context;
        CC_SHA256_Init(&context);
        unsigned char buffer[32768];
        off_t remaining = info.st_size;
        while (remaining > 0) {
            size_t wanted = remaining < (off_t)sizeof buffer ? (size_t)remaining : sizeof buffer;
            ssize_t count = read_retry(fd, buffer, wanted);
            if (count <= 0) break;
            CC_SHA256_Update(&context, buffer, (CC_LONG)count);
            remaining -= count;
        }
        ok = remaining == 0 && read_retry(fd, buffer, 1) == 0;
        if (ok) CC_SHA256_Final(digest, &context);
    }
    return close(fd) == 0 && ok;
}

static int compare_name(const FTSENT **left, const FTSENT **right) {
    // Pathlib compares component tuples. Sorting each directory before
    // descending gives that order, even for a/x versus a-z.
    return strcmp((*left)->fts_name, (*right)->fts_name);
}

static bool write_inventory(FILE *out, char *root, const struct stat *temporary) {
    char *paths[] = {root, NULL};
    FTS *tree = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, compare_name);
    if (!tree) return false;
    FTSENT *entry = fts_read(tree);
    bool ok = entry && entry->fts_info == FTS_D;
    if (!ok) fprintf(stderr, "Invalid DSH asset root: %s\n", root);
    size_t prefix = strlen(root);
    while (prefix > 0 && root[prefix - 1] == '/') --prefix;
    ++prefix;

    bool first = true;
    while (ok) {
        errno = 0;
        entry = fts_read(tree);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        if (entry->fts_info == FTS_D || entry->fts_info == FTS_DP) continue;
        // Assembly copies files into an owned tree. Reject links (including
        // directory links) and special files rather than publishing aliases.
        if (entry->fts_info != FTS_F) {
            fprintf(stderr, "Unsupported or unreadable DSH asset: %s\n", entry->fts_path);
            ok = false;
            break;
        }
        if (!strcmp(entry->fts_name, "assets.json") || !strcmp(entry->fts_name, ".DS_Store") ||
            same_file(entry->fts_statp, temporary)) continue;
        if (entry->fts_pathlen <= prefix || entry->fts_path[prefix - 1] != '/') {
            fprintf(stderr, "Invalid DSH asset path: %s\n", entry->fts_path);
            ok = false;
            break;
        }
        const char *relative = entry->fts_path + prefix;
        unsigned char digest[CC_SHA256_DIGEST_LENGTH];
        if (!file_digest(entry, digest)) {
            fprintf(stderr, "Unable to hash DSH asset: %s\n", entry->fts_path);
            ok = false;
            break;
        }
        fputs(first ? "\n" : ",\n", out);
        fputs("    {\n      \"path\": ", out);
        if (!json_string(out, relative)) {
            fprintf(stderr, "Unable to encode DSH asset path: %s\n", entry->fts_path);
            ok = false;
            break;
        }
        fputs(",\n      \"sha256\": \"", out);
        for (size_t i = 0; i < sizeof digest; ++i) fprintf(out, "%02x", (unsigned)digest[i]);
        fputs("\"\n    }", out);
        first = false;
        ok = !ferror(out);
    }
    if (fts_close(tree)) ok = false;
    return ok && fputs(first ? "]\n}\n" : "\n  ]\n}\n", out) != EOF;
}

static bool write_manifest(FILE *out, char *root, char **identity, const struct stat *temporary) {
    fputs("{\n  \"protocol\": \"dunlin.dsh.assets\",\n  \"commit\": ", out);
    if (!json_string(out, identity[0])) return false;
    fputs(",\n  \"compiler\": ", out);
    if (!json_string(out, identity[1])) return false;
    fputs(",\n  \"node\": ", out);
    if (!json_string(out, identity[2])) return false;
    fputs(",\n  \"files\": [", out);
    return write_inventory(out, root, temporary);
}

static bool temporary_path(const char *root, const char *output, char path[PATH_MAX]) {
    size_t root_length = strlen(root);
    while (root_length && root[root_length - 1] == '/') --root_length;
    if (!root_length || root_length >= PATH_MAX) return false;
    const char *location = output;
    const char *name = strrchr(output, '/') + 1;
    if (!strncmp(root, output, root_length) && output[root_length] == '/') {
        // An interrupted write must leave its temporary file outside the
        // asset tree so a subsequent build will not ship it.
        location = root;
        name = root + root_length;
        while (name > root && name[-1] != '/') --name;
    }
    size_t directory_length = (size_t)(name - location);
    if (!directory_length || directory_length >= PATH_MAX) return false;
    int length = snprintf(path, PATH_MAX, "%.*s.dunlin-dsh-manifest.XXXXXXXX",
                          (int)directory_length, location);
    return length >= 0 && length < PATH_MAX;
}

static int publish(const char *stage, const char *target, bool web_cache) {
    if (stage[0] != '/' || target[0] != '/') return 2;
    const char *name = strrchr(target, '/') + 1;
    if (web_cache ? strcmp(name, "dsh-web-toolchain-v2") != 0 :
        strcmp(name, "extension-assets") && strcmp(name, "ExtensionAssets")) return 2;
    struct stat staged, existing, manifest;
    int directory = open(stage, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    bool ready = directory >= 0 && fstat(directory, &staged) == 0 &&
        fstatat(directory, web_cache ? "package-lock.json" : "assets.json",
                &manifest, AT_SYMLINK_NOFOLLOW) == 0 &&
        S_ISREG(manifest.st_mode) && manifest.st_size > 0;
    if (directory >= 0) close(directory);
    if (!ready) {
        fprintf(stderr, "Incomplete staged DSH assets: %s\n", stage);
        return 1;
    }
    unsigned flags = RENAME_EXCL;
    if (lstat(target, &existing) == 0) {
        if (!S_ISDIR(existing.st_mode) || same_file(&staged, &existing)) {
            fprintf(stderr, "Invalid DSH asset destination: %s\n", target);
            return 1;
        }
        flags = RENAME_SWAP;
    } else if (errno != ENOENT) {
        perror(target);
        return 1;
    }
    if (renameatx_np(AT_FDCWD, stage, AT_FDCWD, target, flags) == 0) return 0;
    perror(target);
    return 1;
}

static char *read_package_json(int directory, const char *name) {
    int fd = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat info;
    char *json = NULL;
    if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0 && info.st_size <= 1024 * 1024) {
        size_t size = (size_t)info.st_size;
        json = malloc(size + 1);
        if (json) {
            size_t offset = 0;
            ssize_t count;
            while (offset < size && (count = read_retry(fd, json + offset, size - offset)) > 0)
                offset += (size_t)count;
            if (offset != size || read_retry(fd, json + offset, 1) != 0 || memchr(json, 0, size)) {
                free(json);
                json = NULL;
            } else json[size] = 0;
        }
    }
    close(fd);
    if (!json) errno = EINVAL;
    return json;
}

static const int notice_directory_flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

static int open_package(int web, const char *relative, char label[PATH_MAX]) {
    if (strncmp(relative, "node_modules/", 13) != 0 || strlen(relative) >= PATH_MAX) {
        errno = EINVAL;
        return -1;
    }
    char path[PATH_MAX];
    strcpy(path, relative);
    char *cursor = path;
    size_t used = 0;
    int directory = dup(web);
    while (directory >= 0 && cursor) {
        const char *part = strsep(&cursor, "/");
        if (!*part || !strcmp(part, ".") || !strcmp(part, "..")) {
            close(directory);
            errno = EINVAL;
            return -1;
        }
        if (strcmp(part, "node_modules") || !cursor) {
            int written = snprintf(label + used, PATH_MAX - used, "%s%s", used ? "__" : "", part);
            if (written < 0 || (size_t)written >= PATH_MAX - used) {
                close(directory);
                errno = ENAMETOOLONG;
                return -1;
            }
            used += (size_t)written;
        }
        int next = openat(directory, part, notice_directory_flags);
        int error = errno;
        close(directory);
        directory = next;
        errno = error;
    }
    return directory;
}

static bool installed_version(sqlite3_stmt *query, const char *json, const char *version) {
    bool ok = sqlite3_bind_text(query, 1, json, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_step(query) == SQLITE_ROW;
    if (ok) {
        const unsigned char *text = sqlite3_column_text(query, 0);
        ok = text && strlen(version) == (size_t)sqlite3_column_bytes(query, 0) &&
             !strcmp((const char *)text, version);
    }
    sqlite3_reset(query);
    return ok;
}

static bool notice_name(const char *name) {
    return !strncasecmp(name, "license", 7) || !strncasecmp(name, "licence", 7) ||
        !strncasecmp(name, "copying", 7) || !strncasecmp(name, "notice", 6);
}

static bool copy_notice(int package, const char *name, int notices, const char *output) {
    int source = openat(package, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (source < 0) return false;
    struct stat info;
    int destination = fstat(source, &info) == 0 && S_ISREG(info.st_mode) ?
        openat(notices, output, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666) : -1;
    bool ok = destination >= 0 && fcopyfile(source, destination, NULL, COPYFILE_DATA) == 0;
    if (destination >= 0 && close(destination) != 0) ok = false;
    close(source);
    return ok;
}

static bool copy_canvas_tree(int source, int destination, unsigned depth, bool *has_file) {
    if (depth > 16) return false;
    int copy = dup(source);
    if (copy < 0) return false;
    DIR *entries = fdopendir(copy);
    if (!entries) {
        close(copy);
        return false;
    }
    bool ok = true;
    while (ok) {
        errno = 0;
        struct dirent *entry = readdir(entries);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") || !strcmp(name, ".DS_Store")) continue;
        struct stat info;
        if (fstatat(source, name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
            ok = false;
        } else if (S_ISDIR(info.st_mode)) {
            int child = openat(source, name, notice_directory_flags);
            int output = child >= 0 && mkdirat(destination, name, 0777) == 0 ?
                openat(destination, name, notice_directory_flags) : -1;
            ok = output >= 0 && copy_canvas_tree(child, output, depth + 1, has_file);
            if (output >= 0) close(output);
            if (child >= 0) close(child);
        } else {
            ok = S_ISREG(info.st_mode) && copy_notice(source, name, destination, name);
            if (ok) *has_file = true;
        }
    }
    closedir(entries);
    return ok;
}

static bool canvas_identity(const char *pin, const char *lock, const char *package, const char *notice) {
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(notice, (CC_LONG)strlen(notice), digest);
    char hex[CC_SHA256_DIGEST_LENGTH * 2 + 1];
    for (size_t i = 0; i < sizeof digest; ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);

    sqlite3 *db = NULL;
    sqlite3_stmt *query = NULL;
    const char *sql =
        "SELECT 1 WHERE json_valid(?1) AND json_valid(?2) AND json_valid(?3) "
        "AND json_extract(?1,'$.package')='@tldraw/assets' "
        "AND json_extract(?1,'$.version')='5.3.0' AND json_extract(?3,'$.version')='5.3.0' "
        "AND json_extract(?1,'$.notice')='notices/tldraw-5.3.0-LICENSE.md' "
        "AND json_extract(?1,'$.notice_sha256')=?4 "
        "AND json_type(?1,'$.integrity')='text' AND length(json_extract(?1,'$.integrity'))>0 "
        "AND json_extract(?1,'$.integrity')=json_extract(?2,'$.packages.\"node_modules/@tldraw/assets\".integrity') "
        "AND json_extract(?2,'$.packages.\"node_modules/@tldraw/assets\".version')='5.3.0'";
    bool ok = sqlite3_open(":memory:", &db) == SQLITE_OK &&
        sqlite3_prepare_v2(db, sql, -1, &query, NULL) == SQLITE_OK &&
        sqlite3_bind_text(query, 1, pin, -1, SQLITE_STATIC) == SQLITE_OK &&
        sqlite3_bind_text(query, 2, lock, -1, SQLITE_STATIC) == SQLITE_OK &&
        sqlite3_bind_text(query, 3, package, -1, SQLITE_STATIC) == SQLITE_OK &&
        sqlite3_bind_text(query, 4, hex, -1, SQLITE_STATIC) == SQLITE_OK &&
        sqlite3_step(query) == SQLITE_ROW;
    sqlite3_finalize(query);
    sqlite3_close(db);
    return ok;
}

static bool write_canvas_notice(int directory, const char *name, const char *bytes) {
    int fd = openat(directory, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (fd < 0) return false;
    FILE *out = fdopen(fd, "w");
    if (!out) {
        close(fd);
        return false;
    }
    bool ok = fputs(bytes, out) != EOF;
    return fclose(out) == 0 && ok;
}

static int canvas_assets(const char *root, const char *spec, const char *stage) {
    if (root[0] != '/' || spec[0] != '/' || stage[0] != '/') return 2;
    int web = open(root, notice_directory_flags);
    int inputs = open(spec, notice_directory_flags);
    int output = open(stage, notice_directory_flags);
    char label[PATH_MAX];
    int package = web >= 0 ? open_package(web, "node_modules/@tldraw/assets", label) : -1;
    int notices = inputs >= 0 ? openat(inputs, "notices", notice_directory_flags) : -1;
    const char *const license = "tldraw-5.3.0-LICENSE.md";
    char *pin = inputs >= 0 ? read_package_json(inputs, "static-assets.json") : NULL;
    char *lock = inputs >= 0 ? read_package_json(inputs, "package-lock.json") : NULL;
    char *version = package >= 0 ? read_package_json(package, "package.json") : NULL;
    char *text = notices >= 0 ? read_package_json(notices, license) : NULL;
    bool ok = output >= 0 && pin && lock && version && text && canvas_identity(pin, lock, version, text);
    if (!ok) fputs("Invalid pinned tldraw asset identity or license\n", stderr);

    int tldraw = ok && mkdirat(output, "tldraw", 0777) == 0 ?
        openat(output, "tldraw", notice_directory_flags) : -1;
    int version_output = tldraw >= 0 && mkdirat(tldraw, "5.3.0", 0777) == 0 ?
        openat(tldraw, "5.3.0", notice_directory_flags) : -1;
    ok = version_output >= 0;
    const char *const directories[] = {"fonts", "icons", "translations", "embed-icons", "watermarks"};
    for (size_t i = 0; ok && i < sizeof directories / sizeof *directories; ++i) {
        const char *name = directories[i];
        int source = openat(package, name, notice_directory_flags);
        if (source < 0 && errno == ENOENT && !strcmp(name, "watermarks")) continue;
        int destination = source >= 0 && mkdirat(version_output, name, 0777) == 0 ?
            openat(version_output, name, notice_directory_flags) : -1;
        bool has_file = false;
        ok = destination >= 0 && copy_canvas_tree(source, destination, 0, &has_file) && has_file;
        if (!ok) fprintf(stderr, "Missing, empty or invalid pinned tldraw asset directory: %s\n", name);
        if (destination >= 0) close(destination);
        if (source >= 0) close(source);
    }
    int licenses = ok ? openat(output, "licenses", notice_directory_flags) : -1;
    if (ok) {
        ok = licenses >= 0 && write_canvas_notice(licenses, license, text) &&
            write_canvas_notice(licenses, "tldraw-assets-provenance.json", pin);
        if (!ok) fputs("Unable to stage tldraw license provenance\n", stderr);
    }
    const int opened[] = {licenses, version_output, tldraw, notices, package, output, inputs, web};
    for (size_t i = 0; i < sizeof opened / sizeof *opened; ++i)
        if (opened[i] >= 0) close(opened[i]);
    free(text);
    free(version);
    free(lock);
    free(pin);
    return ok ? 0 : 1;
}

static bool write_package_notices(FILE *index, int package, int notices, const char *label) {
    int copy = dup(package);
    if (copy < 0) return false;
    DIR *directory = fdopendir(copy);
    if (!directory) {
        close(copy);
        return false;
    }
    bool first = true, ok = true;
    while (ok) {
        errno = 0;
        struct dirent *entry = readdir(directory);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        if (!notice_name(entry->d_name)) continue;
        struct stat info;
        if (fstatat(package, entry->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
            ok = false;
            break;
        }
        if (S_ISDIR(info.st_mode)) continue;
        char output[PATH_MAX];
        int length = snprintf(output, sizeof output, "%s__%s", label, entry->d_name);
        ok = length > 0 && (size_t)length < sizeof output && copy_notice(package, entry->d_name, notices, output);
        if (ok) {
            fputs(first ? "\n      " : ",\n      ", index);
            ok = json_string(index, output);
            first = false;
        }
    }
    closedir(directory);
    return ok && fputs(first ? "]\n  }" : "\n    ]\n  }", index) != EOF;
}

enum { package_invalid = 1, cache_incomplete = 3 };

// In cache mode, collect all missing inputs without bypassing invalid installed
// packages. The matching esbuild binary is required even though npm marks it optional.
static int browser_packages(FILE *index, int web, int notices, const char *lock, const char *arch) {
    sqlite3 *db = NULL;
    sqlite3_stmt *packages = NULL, *version_query = NULL;
    const char *rows = "SELECT key,json_extract(value,'$.version'),json_extract(value,'$.license'),"
        "json_type(value,'$.optional')='true',"
        "EXISTS(SELECT 1 FROM json_each(locked.value,'$.os') AS platform WHERE platform.value='darwin') AND "
        "EXISTS(SELECT 1 FROM json_each(locked.value,'$.cpu') AS cpu WHERE cpu.value=?2) "
        "FROM json_each(?1,'$.packages') AS locked "
        "WHERE key<>'' AND json_valid(?1) AND json_type(?1,'$.packages')='object'";
    const char *version = "SELECT json_extract(?1,'$.version') "
        "WHERE json_valid(?1) AND json_type(?1,'$.version')='text'";
    bool ok = sqlite3_open(":memory:", &db) == SQLITE_OK &&
        sqlite3_prepare_v2(db, rows, -1, &packages, NULL) == SQLITE_OK &&
        sqlite3_prepare_v2(db, version, -1, &version_query, NULL) == SQLITE_OK &&
        sqlite3_bind_text(packages, 1, lock, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(packages, 2, arch, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        (!index || fputc('[', index) != EOF);
    bool first = true, seen = false, missing = false;
    int result = SQLITE_ERROR;
    while (ok && (result = sqlite3_step(packages)) == SQLITE_ROW) {
        const char *relative = (const char *)sqlite3_column_text(packages, 0);
        const char *expected = (const char *)sqlite3_column_text(packages, 1);
        const char *license = (const char *)sqlite3_column_text(packages, 2);
        if (!relative || strlen(relative) != (size_t)sqlite3_column_bytes(packages, 0) ||
            !expected || sqlite3_column_type(packages, 1) != SQLITE_TEXT ||
            strlen(expected) != (size_t)sqlite3_column_bytes(packages, 1) ||
            (license && (sqlite3_column_type(packages, 2) != SQLITE_TEXT ||
             strlen(license) != (size_t)sqlite3_column_bytes(packages, 2)))) {
            ok = false;
            break;
        }
        seen = true;
        char label[PATH_MAX];
        const bool optional = sqlite3_column_int(packages, 3) &&
                              (!arch || !sqlite3_column_int(packages, 4));
        int package = open_package(web, relative, label);
        if (package < 0 && errno == ENOENT && optional) continue;
        char *metadata = package >= 0 ? read_package_json(package, "package.json") : NULL;
        if (arch && !metadata && errno == ENOENT) {
            fprintf(stderr, "Missing locked DSH browser package metadata: %s\n", relative);
            missing = true;
        } else {
            ok = metadata && installed_version(version_query, metadata, expected);
        }
        if (ok && index) {
            fputs(first ? "\n  {\n    \"package\": " : ",\n  {\n    \"package\": ", index);
            ok = json_string(index, relative) && fputs(",\n    \"version\": ", index) != EOF &&
                json_string(index, expected) && fputs(",\n    \"license\": ", index) != EOF &&
                (license ? json_string(index, license) : fputs("null", index) != EOF) &&
                fputs(",\n    \"files\": [", index) != EOF && write_package_notices(index, package, notices, label);
            first = false;
        }
        if (!ok) fprintf(stderr, "DSH browser package or notice differs from the locked input: %s\n", relative);
        free(metadata);
        if (package >= 0) close(package);
    }
    sqlite3_finalize(version_query);
    sqlite3_finalize(packages);
    sqlite3_close(db);
    if (!ok || result != SQLITE_DONE || !seen ||
        (index && (first || fputs("\n]\n", index) == EOF))) return package_invalid;
    return missing ? cache_incomplete : 0;
}

static int browser_cache(const char *root, const char *lock_path, const char *arch) {
    if (root[0] != '/' || lock_path[0] != '/' || (strcmp(arch, "arm64") && strcmp(arch, "x64"))) return 2;
    char *lock = read_package_json(AT_FDCWD, lock_path);
    if (!lock) {
        fprintf(stderr, "Unreadable DSH browser lock: %s\n", lock_path);
        return package_invalid;
    }
    int web = open(root, notice_directory_flags);
    int status = errno == ENOENT ? cache_incomplete : package_invalid;
    if (web >= 0) {
        char *installed = read_package_json(web, "package-lock.json");
        if (!installed) status = errno == ENOENT ? cache_incomplete : package_invalid;
        else if (strcmp(lock, installed)) status = cache_incomplete;
        else status = browser_packages(NULL, web, -1, lock, arch);
        free(installed);
        close(web);
    }
    free(lock);
    return status;
}

static int notices(const char *root, const char *lock_path, const char *output) {
    if (root[0] != '/' || lock_path[0] != '/' || output[0] != '/') return 2;
    char *lock = read_package_json(AT_FDCWD, lock_path);
    int web = open(root, notice_directory_flags);
    int directory = open(output, notice_directory_flags);
    int fd = lock && web >= 0 && directory >= 0 ?
        openat(directory, "index.json", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666) : -1;
    FILE *index = fd >= 0 ? fdopen(fd, "w") : NULL;
    bool ok = index && browser_packages(index, web, directory, lock, NULL) == 0;
    if (index ? fclose(index) != 0 : fd >= 0 && close(fd) != 0) ok = false;
    if (directory >= 0) close(directory);
    if (web >= 0) close(web);
    free(lock);
    if (!ok) fputs("Unable to assemble DSH browser license notices\n", stderr);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 5 && !strcmp(argv[1], "canvas-assets")) return canvas_assets(argv[2], argv[3], argv[4]);
    if (argc == 5 && !strcmp(argv[1], "notices")) return notices(argv[2], argv[3], argv[4]);
    if (argc == 4 && !strcmp(argv[1], "publish")) return publish(argv[2], argv[3], false);
    if (argc == 5 && !strcmp(argv[1], "check-web-cache")) return browser_cache(argv[2], argv[3], argv[4]);
    if (argc == 6 && !strcmp(argv[1], "publish-web-cache")) {
        int status = browser_cache(argv[2], argv[4], argv[5]);
        return status ? status : publish(argv[2], argv[3], true);
    }
    if (argc != 6 || argv[1][0] != '/' || argv[2][0] != '/') {
        fputs("usage: macos-dsh-asset-manifest /asset-root /output commit compiler node\n"
              "       macos-dsh-asset-manifest publish /stage /destination\n"
              "       macos-dsh-asset-manifest notices /web-toolchain /lock-file /notice-directory\n"
              "       macos-dsh-asset-manifest canvas-assets /web-toolchain /web-spec /staged-web-directory\n"
              "       macos-dsh-asset-manifest check-web-cache /web-toolchain /lock-file arch\n"
              "       macos-dsh-asset-manifest publish-web-cache /stage /web-toolchain /lock-file arch\n", stderr);
        return 2;
    }
    const char *output = argv[2];
    const char *name = strrchr(output, '/') + 1;
    if (strcmp(name, "assets.json")) {
        fputs("The DSH manifest output must be named assets.json\n", stderr);
        return 2;
    }
    char temporary[PATH_MAX];
    if (!temporary_path(argv[1], output, temporary)) {
        fputs("Invalid DSH manifest staging path\n", stderr);
        return 1;
    }
    mode_t mask = umask(0);
    umask(mask);
    mode_t mode = 0666 & ~mask;
    struct stat info;
    if (lstat(output, &info) == 0) {
        if (!S_ISREG(info.st_mode)) {
            fprintf(stderr, "Invalid DSH manifest output: %s\n", output);
            return 1;
        }
        mode = info.st_mode & 0777;
    } else if (errno != ENOENT) {
        perror(output);
        return 1;
    }
    int fd = mkstemp(temporary);
    if (fd < 0) {
        perror(temporary);
        return 1;
    }
    FILE *out = fdopen(fd, "w");
    bool ok = out && fstat(fd, &info) == 0 && write_manifest(out, argv[1], argv + 3, &info) &&
        fflush(out) == 0 && fchmod(fd, mode) == 0;
    if (out ? fclose(out) : close(fd)) ok = false;
    if (ok && rename(temporary, output) == 0) return 0;
    unlink(temporary);
    fprintf(stderr, "Unable to publish DSH asset manifest: %s\n", output);
    return 1;
}
