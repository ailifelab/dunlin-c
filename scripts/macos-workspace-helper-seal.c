#include <CoreFoundation/CoreFoundation.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int real_single_link_file(const char *path) {
    struct stat info;
    char resolved[PATH_MAX];
    return !lstat(path, &info) && S_ISREG(info.st_mode) && info.st_nlink == 1 &&
           realpath(path, resolved) && !strcmp(path, resolved);
}

static CFPropertyListRef read_plist(const char *path) {
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, (const UInt8 *)path, (CFIndex)strlen(path), false);
    if (!url) return NULL;
    CFReadStreamRef stream = CFReadStreamCreateWithFile(kCFAllocatorDefault, url);
    CFRelease(url);
    if (!stream) return NULL;

    CFPropertyListRef plist = NULL;
    if (CFReadStreamOpen(stream)) {
        plist = CFPropertyListCreateWithStream(kCFAllocatorDefault, stream, 0,
                                               kCFPropertyListImmutable, NULL, NULL);
        CFReadStreamClose(stream);
    }
    CFRelease(stream);
    return plist;
}

static int equal_entitlements(const char *expected_path, const char *signed_path) {
    CFPropertyListRef expected = read_plist(expected_path);
    CFPropertyListRef signed_plist = read_plist(signed_path);
    int equal = expected && signed_plist &&
                CFGetTypeID(expected) == CFDictionaryGetTypeID() &&
                CFGetTypeID(signed_plist) == CFDictionaryGetTypeID() &&
                CFEqual(expected, signed_plist);
    if (expected) CFRelease(expected);
    if (signed_plist) CFRelease(signed_plist);
    return equal;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "check-helper"))
        return real_single_link_file(argv[2]) ? 0 : 1;
    if (argc == 4 && !strcmp(argv[1], "compare-entitlements"))
        return equal_entitlements(argv[2], argv[3]) ? 0 : 1;
    fputs("usage: macos-workspace-helper-seal check-helper helper\n"
          "       macos-workspace-helper-seal compare-entitlements expected signed\n", stderr);
    return 2;
}
