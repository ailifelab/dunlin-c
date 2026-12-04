#include "dunlin/model_capabilities.h"
#include <json-c/json_object.h>
#include <cassert>
#include <cstdio>
#include <cstring>

int main()
{
    const dc_model_capabilities_binding binding = {"independent-provider", "model", "deployment", "protocol-v1"};
    dc_model_capabilities_facts facts = {};
    facts.context_limit = INT64_MAX;
    facts.input_modalities = DC_MODEL_CAPABILITIES_TEXT | DC_MODEL_CAPABILITIES_IMAGE;
    facts.source = {DC_MODEL_CAPABILITIES_DEPLOYMENT_CONFIRMED, "host-observation-v1", 123};
    json_object *record = dc_model_capabilities_encode(&binding, &facts); assert(record);
    dc_model_capabilities_facts borrowed = {};
    assert(dc_model_capabilities_decode(record, &binding, &borrowed));
    assert(borrowed.context_limit == INT64_MAX && !borrowed.input_limit && !borrowed.output_limit);
    assert(borrowed.source.kind == facts.source.kind && !std::strcmp(borrowed.source.revision, facts.source.revision));
    char revision[65]; assert(dc_model_capabilities_fingerprint(record, &binding, revision)); assert(std::strlen(revision) == 64);
    auto other = binding; other.deployment_id = "different-deployment";
    auto old = borrowed; assert(!dc_model_capabilities_decode(record, &other, &borrowed));
    assert(borrowed.source.revision == old.source.revision && borrowed.context_limit == old.context_limit);
    assert(!dc_model_capabilities_fingerprint(record, &other, revision));
    json_object_put(record);
    std::puts("PASS independent C++17 host links unchanged canonical C module + existing content hash + JSON-C; injects binding/facts; roundtrip/int64/unknown/deployment rejection/fingerprint; no app or registry");
}
