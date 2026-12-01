#ifndef DUNLIN_XCODE_ARGUMENTS_H
#define DUNLIN_XCODE_ARGUMENTS_H

#include <stddef.h>
#include <string.h>

static inline int xcode_relative_file(const char *path) {
    if(!strncmp(path,"./",2))path+=2;
    while(*path){
        size_t length=strcspn(path,"/");
        if(!length || (length==1 && path[0]=='.') ||
           (length==2 && !memcmp(path,"..",2)))return 0;
        if(!path[length])return 1;
        path+=length+1;
    }
    return 0;
}

enum { xcode_argument_limit = 64, xcode_normalized_capacity = xcode_argument_limit + 3 };

typedef struct {
    const char *values[xcode_normalized_capacity];
    size_t count;
    const char *output;
    int show_destinations;
} xcode_arguments;

/* Values are borrowed, and the caller validates the executable and output
 * scope separately. Return the exact admission message or NULL on success. */
static inline const char *xcode_arguments_parse(const char *const args[], xcode_arguments *parsed,
                                                  int *unsupported) {
    *parsed = (xcode_arguments){0};
    *unsupported = 0;
    int has_scheme = 0, default_destination = 1;
    size_t total = 0;
    while (total <= xcode_argument_limit && args[total + 1]) ++total;
    if (total > xcode_argument_limit) return "Too many Xcode arguments.";
    for (size_t i = 1; i <= total; ++i) {
        const char *arg = args[i];
        if (!strcmp(arg, "-derivedDataPath")) {
            if (parsed->output || !args[i + 1] || !*args[i + 1])
                return "Specify a single build output directory.";
            parsed->output = args[++i];
            continue;
        }
        if (!strcmp(arg, "-IDEPackageSupportDisableManifestSandbox=YES")) continue;
        if (!strcmp(arg, "-scheme") || !strcmp(arg, "-configuration") ||
            !strcmp(arg, "-destination") || !strcmp(arg, "-sdk") || !strcmp(arg, "-arch")) {
            if (!args[i + 1] || !*args[i + 1] || args[i + 1][0] == '-')
                return "Missing literal Xcode build option value.";
            if (!strcmp(arg, "-scheme")) has_scheme = 1;
            if (!strcmp(arg, "-destination") || !strcmp(arg, "-sdk")) default_destination = 0;
            parsed->values[parsed->count++] = arg;
            arg = args[++i];
        } else if (!strcmp(arg, "-showdestinations")) {
            parsed->show_destinations = 1;
        } else if (strcmp(arg, "build") && strcmp(arg, "-quiet") &&
                   strcmp(arg, "-disableAutomaticPackageResolution") &&
                   strcmp(arg, "-onlyUsePackageVersionsFromResolvedFile")) {
            *unsupported = 1;
            return "Unsupported option for offline Swift Package builds.";
        }
        parsed->values[parsed->count++] = arg;
    }
    if (!has_scheme) return "Specify -scheme NAME to build the Swift package.";
    if (default_destination && !parsed->show_destinations) {
        parsed->values[parsed->count++] = "-destination";
        parsed->values[parsed->count++] = "platform=macOS";
    }
    return NULL;
}

#endif
