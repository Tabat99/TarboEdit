/* Bounded, GTK-independent folding policy and span coalescing. */
#ifndef TARBOEDIT_FOLDING_LIMITS_H
#define TARBOEDIT_FOLDING_LIMITS_H
#include <stdbool.h>
#include <stddef.h>

#define FOLD_CHAR_LIMIT 2000000
#define FOLD_LINE_LIMIT 100000
#define FOLD_LINE_CHAR_LIMIT 32768
#define FOLD_DEPTH_LIMIT 512u
#define FOLD_RANGE_LIMIT 20000u
#define FOLD_MARKER_LIMIT 100000u

typedef struct {
    int start, end;
} FoldSpan;

bool fold_scan_allowed(int chars, int lines);
/* Merge overlapping and adjacent nonempty spans in place. */
size_t fold_merge_spans(FoldSpan *spans, size_t count);

#endif
