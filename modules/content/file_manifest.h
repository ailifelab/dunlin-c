#ifndef DUNLIN_FILE_MANIFEST_INTERNAL_H
#define DUNLIN_FILE_MANIFEST_INTERNAL_H
#include <json-c/json.h>
#include <stdint.h>
#include <string.h>

/* Private scan output only. Field order and bytewise path order both form
 * part of the stored package and Skill digests. Never sort a borrowed list. */
static inline int file_manifest_add(struct json_object *files, const char *path,
                                    const char *digest, size_t size)
{
    struct json_object *row=json_object_new_object();
    if (!row) return 0;
    const char *keys[]={"path","digest","size"};
    for (size_t i=0;i<3;i++) {
        struct json_object *value=i==2 ? json_object_new_int64((int64_t)size) :
            json_object_new_string(i ? digest : path);
        if (!value || json_object_object_add(row,keys[i],value)) {
            json_object_put(value);
            json_object_put(row);
            return 0;
        }
    }
    if (!json_object_array_add(files,row)) return 1;
    json_object_put(row);
    return 0;
}

static inline int file_manifest_compare(const void *a,const void *b)
{
    struct json_object *left=*(struct json_object *const *)a;
    struct json_object *right=*(struct json_object *const *)b;
    return strcmp(json_object_get_string(json_object_object_get(left,"path")),
                  json_object_get_string(json_object_object_get(right,"path")));
}

static inline const char *file_manifest_encode(struct json_object *files)
{
    json_object_array_sort(files,file_manifest_compare);
    return json_object_to_json_string_ext(files,JSON_C_TO_STRING_PLAIN);
}
#endif
