/* GTK-independent bounds and line-ending operations for bulk edits. */
#ifndef TARBOEDIT_BULK_EDIT_H
#define TARBOEDIT_BULK_EDIT_H
#include <stdbool.h>
#include <stddef.h>

#define BULK_CLEANUP_LINE_LIMIT 200000u
#define BULK_EDIT_COUNT_LIMIT 25000u

bool bulk_result_size(size_t original, size_t removed, size_t added, size_t limit, size_t *result);
bool bulk_growth_fits(size_t original, size_t count, size_t per_item, size_t limit);

enum { EOL_LF = 1, EOL_CRLF = 2, EOL_CR = 4 };
typedef struct {
    unsigned mask;
    bool pending_cr;
} EolScan;

void bulk_eol_scan(EolScan *scan, const char *text, size_t length);
unsigned bulk_eol_finish(EolScan *scan);
/* Calculate exact output size before allocating or changing any text. */
bool bulk_eol_size(const char *text, size_t length, bool crlf, size_t limit, size_t *result);
/* Destination must hold the measured size plus a terminator. */
void bulk_eol_write(const char *text, size_t length, bool crlf, char *destination);

#endif
