#include "dunlin/context_recent_turns.h"

#include <assert.h>
#include <stdio.h>

typedef struct {
    const dc_recent_turn_row *rows;
    size_t count, reads, missing, cancel_after;
} fixture;

static int read_row(void *user, size_t index, dc_recent_turn_row *row)
{
    fixture *f = user;
    assert(f->reads < f->count && index == f->count - f->reads - 1);
    ++f->reads;
    if (index == f->missing)
        return 0;
    if (f->rows)
        *row = f->rows[index];
    else
        row->user_role = index == 0 || index == f->count - 1;
    return 1;
}

static int cancelled(void *user)
{
    fixture *f = user;
    return f->reads >= f->cancel_after;
}

static void expect(fixture f, size_t retain, size_t budget,
    dc_recent_turns_status status, size_t boundary, size_t reads)
{
    size_t cut = SIZE_MAX;
    dc_recent_turn_reader reader = {&f, read_row, cancelled};
    assert(dc_context_recent_turns(&reader, f.count, retain, budget, &cut) == status);
    assert(f.reads == reads);
    assert(cut == (status == DC_RECENT_TURNS_OK ? boundary : SIZE_MAX));
}

int main(void)
{
    dc_recent_turn_row rows[] = {
        {0}, /* system */
        {.user_role = 1},
        {0}, /* older answer */
        {.user_role = 1, .has_attachment_parent = 1, .attachment_parent = 99},
        {.user_role = 1, .has_attachment_parent = 1, .attachment_parent = 0},
        {.user_role = 1, .has_attachment_parent = 1, .attachment_parent = 0},
        {.user_role = 1, .has_source_sequence = 1, .source_sequence = 0},
        {0}, /* tool proposal */
        {0}, /* closed tool receipt */
        {.user_role = 1, .tool_attribution = 1},
        {.user_role = 1, .step_input = 1},
        {0}, /* answer */
        {.user_role = 1},
    };
    size_t count = sizeof rows / sizeof *rows;
    fixture f = {rows, count, 0, SIZE_MAX, SIZE_MAX};
    expect(f, 2, 10, DC_RECENT_TURNS_OK, 4, 10);
    expect(f, 1, 3, DC_RECENT_TURNS_OK, 12, 3);
    expect(f, 3, count, DC_RECENT_TURNS_OK, 0, count);
    expect(f, 4, count, DC_RECENT_TURNS_OK, 0, count);
    expect(f, 0, count, DC_RECENT_TURNS_INVALID, 0, 0);
    expect(f, 2, 0, DC_RECENT_TURNS_EXHAUSTED, 0, 0);
    expect(f, 2, 9, DC_RECENT_TURNS_EXHAUSTED, 0, 9);
    f.missing = 5;
    expect(f, 2, count, DC_RECENT_TURNS_UNAVAILABLE, 0, 8);
    f.missing = 3;
    expect(f, 2, count, DC_RECENT_TURNS_UNAVAILABLE, 0, 10);
    f.missing = SIZE_MAX;
    f.cancel_after = 0;
    expect(f, 2, count, DC_RECENT_TURNS_CANCELLED, 0, 0);
    f.cancel_after = 10; /* Cancellation during the last needed read. */
    expect(f, 2, 10, DC_RECENT_TURNS_CANCELLED, 0, 10);
    f.cancel_after = SIZE_MAX;
    rows[6].has_source_sequence = 0; /* Missing ID differs from sequence zero. */
    expect(f, 2, 8, DC_RECENT_TURNS_OK, 6, 8);

    dc_recent_turn_row sparse[] = {
        {.user_role = 1, .has_attachment_parent = 1, .attachment_parent = 5},
        {0},
        {.user_role = 1, .has_source_sequence = 1, .source_sequence = 5},
    };
    f = (fixture){sparse, 3, 0, SIZE_MAX, SIZE_MAX};
    expect(f, 1, 3, DC_RECENT_TURNS_OK, 2, 3); /* Attachments must be adjacent. */
    sparse[0].user_role = 0;
    expect(f, 1, 3, DC_RECENT_TURNS_OK, 0, 3);
    sparse[1] = sparse[0];
    expect(f, 1, 3, DC_RECENT_TURNS_OK, 0, 3); /* All earlier rows belong to the question. */
    size_t output = 17;
    assert(dc_context_recent_turns(NULL, 0, 1, 0, &output) == DC_RECENT_TURNS_INVALID);
    assert(output == 17);
    expect((fixture){NULL, 0, 0, SIZE_MAX, SIZE_MAX}, 1, 0, DC_RECENT_TURNS_OK, 0, 0);
    expect((fixture){NULL, 100000, 0, SIZE_MAX, SIZE_MAX},
        1, 100000, DC_RECENT_TURNS_OK, 99999, 100000);

    puts("PASS recent-turn boundary, ownership, attribution, step inputs, no cut, work budget, unavailable and cancellation");
}
