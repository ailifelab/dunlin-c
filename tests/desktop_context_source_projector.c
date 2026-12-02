/* Invoke the real local projector with an owned, deliberately transformed view. */
#include "../desktop/compaction.h"
#include "dunlin/compact/json.h"
#include <string.h>

int fixture_project_sources(dc_store *store, const char *chat, const char *raw)
{
    static const char settings[] =
        "{\"modelLimit\":2048,\"deploymentLimit\":0,\"selectedLimit\":2048,"
        "\"outputLimit\":256,\"requestedOutput\":128,\"reserve\":128,"
        "\"strategy\":\"recent\",\"automatic\":true,\"threshold\":0.25,"
        "\"retainTurns\":1,\"summaryOutput\":128}";
    struct json_object *policy = dunlin_json_parse(settings, sizeof settings - 1);
    struct json_object *history = dunlin_json_parse(raw, strlen(raw));
    struct json_object *tools = json_object_new_array(), *out = NULL;
    char error[256];
    dc_compactor *compactor = dc_compactor_open(store, chat, policy, 0, NULL, error, sizeof error);
    int result = 0;
    if(compactor && history && tools){
        const dunlin_context_projector_v1 *service = dc_compactor_service(compactor);
        dunlin_model_config model = {.model = "fixture-source-proof", .base_url = "http://127.0.0.1"};
        dunlin_protocol_options options = {.protocol = DUNLIN_PROTOCOL_CHAT};
        if(service->project(service->user, &model, &options, history, tools, NULL, &out,
                            error, sizeof error) == DUNLIN_MODEL_OK && out){
            result = out == history ? 1 : 2;
        }
    }
    dc_compactor_close(compactor);
    json_object_put(out);
    json_object_put(tools);
    json_object_put(history);
    json_object_put(policy);
    return result;
}
