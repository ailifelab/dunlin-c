#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fts.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int source_suffix(const char *name) {
    const char *suffixes[] = {".c", ".h", ".inc", ".m", ".mm", ".swift", ".sh", ".py"};
    const char *suffix = strrchr(name, '.');
    if (!suffix || suffix == name) return 0;
    for (size_t i = 0; i < sizeof suffixes / sizeof *suffixes; ++i)
        if (!strcmp(suffix, suffixes[i])) return 1;
    return 0;
}

static int line_break(UniChar character) {
    // Match the legacy scanner's UTF-8 text line boundaries.
    return (character >= 0x0a && character <= 0x0d)
        || (character >= 0x1c && character <= 0x1e)
        || character == 0x85 || character == 0x2028 || character == 0x2029;
}

static int trim_character(UniChar character) {
    return line_break(character)
        || character == 0x09 || character == 0x1f || character == 0x20
        || character == 0xa0 || character == 0x1680
        || (character >= 0x2000 && character <= 0x200a)
        || character == 0x202f || character == 0x205f || character == 0x3000;
}

static int contains_retired_api(CFStringRef text, CFRange range) {
    return CFStringFindWithOptions(text, CFSTR("sandbox_init"), range, 0, NULL)
        || CFStringFindWithOptions(text, CFSTR("sandbox-exec"), range, 0, NULL);
}

static void report_line(const char *path, CFStringRef text, CFIndex first,
                        CFIndex end, long line_number, int *found) {
    if (!*found) fputs("retired macOS isolation API found:\n", stderr);
    *found = 1;
    while (first < end && trim_character(CFStringGetCharacterAtIndex(text, first))) ++first;
    while (end > first && trim_character(CFStringGetCharacterAtIndex(text, end - 1))) --end;
    fprintf(stderr, "%s:%ld:", path, line_number);
    while (first < end) {
        UInt8 bytes[1024];
        CFIndex used = 0;
        first += CFStringGetBytes(text, CFRangeMake(first, end - first), kCFStringEncodingUTF8,
                                  0, false, bytes, sizeof bytes, &used);
        fwrite(bytes, 1, (size_t)used, stderr);
    }
    fputc('\n', stderr);
}

static void scan_text(const char *path, CFStringRef text, int *found) {
    CFIndex length = CFStringGetLength(text);
    if (!contains_retired_api(text, CFRangeMake(0, length))) return;
    long line_number = 1;
    for (CFIndex first = 0; first < length; ++line_number) {
        CFIndex end = first;
        while (end < length && !line_break(CFStringGetCharacterAtIndex(text, end))) ++end;
        if (contains_retired_api(text, CFRangeMake(first, end - first)))
            report_line(path, text, first, end, line_number, found);
        first = end + 1;
        if (first < length && CFStringGetCharacterAtIndex(text, end) == '\r'
            && CFStringGetCharacterAtIndex(text, first) == '\n') ++first;
    }
}

static int scan_source(const char *path, int *found) {
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    int read_ok = 0;
    long length = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
    if (length >= 0 && !fseek(file, 0, SEEK_SET)) {
        UInt8 *bytes = malloc(length ? (size_t)length : 1);
        if (bytes && fread(bytes, 1, (size_t)length, file) == (size_t)length
            && fgetc(file) == EOF && !ferror(file)) {
            CFStringRef text = CFStringCreateWithBytes(NULL, bytes, length, kCFStringEncodingUTF8, false);
            if (text) {
                scan_text(path, text, found);
                CFRelease(text);
            }
            read_ok = 1; // Non-UTF-8 files were ignored by the legacy gate.
        }
        free(bytes);
    }
    return fclose(file) == 0 && read_ok;
}

static int regular_source(const FTSENT *entry, const char *checker) {
    if (entry->fts_level == 0 || !source_suffix(entry->fts_name)) return 0;
    if (entry->fts_info == FTS_F)
        return strcmp(entry->fts_path, "scripts/check-macos-deprecated-apis.c") != 0;
    if (entry->fts_info != FTS_SL) return 0;
    char resolved[PATH_MAX];
    struct stat info;
    return realpath(entry->fts_path, resolved) && strcmp(resolved, checker)
        && !stat(resolved, &info) && S_ISREG(info.st_mode);
}

int main(void) {
    char *const roots[] = {"dunlin-compact", "desktop", "dunlin-command",
                           "dunlin-copilot/macos", "modules", "include", "scripts", NULL};
    char checker[PATH_MAX];
    if (!realpath("scripts/check-macos-deprecated-apis.c", checker)) return 2;
    FTS *tree = fts_open(roots, FTS_PHYSICAL | FTS_COMFOLLOW | FTS_NOCHDIR, NULL);
    if (!tree) {
        perror("open macOS source tree");
        return 2;
    }
    int found = 0, scan_error = 0;
    for (;;) {
        errno = 0;
        FTSENT *entry = fts_read(tree);
        if (!entry) {
            if (errno) { perror("walk macOS source tree"); scan_error = 1; }
            break;
        }
        int unreadable = entry->fts_info == FTS_ERR || entry->fts_info == FTS_DNR
            || (entry->fts_info == FTS_NS && (entry->fts_level || entry->fts_errno != ENOENT));
        if (unreadable || (regular_source(entry, checker) && !scan_source(entry->fts_path, &found))) {
            fprintf(stderr, "Cannot read macOS source: %s\n", entry->fts_path);
            scan_error = 1;
        }
    }
    if (fts_close(tree)) scan_error = 1;
    if (scan_error) return 2;
    if (found) return 1;
    puts("PASS: no retired macOS isolation APIs in active sources");
    return 0;
}
