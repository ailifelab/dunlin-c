#ifndef DUNLIN_COMPACT_REQUEST_PROMPT_H
#define DUNLIN_COMPACT_REQUEST_PROMPT_H

#include "dunlin/compact/model.h"

#ifdef __cplusplus
extern "C" {
#endif

struct json_object;
/* Build the model-visible profile request without I/O, runtime state, budgeting
 * or eviction. profile NULL means empty; required_tool/result_prompt NULL disable
 * the respective additions (non-NULL empty strings enable them). tools is NULL or
 * a schema array; history must be an array. Inputs are borrowed and must remain
 * stable for this synchronous call. No input JSON values are logically mutated.
 *
 * All three output slots are required and must be distinct. On success *request
 * owns one reference, including when it reuses history. Release it with
 * json_object_put. *system and *followup borrow children from *request and remain
 * valid only while that request retains them. A first system message, or no
 * additions, reuses history and returns NULL system/followup. Other history
 * entries are shared by reference, not deep-copied.
 *
 * On failure all provided output slots are NULL. INVALID covers bad arguments
 * and failure to allocate the required-tool instruction buffer (legacy status);
 * other allocation/assembly failures return LIMIT. error may be NULL; when its
 * size is nonzero a failure writes a bounded diagnostic. No error text includes
 * input contents. Success leaves error unchanged. Reentrant for independent
 * inputs; synchronize shared json-c objects/refcounts and all concurrent writers
 * externally. Output slots must not overlap input storage or error storage.
 */
dunlin_model_status dunlin_request_prompt(const char *profile,
    const char *required_tool, const char *result_prompt,
    struct json_object *history, struct json_object *tools,
    struct json_object **request, struct json_object **system,
    struct json_object **followup, char *error, size_t size);

#ifdef __cplusplus
}
#endif
#endif
