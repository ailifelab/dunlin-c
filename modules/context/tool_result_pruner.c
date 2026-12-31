#include "dunlin/compact/tool_result_pruner.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static int utf8_count(const char *s, size_t n, size_t *count) {
    size_t total = 0;
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)s[i++];
        if (c < 0x80) { total++; continue; }
        int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
        if (extra < 0 || i + (size_t)extra > n || c > 0xF4) return 0;
        if (c == 0xC0 || c == 0xC1) return 0;
        unsigned char d = (unsigned char)s[i];
        if ((c == 0xE0 && d < 0xA0) || (c == 0xED && d >= 0xA0) ||
            (c == 0xF0 && d < 0x90) || (c == 0xF4 && d >= 0x90)) return 0;
        for (int k = 0; k < extra; k++)
            if (((unsigned char)s[i++] & 0xC0) != 0x80) return 0;
        total++;
    }
    *count = total;
    return 1;
}

static size_t marker_chars(void) {
    return sizeof(DC_TOOL_RESULT_PRUNE_MARKER) - 1;
}

void dc_tool_result_pruner_defaults(dc_tool_result_pruner_config *config) {
    if (!config) return;
    config->threshold_chars = 8192;
    config->head_chars = 4096;
    config->tail_chars = 1024;
}

int dc_tool_result_pruner_validate_config(const dc_tool_result_pruner_config *config,
    char *error, size_t size) {
    if (!config || !config->threshold_chars) {
        if (error && size) snprintf(error, size, "toolResultPruner: thresholdChars must be a positive integer");
        return 0;
    }
    size_t marker = marker_chars();
    if (config->head_chars > config->threshold_chars ||
        marker > config->threshold_chars - config->head_chars ||
        config->tail_chars > config->threshold_chars - config->head_chars - marker) {
        if (error && size)
            snprintf(error, size, "toolResultPruner: headChars + marker + tailChars (%zu) must be at most thresholdChars (%zu)",
                     config->head_chars + marker + config->tail_chars, config->threshold_chars);
        return 0;
    }
    return 1;
}

size_t dc_tool_result_pruner_code_points(const char *text, size_t length) {
    size_t count = 0;
    if (!text || !utf8_count(text, length, &count)) return SIZE_MAX;
    return count;
}

static size_t byte_offset_for_cp(const char *s, size_t n, size_t cp) {
    size_t i = 0;
    while (i < n && cp) {
        unsigned char c = (unsigned char)s[i];
        i += c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        cp--;
    }
    return i;
}

int dc_tool_result_pruner_prune_text(const char *text, size_t length,
    const dc_tool_result_pruner_config *config,
    char **out, size_t *out_length, size_t *chars_before, size_t *chars_after,
    char *error, size_t size) {
    if (out) *out = NULL;
    if (!config || !out || !out_length || !chars_before || !chars_after || !text) {
        if (error && size) snprintf(error, size, "toolResultPruner: invalid argument");
        return -1;
    }
    if (!dc_tool_result_pruner_validate_config(config, error, size)) return -1;
    size_t before = 0;
    if (!utf8_count(text, length, &before)) {
        if (error && size) snprintf(error, size, "toolResultPruner: invalid UTF-8 text");
        return -1;
    }
    *chars_before = before;
    if (before <= config->threshold_chars) {
        *out_length = length;
        *chars_after = before;
        return 0;
    }
    size_t marker_len = sizeof(DC_TOOL_RESULT_PRUNE_MARKER) - 1;
    size_t head_bytes = byte_offset_for_cp(text, length, config->head_chars);
    size_t tail_start = byte_offset_for_cp(text, length, before - config->tail_chars);
    if (head_bytes > tail_start) {
        if (error && size) snprintf(error, size, "toolResultPruner: head/tail overlap");
        return -1;
    }
    size_t tail_bytes = length - tail_start;
    size_t total = head_bytes + marker_len + tail_bytes;
    char *result = malloc(total + 1);
    if (!result) {
        if (error && size) snprintf(error, size, "toolResultPruner: out of memory");
        return -1;
    }
    if (head_bytes) memcpy(result, text, head_bytes);
    memcpy(result + head_bytes, DC_TOOL_RESULT_PRUNE_MARKER, marker_len);
    if (tail_bytes) memcpy(result + head_bytes + marker_len, text + tail_start, tail_bytes);
    result[total] = 0;
    size_t after = config->head_chars + marker_chars() + config->tail_chars;
    if (after > config->threshold_chars || after >= before) {
        free(result);
        if (error && size) snprintf(error, size, "toolResultPruner: replacement must be smaller and within threshold");
        return -1;
    }
    *out = result;
    *out_length = total;
    *chars_after = after;
    return 1;
}
