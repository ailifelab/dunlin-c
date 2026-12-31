/* 直接链接原组件：验证原生续接前缀经本地预算裁剪后重新准入，以及日志恢复时能定位被裁剪的旧回合。 */
#include "../modules/context/compaction.c"
#include "../dunlin-compact/runtime/history.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

void *dc_extensions_scope_enter(dc_store *s) { (void)s; return NULL; }
void dc_extensions_scope_leave(void *scope) { (void)scope; }
int dc_extension_strategy_pin_read(dc_store *s, J *reference, dc_extension_strategy_pin *pin) {
    (void)s; (void)reference; (void)pin; return 0;
}
J *dc_extension_strategy_request(dc_store *s, J *reference, const dc_hooks *hooks) {
    (void)s; (void)reference; (void)hooks; return NULL;
}
int dc_knowledge_authority_current(dc_knowledge_authority *authority) { (void)authority; return 1; }
const char *dc_knowledge_authority_detail(void) { return "test"; }
size_t dc_preparation_get(dc_store *s, const char *chat, int sequence, const char *text,
                          dc_source_span out[4]) {
    (void)s; (void)chat; (void)sequence; (void)text; (void)out; return 0;
}
J *dc_preparation_messages(dc_store *s, const char *chat) { (void)s; (void)chat; return NULL; }
int ah_os_random(void *buffer, size_t size) { memset(buffer, 0, size); return 1; }
int dunlin_model_url_valid(const char *url) { return url && *url; }
J *dunlin_json_parse(const char *bytes, size_t length) { (void)length; return bytes ? json_tokener_parse(bytes) : NULL; }
dunlin_model_status ahp_responses(const dunlin_model_config *c, const dunlin_protocol_options *o,
    J *a, J *b, const dunlin_model_events *e, J **f, char *g, size_t h) {
    (void)c;(void)o;(void)a;(void)b;(void)e;(void)f;(void)g;(void)h; return DUNLIN_MODEL_LIMIT;
}
dunlin_model_status ahp_anthropic(const dunlin_model_config *c, const dunlin_protocol_options *o,
    J *a, J *b, const dunlin_model_events *e, J **f, J **partial, char *g, size_t h) {
    (void)c;(void)o;(void)a;(void)b;(void)e;(void)f;(void)partial;(void)g;(void)h; return DUNLIN_MODEL_LIMIT;
}
dunlin_model_status ahp_ollama(const dunlin_model_config *c, const dunlin_protocol_options *o,
    J *a, J *b, const dunlin_model_events *e, J **f, char *g, size_t h) {
    (void)c;(void)o;(void)a;(void)b;(void)e;(void)f;(void)g;(void)h; return DUNLIN_MODEL_LIMIT;
}
dunlin_model_status ahp_gemini(const dunlin_model_config *c, const dunlin_protocol_options *o,
    J *a, J *b, const dunlin_model_events *e, J **f, char *g, size_t h) {
    (void)c;(void)o;(void)a;(void)b;(void)e;(void)f;(void)g;(void)h; return DUNLIN_MODEL_LIMIT;
}
dunlin_model_status ahp_chat(const dunlin_model_config *c, const dunlin_protocol_options *o,
    J *a, J *b, const dunlin_model_events *e, J **f, J **partial, char *g, size_t h) {
    (void)c;(void)o;(void)a;(void)b;(void)e;(void)f;(void)partial;(void)g;(void)h; return DUNLIN_MODEL_LIMIT;
}
dunlin_model_status ahp_proposal(const dunlin_model_config *c, const dunlin_protocol_options *o,
    J *a, J *b, const dunlin_model_events *e, J **f, J **partial, char *g, size_t h) {
    (void)c;(void)o;(void)a;(void)b;(void)e;(void)f;(void)partial;(void)g;(void)h; return DUNLIN_MODEL_LIMIT;
}
J *ahp_field(J *o, const char *name) {
    J *v = NULL; if (o) json_object_object_get_ex(o, name, &v); return v;
}
const char *ahp_str(J *o, const char *name) {
    J *v = ahp_field(o, name);
    return json_object_is_type(v, json_type_string) ? json_object_get_string(v) : NULL;
}
int ahp_is(const char *value, const char *expected) {
    return value && expected && !strcmp(value, expected);
}
int dunlin_reasoning_available(dunlin_reasoning_level level, unsigned capabilities, dunlin_protocol protocol) {
    (void)level; (void)capabilities; (void)protocol; return 0;
}
dunlin_model_status dunlin_protocol_proposal(const dunlin_model_config *c, const dunlin_protocol_options *o,
    J *a, J *b, const dunlin_model_events *e, J **f, char *g, size_t h) {
    (void)c;(void)o;(void)a;(void)b;(void)e;(void)f;(void)g;(void)h; return DUNLIN_MODEL_LIMIT;
}
const dunlin_http_v1 dunlin_curl_http = {0, NULL};
const dunlin_http_v2 dunlin_curl_http_v2 = {0, NULL};

