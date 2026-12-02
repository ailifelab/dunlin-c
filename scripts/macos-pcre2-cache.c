#include "macos-build-cache.h"

static const char pin_path[] = "vendor/native-macos/pcre2.json";
static const char producer_path[] = "scripts/build-macos-pcre2.py";

static bool version_component(const char *value) {
    return value && value[0] >= '0' && value[0] <= '9' &&
           value[strspn(value, "0123456789.")] == '\0';
}

// Python's strip() includes Unicode spaces; splitlines() uses only line separators.
static size_t tool_boundary(const char *text, bool line) {
    if (!*text) return 0;
    if (strchr("\r\n\v\f\x1c\x1d\x1e", *text)) return 1;
    if (strncmp(text, "\xc2\x85", 2) == 0) return 2;
    if (strncmp(text, "\xe2\x80\xa8", 3) == 0 ||
        strncmp(text, "\xe2\x80\xa9", 3) == 0) return 3;
    if (line) return 0;
    if (strchr(" \t\x1f", *text)) return 1;
    if (strncmp(text, "\xc2\xa0", 2) == 0) return 2;
    if (strncmp(text, "\xe2\x80", 2) == 0 &&
        ((unsigned char)text[2] >= 0x80 && (unsigned char)text[2] <= 0x8a)) return 3;
    if (strncmp(text, "\xe1\x9a\x80", 3) == 0 ||
        strncmp(text, "\xe2\x80\xaf", 3) == 0 ||
        strncmp(text, "\xe2\x81\x9f", 3) == 0 ||
        strncmp(text, "\xe3\x80\x80", 3) == 0) return 3;
    return 0;
}

static char *tool_value(char *text, bool first_line) {
    size_t width;
    while ((width = tool_boundary(text, false)) != 0) text += width;
    char *end = text;
    for (char *next = text; *next;) {
        width = tool_boundary(next, false);
        if (width) next += width;
        else end = ++next;
    }
    *end = '\0';
    if (first_line) {
        char *newline = text;
        while (*newline && !tool_boundary(newline, true)) ++newline;
        *newline = '\0';
    }
    return *text ? text : NULL;
}

static bool verify_prefix(int prefix, struct json_object *pin,
                          const struct key_field *fields, size_t count) {
    struct json_object *manifest = read_json(prefix, "manifest.json", NULL);
    if (!manifest) return false;
    struct json_object *key = member(manifest, "key");
    struct json_object *artifacts = member(manifest, "artifacts");
    bool ok = json_object_is_type(key, json_type_object) &&
              (size_t)json_object_object_length(key) == count &&
              json_object_equal(member(manifest, "pin"), pin) &&
              json_object_is_type(artifacts, json_type_array) &&
              json_object_array_length(artifacts) == 3;
    for (size_t i = 0; ok && i < count; ++i)
        ok = string_matches(key, fields[i].name, fields[i].value);

    int include = -1;
    int lib = -1;
    if (ok) {
        include = openat(prefix, "include", directory_flags);
        lib = openat(prefix, "lib", directory_flags);
        const char *const entries[] = {"LICENSE", "manifest.json", "include", "lib"};
        const char *const headers[] = {"pcre2.h"};
        const char *const libraries[] = {"libpcre2-8.a"};
        ok = include >= 0 && lib >= 0 && directory_entries(prefix, entries, 4, true) &&
             directory_entries(include, headers, 1, true) &&
             directory_entries(lib, libraries, 1, true);
    }
    const struct { int dir; const char *path; const char *name; } expected[] = {
        {prefix, "LICENSE", "LICENSE"},
        {include, "include/pcre2.h", "pcre2.h"},
        {lib, "lib/libpcre2-8.a", "libpcre2-8.a"}
    };
    for (size_t i = 0; ok && i < sizeof expected / sizeof *expected; ++i) {
        char digest[65];
        struct json_object *artifact = json_object_array_get_idx(artifacts, i);
        ok = string_matches(artifact, "path", expected[i].path) &&
             file_digest(expected[i].dir, expected[i].name, digest) &&
             string_matches(artifact, "sha256", digest);
    }
    if (lib >= 0) close(lib);
    if (include >= 0) close(include);
    json_object_put(manifest);
    return ok;
}

static int find_prefix(int root, const char *root_path, const char *name,
                       struct json_object *pin, const struct key_field *fields, size_t count) {
    int build = openat(root, "build", directory_flags);
    if (build < 0) return errno == ENOENT ? missing : invalid;
    int base = openat(build, "native-deps", directory_flags);
    int error = errno;
    close(build);
    if (base < 0) return error == ENOENT ? missing : invalid;
    int prefix = openat(base, name, directory_flags);
    error = errno;
    // Darwin volumes can resolve a differently cased directory name.
    bool exact_name = prefix >= 0 && directory_entries(base, &name, 1, false);
    close(base);
    if (prefix < 0) return error == ENOENT ? missing : invalid;
    bool ok = exact_name && verify_prefix(prefix, pin, fields, count);
    close(prefix);
    if (!ok) return invalid;
    return printf("%s/build/native-deps/%s\n", root_path, name) < 0 || fflush(stdout) != 0
           ? invalid : 0;
}

int main(int argc, char **argv) {
    struct utsname host;
    if (argc != 7 || uname(&host) != 0 || strcmp(host.sysname, "Darwin") != 0 ||
        (strcmp(host.machine, "arm64") != 0 && strcmp(host.machine, "x86_64") != 0)) {
        fputs("PCRE2 cache verifier requires a Darwin toolchain and repository root\n", stderr);
        return invalid;
    }

    int root = open(argv[1], directory_flags);
    if (root < 0) {
        perror("PCRE2 repository root");
        return invalid;
    }
    char pin_hash[65], builder_hash[65], identity[65];
    struct json_object *pin = read_json(root, pin_path, pin_hash);
    const char *version = string_member(pin, "version");
    const char *deployment = string_member(pin, "deployment");
    char *sdk = tool_value(argv[2], false);
    char *sdk_arg = tool_value(argv[3], false);
    char *sdk_path = sdk_arg ? realpath(sdk_arg, NULL) : NULL;
    char *clang = tool_value(argv[4], false);
    char *compiler = tool_value(argv[5], true);
    char *cmake = tool_value(argv[6], true);
    const struct key_field fields[] = {
        {"arch", host.machine},
        {"builder_sha256", builder_hash},
        {"clang", clang},
        {"cmake", cmake},
        {"compiler", compiler},
        {"pin_sha256", pin_hash},
        {"sdk", sdk},
        {"sdk_path", sdk_path}
    };
    size_t count = sizeof fields / sizeof *fields;
    int result = invalid;
    if (string_matches(pin, "name", "pcre2") && version_component(version) &&
        version_component(deployment) && sdk && sdk_path && clang && compiler && cmake &&
        file_digest(root, producer_path, builder_hash) &&
        derive_identity(fields, count, identity)) {
        char name[128];
        int length = snprintf(name, sizeof name, "pcre2-%s-macos%s-%s-%.16s",
                              version, deployment, host.machine, identity);
        if (length > 0 && (size_t)length < sizeof name) {
            result = find_prefix(root, argv[1], name, pin, fields, count);
            if (result != 0)
                fprintf(stderr, "PCRE2 cache %s: %s/build/native-deps/%s\n",
                        result == missing ? "missing" : "invalid", argv[1], name);
        }
    } else {
        fputs("Invalid PCRE2 pin, producer or toolchain inputs\n", stderr);
    }
    free(sdk_path);
    json_object_put(pin);
    close(root);
    return result;
}
