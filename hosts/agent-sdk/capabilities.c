#include "dunlin/agent_sdk.h"

int dunlin_agent_sdk_check_v1(const dunlin_agent_sdk_v1 *required,
                              dunlin_agent_sdk_v1 *actual)
{
    static const dunlin_agent_sdk_v1 sdk = {
        .struct_size = sizeof(dunlin_agent_sdk_v1),
        .abi_version = DL_SDK_VERSION_V1,
        .ak_abi = AK_ABI,
        .agent_abi = DUNLIN_AGENT_ABI,
        .features = DL_SDK_REQUIRED_V1 | DL_SDK_FEATURE_SCHEDULE_FILES |
                    DL_SDK_FEATURE_LOCAL_ACTION
    };

    /* 先核对固定布局，再读取其余字段。未知位与本包未提供的位一律拒绝。 */
    if (!required || !actual || required->struct_size != sdk.struct_size ||
        required->abi_version != sdk.abi_version || required->ak_abi != sdk.ak_abi ||
        required->agent_abi != sdk.agent_abi || (required->features & ~sdk.features))
        return -1;

    *actual = sdk;
    return 0;
}
