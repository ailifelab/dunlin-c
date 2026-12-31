/* Some json-c 0.19 Release builds skip the final container free under
 * NDEBUG. Exercise the actual static library, including its print buffer.
 * No version check can distinguish a locally patched build. */
#include <json-c/json.h>
#include <malloc/malloc.h>
#include <string.h>

int main(void)
{
    static char text[128 * 1024];
    memset(text, 'a', sizeof text);
    malloc_statistics_t before, after;
    malloc_zone_statistics(NULL, &before);
    for (int i = 0; i < 4; ++i) {
        struct json_object *row = json_object_new_array();
        struct json_object *field = json_object_new_string_len(text, sizeof text);
        if (!row || !field || json_object_array_add(row, field) != 0 ||
            !json_object_to_json_string_ext(row, JSON_C_TO_STRING_PLAIN))
            return 1;
        json_object_put(row);
    }
    malloc_zone_statistics(NULL, &after);
    return after.size_in_use >= before.size_in_use + 4 * sizeof text;
}