static J *native_history(void) {
    J *history = json_object_new_array();
    json_object_array_add(history, message("user", "old completed question"));
    json_object_array_add(history, message("assistant", "old completed answer"));
    json_object_array_add(history, message("user", "current question"));
    J *assistant = json_tokener_parse(
        "{\"role\":\"assistant\",\"content\":\"\","
        "\"_dunlin_provider\":{\"protocol\":\"anthropic\",\"output\":[]},"
        "\"tool_calls\":[{\"id\":\"call-1\",\"type\":\"function\","
        "\"function\":{\"name\":\"shell\",\"arguments\":\"{}\"}}]}");
    assert(assistant);
    json_object_array_add(history, assistant);
    J *tool = message("tool", "command failed");
    assert(tool && gs_add(tool, "tool_call_id", json_object_new_string("call-1")));
    json_object_array_add(history, tool);
    return history;
}

int main(void) {
    dunlin_protocol_options options = {0};
    options.protocol = DUNLIN_PROTOCOL_ANTHROPIC;
    dunlin_model_events events = {0};
    char err[256] = {0};
    J *out = NULL;

    /* 1. 已准入后模拟 fits() 的整回合裁剪，应重新准入而不是报“续接历史校验失败”。 */
    J *history = native_history();
    dc_compactor c = {0};
    c.budget = 1 << 20;
    c.threshold = 0.8;
    c.shorten_tools = 0;
    dunlin_model_status first_status=project_native(&c, NULL, &options, history, NULL, &events, &out, err, sizeof err);
    if(first_status!=DUNLIN_MODEL_OK){fprintf(stderr,"first status=%d err=%s\n",(int)first_status,err);return 2;}
    assert(out && json_object_array_length(out) == 5);
    json_object_put(out); out = NULL;
    assert(dunlin_history_evict(&history));
    assert(json_object_array_length(history) == 3);
    err[0] = 0;
    assert(project_native(&c, NULL, &options, history, NULL, &events, &out, err, sizeof err) == DUNLIN_MODEL_OK);
    assert(out && json_object_array_length(out) == 3);
    json_object_put(out); out = NULL;

    /* 2. 持久日志仍含被裁剪的旧回合时，恢复应识别同一裁剪并保留续接视图。 */
    J *proof = json_object_get(c.projection_checkpoint);
    assert(proof);
    dc_compactor restored = {0};
    restored.budget = 1 << 20;
    restored.threshold = 0.8;
    restored.shorten_tools = 0;
    assert(dc_compactor_restore_projection(&restored, proof));
    json_object_put(proof);
    J *full = json_object_new_array();
    json_object_array_add(full, message("user", "old completed question"));
    json_object_array_add(full, message("assistant", "old completed answer"));
    for (size_t i = 0; i < json_object_array_length(history); i++)
        json_object_array_add(full, json_object_get(json_object_array_get_idx(history, i)));
    assert(load_admitted_view(&restored, full));
    J *view = NULL;
    assert(retain_admitted_view(&restored, full, NULL, &events, &view, err, sizeof err) == DUNLIN_MODEL_OK);
    assert(view && json_object_array_length(view) == 3);
    json_object_put(view);
    json_object_put(full);

    /* 3. 前缀内容被改写仍必须拒绝，不能把损坏当作裁剪。 */
    J *corrupt = native_history();
    dc_compactor strict = {0};
    strict.budget = 1 << 20;
    strict.threshold = 0.8;
    strict.shorten_tools = 0;
    assert(project_native(&strict, NULL, &options, corrupt, NULL, &events, &out, err, sizeof err) == DUNLIN_MODEL_OK);
    json_object_put(out); out = NULL;
    json_object_object_add(json_object_array_get_idx(corrupt, 1), "content",
                           json_object_new_string("tampered answer"));
    err[0] = 0;
    assert(project_native(&strict, NULL, &options, corrupt, NULL, &events, &out, err, sizeof err) == DUNLIN_MODEL_LIMIT);
    assert(strstr(err, "续接历史") != NULL);

    /* 4. 仅本次请求有效的临时输入（读取进度提示）变化或消失，不应判为续接历史损坏。 */
    J *transient=native_history();
    J *note=message("user", "progress note one");
    assert(note && gs_add(note, AH_STEP_INPUT_MESSAGE_KEY, json_object_new_boolean(1)));
    assert(gs_add(note, AH_TRANSIENT_INPUT_MESSAGE_KEY, json_object_new_boolean(1)));
    json_object_array_add(transient, json_object_get(note));
    dc_compactor live={0};
    live.budget=1<<20; live.threshold=0.8; live.shorten_tools=0;
    assert(project_native(&live,NULL,&options,transient,NULL,&events,&out,err,sizeof err)==DUNLIN_MODEL_OK);
    assert(out && json_object_array_length(out)==6);
    json_object_put(out); out=NULL;
    json_object_object_add(note,"content",json_object_new_string("progress note two"));
    assert(project_native(&live,NULL,&options,transient,NULL,&events,&out,err,sizeof err)==DUNLIN_MODEL_OK);
    assert(out && json_object_array_length(out)==6);
    json_object_put(out); out=NULL;
    json_object_array_del_idx(transient, json_object_array_length(transient)-1, 1);
    assert(project_native(&live,NULL,&options,transient,NULL,&events,&out,err,sizeof err)==DUNLIN_MODEL_OK);
    assert(out && json_object_array_length(out)==5);
    json_object_put(out); out=NULL;
    json_object_put(note); json_object_put(transient);
    json_object_put(live.admitted_view); json_object_put(live.admitted_input); json_object_put(live.admitted_guard); json_object_put(live.projection_checkpoint);

    /* 5. 失败修复请求：开头插入/替换 system 指令或只保留当前回合，不应判为续接历史损坏。 */
    J *repair_history=native_history();
    dc_compactor repair={0};
    repair.budget=1<<20; repair.threshold=0.8; repair.shorten_tools=0;
    assert(project_native(&repair,NULL,&options,repair_history,NULL,&events,&out,err,sizeof err)==DUNLIN_MODEL_OK);
    json_object_put(out); out=NULL;
    J *instr=message("system","第一版修复指令");
    J *narrow=json_object_new_array();
    json_object_array_add(narrow,json_object_get(instr));
    json_object_array_add(narrow,message("user","current follow-up"));
    J *old0=json_object_get(json_object_array_get_idx(repair_history,0));
    json_object_array_add(narrow,old0);
    /* 去掉上一轮首个 system 指令后应是旧历史的完整后缀；此处只验证首条 system 被替换 */
    J *with_instr=json_object_new_array();
    json_object_array_add(with_instr,message("system","第二版修复指令"));
    for(size_t i=0;i<json_object_array_length(repair_history);i++)json_object_array_add(with_instr,json_object_get(json_object_array_get_idx(repair_history,i)));
    assert(project_native(&repair,NULL,&options,with_instr,NULL,&events,&out,err,sizeof err)==DUNLIN_MODEL_OK);
    assert(out && json_object_array_length(out)==6);
    json_object_put(out); out=NULL;
    json_object_array_del_idx(with_instr,0,1);
    assert(project_native(&repair,NULL,&options,with_instr,NULL,&events,&out,err,sizeof err)==DUNLIN_MODEL_OK);
    assert(out && json_object_array_length(out)==5);
    json_object_put(out); out=NULL;
    json_object_put(with_instr);
    json_object_put(instr); json_object_put(narrow);
    json_object_put(repair.admitted_view); json_object_put(repair.admitted_input); json_object_put(repair.admitted_guard); json_object_put(repair.projection_checkpoint);
    json_object_put(repair_history);

    /* 6. 宿主构造只含指令与用户问题的合成请求视图（无旧 assistant/tool 行）可重新准入。 */
    J *synthetic_history=native_history();
    dc_compactor synthetic={0};
    synthetic.budget=1<<20; synthetic.threshold=0.8; synthetic.shorten_tools=0;
    assert(project_native(&synthetic,NULL,&options,synthetic_history,NULL,&events,&out,err,sizeof err)==DUNLIN_MODEL_OK);
    json_object_put(out); out=NULL;
    J *pair=json_object_new_array();
    json_object_array_add(pair,message("system","修复指令"));
    json_object_array_add(pair,message("user","原始问题"));
    assert(project_native(&synthetic,NULL,&options,pair,NULL,&events,&out,err,sizeof err)==DUNLIN_MODEL_OK);
    assert(out && json_object_array_length(out)==2 && synthetic.admitted_rows==2);
    json_object_put(out); out=NULL;
    json_object_put(pair);
    json_object_put(synthetic.admitted_view); json_object_put(synthetic.admitted_input); json_object_put(synthetic.admitted_guard); json_object_put(synthetic.projection_checkpoint);
    json_object_put(synthetic_history);

    json_object_put(corrupt);
    json_object_put(history);
    json_object_put(c.admitted_view); json_object_put(c.admitted_input); json_object_put(c.admitted_guard); json_object_put(c.projection_checkpoint);
    json_object_put(restored.admitted_view); json_object_put(restored.admitted_input); json_object_put(restored.admitted_guard); json_object_put(restored.projection_checkpoint);
    json_object_put(strict.admitted_view); json_object_put(strict.admitted_input); json_object_put(strict.admitted_guard); json_object_put(strict.projection_checkpoint);
    puts("PASS native continuation re-admits after complete-turn trim; transient request notes stay outside admitted prefix; journal restore locates trimmed prefix; content tampering still rejected");
    return 0;
}
