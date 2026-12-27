#include "folding-limits.h"
#include <stdlib.h>

bool fold_scan_allowed(int chars, int lines)
{
    return chars >= 0 && chars <= FOLD_CHAR_LIMIT && lines >= 0 && lines <= FOLD_LINE_LIMIT;
}

static int span_order(const void *a, const void *b)
{
    const FoldSpan *left = a, *right = b;
    return (left->start > right->start) - (left->start < right->start);
}

size_t fold_merge_spans(FoldSpan *spans, size_t count)
{
    if (!count)
        return 0;
    qsort(spans, count, sizeof(*spans), span_order);
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        FoldSpan span = spans[i];
        if (span.start < 0 || span.end <= span.start)
            continue;
        if (used && spans[used - 1].end >= span.start) {
            if (span.end > spans[used - 1].end)
                spans[used - 1].end = span.end;
        } else
            spans[used++] = span;
    }
    return used;
}
