/* Resolve the selected native Mach-O's declared library files without loading
 * its code in the host. System libraries use the existing system allowance. */
#include <mach-o/loader.h>
#include <mach-o/fat.h>
#include <mach/machine.h>
#include <fcntl.h>
#include <errno.h>

enum { NODE_IMAGES = 128, NODE_LINKS = 256, NODE_LOAD_BYTES = 1048576, NODE_GRAPH_BYTES = 4194304 };

typedef struct {
    char path[PATH_MAX];
    unsigned parent;
    unsigned char *commands;
    size_t size;
} node_image;

typedef struct {
    node_image images[NODE_IMAGES];
    unsigned count;
    char links[NODE_LINKS][PATH_MAX];
    unsigned link_count;
    size_t bytes;
    char node_root[PATH_MAX];
    const char *cellar;
    const char *opt;
} node_libraries;

static uint64_t node_be(const unsigned char *raw, unsigned length)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < length; i++) value = (value << 8) | raw[i];
    return value;
}

static int node_read(int fd, void *buffer, size_t size, off_t offset)
{
    unsigned char *out = buffer;
    while (size) {
        ssize_t n = pread(fd, out, size, offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        out += n; size -= (size_t)n; offset += n;
    }
    return 1;
}

static int node_commands(int fd, uint64_t file_size, unsigned type, node_image *image, size_t remaining)
{
#if defined(__arm64__)
    const uint32_t cpu = CPU_TYPE_ARM64;
#else
    const uint32_t cpu = CPU_TYPE_X86_64;
#endif
    unsigned char format[8];
    if (!node_read(fd, format, sizeof format, 0)) return 0;
    uint64_t magic = node_be(format, 4), offset = 0, slice = file_size;
    if (magic == FAT_MAGIC || magic == FAT_MAGIC_64) {
        unsigned width = magic == FAT_MAGIC ? 4 : 8;
        size_t entry_size = width == 4 ? sizeof(struct fat_arch) : sizeof(struct fat_arch_64);
        unsigned count = (unsigned)node_be(format + 4, 4);
        if (!count || count > 32) return 0;
        unsigned char entry[sizeof(struct fat_arch_64)];
        for (unsigned i = 0; i < count; i++) {
            if (!node_read(fd, entry, entry_size, (off_t)(sizeof format + i * entry_size))) return 0;
            if (node_be(entry, 4) != cpu) continue;
            offset = node_be(entry + 8, width);
            slice = node_be(entry + 8 + width, width);
            break;
        }
        if (!offset || offset > file_size || slice > file_size - offset) return 0;
    }
    struct mach_header_64 header;
    if (slice < sizeof header || !node_read(fd, &header, sizeof header, (off_t)offset) ||
        header.magic != MH_MAGIC_64 || (uint32_t)header.cputype != cpu || header.filetype != type ||
        header.sizeofcmds > slice - sizeof header || header.sizeofcmds > NODE_LOAD_BYTES ||
        header.sizeofcmds > remaining || !header.sizeofcmds) return 0;
    image->commands = malloc(header.sizeofcmds);
    if (!image->commands || !node_read(fd, image->commands, header.sizeofcmds, (off_t)(offset + sizeof header))) return 0;
    size_t at = 0;
    for (uint32_t i = 0; i < header.ncmds; i++) {
        struct load_command command;
        if (header.sizeofcmds - at < sizeof command) return 0;
        memcpy(&command, image->commands + at, sizeof command);
        if (command.cmdsize < sizeof command || command.cmdsize % 8 || command.cmdsize > header.sizeofcmds - at) return 0;
        at += command.cmdsize;
    }
    if (at != header.sizeofcmds) return 0;
    image->size = at;
    return 1;
}

static const char *node_command_path(const struct load_command *command, size_t minimum)
{
    if (command->cmdsize < minimum) return NULL;
    const unsigned char *raw = (const unsigned char *)command;
    uint32_t offset;
    memcpy(&offset, raw + sizeof *command, sizeof offset);
    if (offset < minimum || offset >= command->cmdsize || !raw[offset] ||
        !memchr(raw + offset, 0, command->cmdsize - offset)) return NULL;
    return (const char *)raw + offset;
}

static int node_dirname(const char *path, char parent[PATH_MAX])
{
    const char *slash = strrchr(path, '/');
    if (!slash || slash == path) return 0;
    size_t length = (size_t)(slash - path);
    memcpy(parent, path, length); parent[length] = 0;
    return 1;
}

static int node_expand(const node_libraries *libraries, unsigned owner, const char *name, char result[PATH_MAX])
{
    const char *image = NULL, *suffix = name;
    if (!strncmp(name, "@loader_path", 12) && (name[12] == '/' || !name[12])) {
        image = libraries->images[owner].path; suffix += 12;
    } else if (!strncmp(name, "@executable_path", 16) && (name[16] == '/' || !name[16])) {
        image = libraries->images[0].path; suffix += 16;
    } else if (*name != '/') return 0;
    char base[PATH_MAX] = "";
    if (image && !node_dirname(image, base)) return 0;
    int length = snprintf(result, PATH_MAX, "%s%s", base, suffix);
    return length > 0 && length < PATH_MAX;
}

static int node_system_library(const char *path)
{
    return !strncmp(path, "/usr/lib/", 9) || !strncmp(path, "/System/Library/", 16);
}

static int node_installation_path(const node_libraries *libraries, const char *path)
{
    return (*libraries->node_root && within(path, libraries->node_root)) ||
        (libraries->cellar && within(path, libraries->cellar));
}

static int node_keep_link(node_libraries *libraries, const char *path)
{
    if (!node_installation_path(libraries, path) && (!libraries->opt || !within(path, libraries->opt))) return 0;
    for (unsigned i = 0; i < libraries->link_count; i++) if (!strcmp(libraries->links[i], path)) return 1;
    if (libraries->link_count == NODE_LINKS) return 0;
    strcpy(libraries->links[libraries->link_count++], path);
    return 1;
}

/* dyld must be able to traverse the literal symlinks it encounters. Authorize
 * those entries individually, in addition to the final dylib, without any
 * recursive filesystem allowance for the symlink target directories. */
static int node_library_links(node_libraries *libraries, const char *candidate, const char *resolved)
{
    if (!strcmp(candidate, resolved)) return 1;
    char path[PATH_MAX];
    strcpy(path, candidate);
    for (unsigned depth = 0; depth < 32; depth++) {
        size_t length = strlen(path);
        int linked = 0;
        for (size_t i = 1; i <= length; i++) {
            if (path[i] && path[i] != '/') continue;
            char edge[PATH_MAX];
            memcpy(edge, path, i); edge[i] = 0;
            struct stat info;
            if (lstat(edge, &info)) return 0;
            if (!S_ISLNK(info.st_mode)) continue;
            char parent[PATH_MAX], physical[PATH_MAX], alias[PATH_MAX], target[PATH_MAX], expanded[PATH_MAX];
            if (!node_dirname(edge, parent) || !realpath(parent, physical)) return 0;
            int n = snprintf(alias, sizeof alias, "%s%s", physical, strrchr(edge, '/'));
            if (n < 0 || (size_t)n >= sizeof alias || !node_keep_link(libraries, alias)) return 0;
            ssize_t bytes = readlink(edge, target, sizeof target - 1);
            if (bytes <= 0 || (size_t)bytes >= sizeof target - 1) return 0;
            target[bytes] = 0;
            n = target[0] == '/' ? snprintf(expanded, sizeof expanded, "%s%s", target, path + i) :
                snprintf(expanded, sizeof expanded, "%s/%s%s", physical, target, path + i);
            if (n < 0 || (size_t)n >= sizeof expanded) return 0;
            strcpy(path, expanded);
            linked = 1;
            break;
        }
        if (!linked) {
            char actual[PATH_MAX];
            return realpath(path, actual) && !strcmp(actual, resolved);
        }
    }
    return 0;
}

/* 1 is a system or resolved library, 0 is absent, -1 is outside policy. */
static int node_library_path(node_libraries *libraries, const char *candidate, unsigned parent)
{
    /* An unnormalised system-looking path must never escape the system root. */
    if (node_system_library(candidate) && !strstr(candidate, "/../") && !strstr(candidate, "/./")) return 1;
    char resolved[PATH_MAX];
    if (!realpath(candidate, resolved)) return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
    if (node_system_library(resolved)) return 1;
    if (!node_installation_path(libraries, resolved) || !node_library_links(libraries, candidate, resolved)) return -1;
    for (unsigned i = 0; i < libraries->count; i++) if (!strcmp(libraries->images[i].path, resolved)) return i ? 1 : -1;
    if (libraries->count == NODE_IMAGES) return -1;
    node_image *image = &libraries->images[libraries->count++];
    strcpy(image->path, resolved);
    image->parent = parent;
    return 1;
}

static int node_dependency(node_libraries *libraries, unsigned owner, const char *name)
{
    char candidate[PATH_MAX], base[PATH_MAX];
    if (strncmp(name, "@rpath/", 7))
        return node_expand(libraries, owner, name, candidate) ? node_library_path(libraries, candidate, owner) : -1;
    for (unsigned loader = owner;; loader = libraries->images[loader].parent) {
        const node_image *image = &libraries->images[loader];
        for (size_t i = 0; i < image->size;) {
            const struct load_command *command = (const void *)(image->commands + i);
            i += command->cmdsize;
            if (command->cmd != LC_RPATH) continue;
            const char *path = node_command_path(command, sizeof(struct rpath_command));
            if (!path || !node_expand(libraries, loader, path, base)) return -1;
            int length = snprintf(candidate, sizeof candidate, "%s/%s", base, name + 7);
            if (length < 0 || (size_t)length >= sizeof candidate) return -1;
            int found = node_library_path(libraries, candidate, owner);
            if (found) return found;
        }
        if (!loader) break;
    }
    return 0;
}

static int node_scan(node_libraries *libraries)
{
    for (unsigned i = 0; i < libraries->count; i++) {
        node_image *image = &libraries->images[i];
        int fd = open(image->path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        struct stat info;
        int ok = fd >= 0 && !fstat(fd, &info) && S_ISREG(info.st_mode) && info.st_size > 0 &&
            node_commands(fd, (uint64_t)info.st_size, i ? MH_DYLIB : MH_EXECUTE, image, NODE_GRAPH_BYTES - libraries->bytes);
        if (fd >= 0) close(fd);
        if (!ok) return 0;
        libraries->bytes += image->size;
        for (size_t at = 0; at < image->size;) {
            const struct load_command *command = (const void *)(image->commands + at);
            at += command->cmdsize;
            uint32_t cmd = command->cmd;
            if (cmd != LC_LOAD_DYLIB && cmd != LC_LOAD_WEAK_DYLIB && cmd != LC_REEXPORT_DYLIB &&
                cmd != LC_LOAD_UPWARD_DYLIB && cmd != LC_LAZY_LOAD_DYLIB) continue;
            const char *name = node_command_path(command, sizeof(struct dylib_command));
            int resolved = name ? node_dependency(libraries, i, name) : -1;
            if (resolved < 0 || (!resolved && cmd != LC_LOAD_WEAK_DYLIB)) return 0;
        }
    }
    return 1;
}

static int node_literal_rule(const char *path, char *policy, size_t capacity, size_t *used)
{
    char literal[2 * PATH_MAX + 3];
    if (!quote_path(path, literal)) return 0;
    int length = snprintf(policy + *used, capacity - *used, "(allow file-read* (literal %s))", literal);
    if (length < 0 || (size_t)length >= capacity - *used) return 0;
    *used += (size_t)length;
    return 1;
}

static int node_library_rules(const char *node, char *policy, size_t capacity)
{
    node_libraries *libraries = calloc(1, sizeof *libraries);
    if (!libraries) return 0;
    libraries->count = 1;
    strcpy(libraries->images[0].path, node);
    if (within(node, "/opt/homebrew/Cellar")) {
        libraries->cellar = "/opt/homebrew/Cellar"; libraries->opt = "/opt/homebrew/opt";
    } else if (within(node, "/usr/local/Cellar")) {
        libraries->cellar = "/usr/local/Cellar"; libraries->opt = "/usr/local/opt";
    }
    if (node_dirname(node, libraries->node_root)) {
        char *leaf = strrchr(libraries->node_root, '/');
        if (leaf && leaf != libraries->node_root && !strcmp(leaf, "/bin")) *leaf = 0;
    }
    int ok = node_scan(libraries);
    size_t used = strlen(policy);
    for (unsigned i = 1; ok && i < libraries->count; i++)
        ok = node_literal_rule(libraries->images[i].path, policy, capacity, &used);
    for (unsigned i = 0; ok && i < libraries->link_count; i++)
        ok = node_literal_rule(libraries->links[i], policy, capacity, &used);
    for (unsigned i = 0; i < libraries->count; i++) free(libraries->images[i].commands);
    free(libraries);
    return ok;
}
