#include "request_snapshot.h"
#include <json-c/json.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;

static J *get(J *object, const char *key)
{
    J *value = NULL;
    if (json_object_is_type(object, json_type_object))
        json_object_object_get_ex(object, key, &value);
    return value;
}

static char *copy_json(J *object)
{
    if (!object) return NULL;
    const char *text = json_object_to_json_string_ext(object, JSON_C_TO_STRING_PLAIN);
    if (!text) return NULL;
    size_t length = strlen(text);
    if (length == SIZE_MAX) return NULL;
    char *copy = malloc(length + 1);
    if (copy) memcpy(copy, text, length + 1);
    return copy;
}

/* parse_verbose has the same parsing semantics as parse, but distinguishes a
 * successful JSON null from a parse/allocation failure. */
static int parse(const char *text, J **out)
{
    *out = NULL;
    if (!text || strlen(text) >= INT_MAX) return 0;
    enum json_tokener_error error = json_tokener_success;
    *out = json_tokener_parse_verbose(text, &error);
    if (error == json_tokener_success) return 1;
    json_object_put(*out);
    *out = NULL;
    return 0;
}

static J *clone_json(J *object)
{
    char *text = copy_json(object);
    J *clone = NULL;
    if (text) parse(text, &clone);
    free(text);
    return clone;
}

/* On add failure json-c has not taken ownership. */
static int add(J *object, const char *key, J *value)
{
    if (json_object_object_add(object, key, value) == 0) return 1;
    json_object_put(value);
    return 0;
}

char *dc_request_profile_snapshot(J *cfg, const char *public_settings,
                                  int desktop_defaults)
{
    if (!json_object_is_type(cfg, json_type_object) || !public_settings) return NULL;
    J *identity = json_object_new_object();
    J *settings = NULL;
    char *result = NULL;
    if (!identity || !parse(public_settings, &settings)) goto done;
    if (!add(identity, "public_settings", settings)) goto done;
    J *effective = clone_json(cfg);
    if (!effective || !add(identity, "effective", effective)) goto done;
    J *messages = get(effective, "max_messages");
    if (desktop_defaults && !get(get(identity, "public_settings"), "max_messages") &&
        messages && json_object_is_type(messages, json_type_int) &&
        json_object_get_int64(messages) == 4096)
        json_object_object_del(effective, "max_messages");
    result = copy_json(identity);
done:
    json_object_put(identity);
    return result;
}

int dc_request_runtime_snapshot(J *cfg, const char *runtime_workspace,
                                const char *ptc_binding, J *context_policy,
                                char **runtime_config, char **run_snapshot)
{
    if (runtime_config) *runtime_config = NULL;
    if (run_snapshot) *run_snapshot = NULL;
    if (!runtime_config || !run_snapshot || runtime_config == run_snapshot ||
        !json_object_is_type(cfg, json_type_object) ||
        (runtime_workspace && strlen(runtime_workspace) >= INT_MAX) ||
        (ptc_binding && strlen(ptc_binding) >= INT_MAX)) return 0;

    J *audit = clone_json(cfg), *runtime = NULL;
    char *data = NULL, *snapshot = NULL;
    int ok = 0;
    if (!audit) goto done;
    runtime = clone_json(cfg);
    if (!runtime) goto done;
    if (runtime_workspace) {
        J *workspace = json_object_new_string(runtime_workspace);
        if (!workspace || !add(runtime, "workspace", workspace)) goto done;
    }
    if (ptc_binding) {
        J *binding = json_object_new_string(ptc_binding);
        if (!binding || !add(audit, "_ptc_host_policy", binding)) goto done;
    }
    if (context_policy) {
        J *policy = clone_json(context_policy);
        if (!policy || !add(audit, "_context_policy", policy)) goto done;
    }

    static const char *const metadata[] = {
        "desktop_knowledge", "_knowledge_snapshot", "_frozen_skills",
        "_extension_catalog", "_extension_attachments", "_mcp_catalog",
        "_mcp_resource_attachments", "_mcp_base_output_bytes", "_extension_context",
        "_public_settings", "_public_settings_raw", "_tool_policy",
        "_permission_mode", "_workspace_binding", "_background_jobs", "_web_fetch",
#ifdef __linux__
        /* 仅保存在桌面回合快照中，通用运行时不接收目录权限和作业查询策略。 */
        "_unbound_job_queries",
#endif
        "_web_search_revision", "_web_search_display", "_web_fetch_http_errors",
        "_web_fetch_redirect", "_web_fetch_display", "_ordinary_delegation",
        "_media_projection", "desktop_input_modalities", "desktop_profile_id",
        "desktop_credential_revision", "desktop_credential_id", "desktop_provider_id",
        "desktop_file_profile", "desktop_inbox_profile", "desktop_persistent_shell",
        "_persistent_shell_enabled", "desktop_followup_basis", "desktop_terminal_review",
        "desktop_native_round_budget", "_desktop_turn_defaults", "desktop_ptc_only",
        "desktop_retry_policy", "desktop_attachment_queue"
    };
    for (size_t i = 0; i < sizeof metadata / sizeof metadata[0]; ++i)
        json_object_object_del(runtime, metadata[i]);
    data = copy_json(runtime);
    if (!data) goto done;
    snapshot = copy_json(audit);
    if (!snapshot) goto done;
    *runtime_config = data;
    *run_snapshot = snapshot;
    data = snapshot = NULL;
    ok = 1;
done:
    free(data);
    free(snapshot);
    json_object_put(runtime);
    json_object_put(audit);
    return ok;
}
