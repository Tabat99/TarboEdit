/* Headless boundary and interval-union regression tests. */
#include "folding-limits.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static void scan_limits(void)
{
    assert(fold_scan_allowed(0, 1));
    assert(fold_scan_allowed(FOLD_CHAR_LIMIT, FOLD_LINE_LIMIT));
    assert(!fold_scan_allowed(FOLD_CHAR_LIMIT + 1, 1));
    assert(!fold_scan_allowed(1, FOLD_LINE_LIMIT + 1));
    assert(!fold_scan_allowed(-1, 1));
}

static void nested_and_adjacent(void)
{
    FoldSpan spans[] = {{20, 30}, {5, 100}, {1, 5}, {60, 80}, {99, 120},
                        {150, 160}, {150, 155}, {165, 170}};
    size_t count = fold_merge_spans(spans, sizeof(spans) / sizeof(spans[0]));
    assert(count == 3);
    assert(spans[0].start == 1 && spans[0].end == 120);
    assert(spans[1].start == 150 && spans[1].end == 160);
    assert(spans[2].start == 165 && spans[2].end == 170);
}

static void invalid_and_empty(void)
{
    assert(fold_merge_spans(NULL, 0) == 0);
    FoldSpan spans[] = {{-1, 5}, {10, 10}, {7, 3}, {12, 15}};
    assert(fold_merge_spans(spans, 4) == 1);
    assert(spans[0].start == 12 && spans[0].end == 15);
}

static void many_nested(void)
{
    FoldSpan *spans = malloc(FOLD_RANGE_LIMIT * sizeof(*spans));
    assert(spans);
    for (size_t i = 0; i < FOLD_RANGE_LIMIT; ++i)
        spans[i] = (FoldSpan){(int)i, (int)(2 * FOLD_RANGE_LIMIT - i)};
    assert(fold_merge_spans(spans, FOLD_RANGE_LIMIT) == 1);
    assert(spans[0].start == 0 && spans[0].end == 2 * (int)FOLD_RANGE_LIMIT);
    free(spans);
}

static void preserve_coverage(void)
{
    unsigned seed = 1729;
    for (unsigned trial = 0; trial < 200; ++trial) {
        bool covered[128] = {false};
        FoldSpan spans[24];
        for (unsigned i = 0; i < 24; ++i) {
            seed = seed * 1664525u + 1013904223u;
            int start = (int)((seed >> 16) % 128);
            seed = seed * 1664525u + 1013904223u;
            int end = start + (int)((seed >> 16) % 12);
            if (end > 128)
                end = 128;
            spans[i] = (FoldSpan){start, end};
            for (int j = start; j < end; ++j)
                covered[j] = true;
        }
        size_t count = fold_merge_spans(spans, 24);
        bool merged[128] = {false};
        for (size_t i = 0; i < count; ++i) {
            if (i)
                assert(spans[i - 1].end < spans[i].start);
            for (int j = spans[i].start; j < spans[i].end; ++j)
                merged[j] = true;
        }
        for (unsigned i = 0; i < 128; ++i)
            assert(covered[i] == merged[i]);
    }
}

int main(void)
{
    scan_limits();
    nested_and_adjacent();
    invalid_and_empty();
    many_nested();
    preserve_coverage();
    puts("5 folding safety tests passed");
    return 0;
}
