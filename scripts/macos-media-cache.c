#include "macos-build-cache.h"

static const char media_pin[] = "vendor/media-curl/pin.json";
static const char media_builder[] = "scripts/build-media-curl.py";

static bool verify_artifacts(int prefix, struct json_object *artifacts) {
    const size_t limit = 128;
    if (!json_object_is_type(artifacts, json_type_array) ||
        json_object_array_length(artifacts) > limit) return false;

    int lib = openat(prefix, "lib", directory_flags);
    int include = openat(prefix, "include", directory_flags);
    int curl = include < 0 ? -1 : openat(include, "curl", directory_flags);
    const char *const header_directory[] = {"curl"};
    const char *headers[128];
    size_t header_count = 0;
    bool have_archive = false, have_notice = false, have_curl_h = false;
    bool valid = lib >= 0 && curl >= 0 && directory_entries(include, header_directory, 1, true);
    const char header_prefix[] = "include/curl/";
    for (size_t i = 0; valid && i < json_object_array_length(artifacts); ++i) {
        struct json_object *entry = json_object_array_get_idx(artifacts, i);
        const char *path = string_member(entry, "path");
        if (!path) {
            valid = false;
            break;
        }

        const char *name = path;
        int dir = prefix;
        if (strcmp(path, "COPYING") == 0 && !have_notice) {
            have_notice = true;
        } else if (strcmp(path, "lib/libcurl.a") == 0 && !have_archive) {
            have_archive = true;
            dir = lib;
            name = "libcurl.a";
        } else if (strncmp(path, header_prefix, sizeof header_prefix - 1) == 0) {
            dir = curl;
            name = path + sizeof header_prefix - 1;
            size_t length = strlen(name);
            if (length < 3 || strchr(name, '/') || strcmp(name + length - 2, ".h") != 0) {
                valid = false;
                break;
            }
            headers[header_count++] = name;
            if (strcmp(name, "curl.h") == 0) have_curl_h = true;
        } else {
            valid = false;
            break;
        }
        char digest[65];
        valid = file_digest(dir, name, digest) && string_matches(entry, "sha256", digest);
    }
    valid = valid && have_archive && have_notice && have_curl_h &&
            directory_entries(curl, headers, header_count, true);
    if (curl >= 0) close(curl);
    if (include >= 0) close(include);
    if (lib >= 0) close(lib);
    return valid;
}

static int verify_prefix(int base, const char *name, const struct key_field *fields, size_t count) {
    int prefix = openat(base, name, directory_flags);
    if (prefix < 0) return errno == ENOENT ? missing : invalid;
    int result = invalid;
    if (directory_entries(base, &name, 1, false)) {
        struct stat info;
        if (fstatat(prefix, "manifest.json", &info, AT_SYMLINK_NOFOLLOW) < 0) {
            if (errno == ENOENT) result = missing;
        } else {
            struct json_object *manifest = read_json(prefix, "manifest.json", NULL);
            struct json_object *key = member(manifest, "key");
            bool valid = json_object_is_type(key, json_type_object) &&
                         (size_t)json_object_object_length(key) == count;
            for (size_t i = 0; valid && i < count; ++i)
                valid = string_matches(key, fields[i].name, fields[i].value);
            if (valid && verify_artifacts(prefix, member(manifest, "artifacts"))) result = 0;
            json_object_put(manifest);
        }
    }
    close(prefix);
    return result;
}

int main(int argc, char **argv) {
    struct utsname host;
    if (argc != 2 || uname(&host) != 0 || strcmp(host.sysname, "Darwin") != 0 ||
        (strcmp(host.machine, "arm64") != 0 && strcmp(host.machine, "x86_64") != 0)) {
        fputs("Media cache verifier requires a Darwin host and repository root\n", stderr);
        return invalid;
    }

    int root = open(argv[1], directory_flags);
    int build = root < 0 ? -1 : openat(root, "build", directory_flags);
    int base = build < 0 ? -1 : openat(build, "native-deps", directory_flags);
    int native = base < 0 ? -1 : openat(base, "macos26", directory_flags);

    char pin_hash[65], builder_hash[65], native_hash[65], identity[65];
    // Python's existing fingerprint sorts these keys and uses default separators.
    const struct key_field fields[] = {
        {"arch", host.machine},
        {"builder", builder_hash},
        {"native_dependencies", native_hash},
        {"pin", pin_hash}
    };
    size_t count = sizeof fields / sizeof *fields;
    int result = invalid;
    if (native >= 0 && file_digest(root, media_pin, pin_hash) &&
        file_digest(root, media_builder, builder_hash) &&
        file_digest(native, "manifest.json", native_hash) &&
        derive_identity(fields, count, identity)) {
        char name[sizeof "media-curl-" + 16];
        snprintf(name, sizeof name, "media-curl-%.16s", identity);
        result = verify_prefix(base, name, fields, count);
        if (result == 0) {
            if (printf("%s/build/native-deps/%s\n", argv[1], name) < 0 || fflush(stdout) != 0)
                result = invalid;
        } else {
            fprintf(stderr, "Media dependency cache %s: %s/build/native-deps/%s\n",
                    result == missing ? "missing" : "invalid", argv[1], name);
        }
    } else {
        fputs("Invalid media pin, producer or native dependency manifest\n", stderr);
    }

    if (native >= 0) close(native);
    if (base >= 0) close(base);
    if (build >= 0) close(build);
    if (root >= 0) close(root);
    return result;
}
