#include "dunlin/context_excerpt.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int stop_after_two_reads(void *user)
{
    size_t *polls = user;
    return ++*polls > 2;
}

int main(void)
{
    const char text[] = "a中👍bcéxyz";
    const size_t length = sizeof text - 1;
    dc_context_excerpt result = {0};
    assert(dc_context_excerpt_v1(text, length, 6, 4, NULL, NULL, &result)
           == DC_CONTEXT_EXCERPT_CLIPPED);
    assert(result.head_length == 4 && memcmp(text, "a中", result.head_length) == 0);
    assert(result.tail_start == 9 && strcmp(text + result.tail_start, "céxyz") == 0);

    assert(dc_context_excerpt_v1(text, length, 4, 3, NULL, NULL, &result)
           == DC_CONTEXT_EXCERPT_CLIPPED);
    assert(result.head_length == 4 && result.tail_start == 12);
    assert(strcmp(text + result.tail_start, "xyz") == 0);
    assert(dc_context_excerpt_v1(text, length, length - 2, 0, NULL, NULL, &result)
           == DC_CONTEXT_EXCERPT_COMPLETE);
    assert(result.head_length == length && result.tail_start == length);

    result = (dc_context_excerpt){42, 43};
    assert(dc_context_excerpt_v1(text, length, 6, 3, NULL, NULL, &result)
           == DC_CONTEXT_EXCERPT_EXHAUSTED);
    assert(result.head_length == 42 && result.tail_start == 43);
    size_t polls = 0;
    assert(dc_context_excerpt_v1(text, length, 6, 4, stop_after_two_reads, &polls, &result)
           == DC_CONTEXT_EXCERPT_CANCELLED);
    assert(polls == 3 && result.head_length == 42 && result.tail_start == 43);
    assert(dc_context_excerpt_v1(NULL, 0, 1, 1, NULL, NULL, &result)
           == DC_CONTEXT_EXCERPT_INVALID);
    assert(result.head_length == 42 && result.tail_start == 43);
    puts("PASS exact UTF-8 excerpt ranges and unchanged output on cancellation, exhaustion and invalid input");
    return 0;
}
