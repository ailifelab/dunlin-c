#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static int publish(const char *stage, const char *target) {
    if (stage[0] != '/' || target[0] != '/') return 2;
    const char *name = strrchr(target, '/') + 1;
    if (strcmp(name, "extension-assets") && strcmp(name, "ExtensionAssets")) return 2;
    struct stat staged, existing, manifest;
    int directory = open(stage, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    bool ready = directory >= 0 && fstat(directory, &staged) == 0 &&
        fstatat(directory, "assets.json", &manifest, AT_SYMLINK_NOFOLLOW) == 0 &&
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

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "publish")) return publish(argv[2], argv[3]);
    if (argc != 6 || argv[1][0] != '/' || argv[2][0] != '/') {
        fputs("usage: macos-dsh-asset-manifest /asset-root /output commit compiler node\n"
              "       macos-dsh-asset-manifest publish /stage /destination\n", stderr);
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
