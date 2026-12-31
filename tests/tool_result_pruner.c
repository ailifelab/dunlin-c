/* DSH rc.3 compaction-tool-result-pruner 契约回归：默认值、配置校验、Unicode 码点切片与固定标记。 */
#include "dunlin/compact/tool_result_pruner.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    dc_tool_result_pruner_config config;
    dc_tool_result_pruner_defaults(&config);
    assert(config.threshold_chars == 8192 && config.head_chars == 4096 && config.tail_chars == 1024);
    char error[256];
    assert(dc_tool_result_pruner_validate_config(&config, error, sizeof error));
    assert(dc_tool_result_pruner_code_points("a\xf0\x9f\x98\x80" "b", 6) == 3);
    assert(dc_tool_result_pruner_code_points("\xff", 1) == SIZE_MAX);
    size_t marker_chars = dc_tool_result_pruner_code_points(DC_TOOL_RESULT_PRUNE_MARKER,
        sizeof(DC_TOOL_RESULT_PRUNE_MARKER) - 1);

    dc_tool_result_pruner_config bad = {0, 0, 0};
    assert(!dc_tool_result_pruner_validate_config(&bad, error, sizeof error));
    bad = config; bad.head_chars = config.threshold_chars;
    assert(!dc_tool_result_pruner_validate_config(&bad, error, sizeof error));
    bad = config; bad.threshold_chars = marker_chars; bad.head_chars = 0; bad.tail_chars = 0;
    assert(dc_tool_result_pruner_validate_config(&bad, error, sizeof error));
    bad.threshold_chars = marker_chars - 1;
    assert(!dc_tool_result_pruner_validate_config(&bad, error, sizeof error));

    char *out = NULL; size_t out_len = 0, before = 0, after = 0;
    dc_tool_result_pruner_config small = {50, 4, 3};
    assert(dc_tool_result_pruner_prune_text("short", 5, &small, &out, &out_len, &before, &after, error, sizeof error) == 0);
    assert(out == NULL && before == 5 && after == 5);

    char emoji[61 * 4]; size_t used = 0;
    for (int i = 0; i < 60; i++) { memcpy(emoji + used, "\xf0\x9f\x98\x80", 4); used += 4; }
    assert(dc_tool_result_pruner_prune_text(emoji, used, &small, &out, &out_len, &before, &after, error, sizeof error) == 1);
    assert(before == 60 && after <= 50 && out_len < used);
    assert(memcmp(out, "\xf0\x9f\x98\x80\xf0\x9f\x98\x80\xf0\x9f\x98\x80\xf0\x9f\x98\x80", 16) == 0);
    assert(strstr(out, DC_TOOL_RESULT_PRUNE_MARKER) == out + 16);
    assert(memcmp(out + out_len - 12, "\xf0\x9f\x98\x80\xf0\x9f\x98\x80\xf0\x9f\x98\x80", 12) == 0);
    assert(!strstr(out, "\xef\xbf\xbd"));
    free(out); out = NULL;

    dc_tool_result_pruner_config marker_only = {marker_chars, 0, 0};
    char many[100]; memset(many, 'x', sizeof many);
    assert(dc_tool_result_pruner_prune_text(many, sizeof many, &marker_only, &out, &out_len, &before, &after, error, sizeof error) == 1);
    assert(strcmp(out, DC_TOOL_RESULT_PRUNE_MARKER) == 0 && after == marker_chars);
    free(out); out = NULL;

    assert(dc_tool_result_pruner_prune_text("\xff", 1, &small, &out, &out_len, &before, &after, error, sizeof error) == -1);
    puts("PASS DSH tool-result pruner defaults, validation, Unicode code-point slicing and marker");
    return 0;
}
