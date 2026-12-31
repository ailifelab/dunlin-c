#include <dunlin/agent_sdk.h>
#include <stdio.h>
#include <string.h>

static int rejected(const dunlin_agent_sdk_v1 *request)
{
    dunlin_agent_sdk_v1 result;
    unsigned char original[sizeof result];
    memset(&result, 0x5a, sizeof result);
    memcpy(original, &result, sizeof original);
    return dunlin_agent_sdk_check_v1(request, &result) == -1 &&
           !memcmp(original, &result, sizeof original);
}

int main(void)
{
    const dunlin_agent_sdk_v1 full = {sizeof full, DL_SDK_VERSION_V1, AK_ABI,
                                      DUNLIN_AGENT_ABI, DL_SDK_REQUIRED_V1};
    dunlin_agent_sdk_v1 in = full, actual;
    if (sizeof full != 24 || full.features != UINT64_C(0x1fff) ||
        !rejected(NULL) || dunlin_agent_sdk_check_v1(&in, NULL) != -1) return 1;
    in.struct_size--;
    if (!rejected(&in)) return 2;
    in.struct_size += 2;
    if (!rejected(&in)) return 3;
    in = full;
    in.abi_version++;
    if (!rejected(&in)) return 4;
    in = full;
    in.ak_abi++;
    if (!rejected(&in)) return 5;
    in = full;
    in.agent_abi++;
    if (!rejected(&in)) return 6;
    in = full;
    in.features |= UINT64_C(1) << 63;
    if (!rejected(&in)) return 7;
    const uint64_t prior = full.features | DL_SDK_FEATURE_SCHEDULE_FILES;
    if (prior != UINT64_C(0x3fff)) return 9;
    const uint64_t available = prior | DL_SDK_FEATURE_LOCAL_ACTION;
    if (available != UINT64_C(0x7fff)) return 10;
    for (uint64_t mask = 0; mask <= available; ++mask) {
        in.features = mask;
        if (dunlin_agent_sdk_check_v1(&in, &actual) ||
            actual.struct_size != full.struct_size || actual.abi_version != full.abi_version ||
            actual.ak_abi != full.ak_abi || actual.agent_abi != full.agent_abi ||
            actual.features != available) return 8;
    }
    puts("PASS SDK v1: all feature subsets, size, ABI and missing feature refusal before startup");
    return 0;
}
