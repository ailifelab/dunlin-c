/* Compare the production text estimator with the pinned upstream estimator. */
#include "token_estimate.h"
#include <json-c/json.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    struct json_object *replay = json_object_from_file(argv[1]), *requests = NULL;
    if (!json_object_object_get_ex(replay, "requests", &requests) ||
        !json_object_is_type(requests, json_type_array)) {
        json_object_put(replay);
        return 1;
    }
    for (size_t i = 0; i < json_object_array_length(requests); i++) {
        struct json_object *request = json_object_array_get_idx(requests, i);
        struct json_object *messages = NULL, *tools = NULL;
        if (!json_object_object_get_ex(request, "messages", &messages) ||
            !json_object_is_type(messages, json_type_array)) {
            json_object_put(replay);
            return 1;
        }
        json_object_object_get_ex(request, "tools", &tools);
        printf("%zu %zu\n", dc_context_text_tokens(messages), dc_context_tool_tokens(tools));
    }
    json_object_put(replay);
    return 0;
}
