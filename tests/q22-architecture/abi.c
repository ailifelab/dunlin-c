/* 由 C 编译器单独计算边界布局。不能用 C++ 包装被测声明来掩盖链接错误。 */
#include <dunlin/agent_sdk.h>
#include <dunlin/compact/runtime.h>
#include <stddef.h>

const size_t *q22_c_layout(void) {
    static const size_t layout[] = {
        sizeof(dunlin_agent_sdk_v1), offsetof(dunlin_agent_sdk_v1, features),
        sizeof(ak_plugin), offsetof(ak_plugin, start), sizeof(ah_hooks), offsetof(ah_hooks, event),
        sizeof(dunlin_http_request_v2), offsetof(dunlin_http_request_v2, headers),
        sizeof(ah_result), offsetof(ah_result, text), sizeof(ah_agent), offsetof(ah_agent, hooks)
    };
    return layout;
}
