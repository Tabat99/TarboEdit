/* Headless tests for preflight arithmetic and line-ending handling. */
#include "bulk-edit.h"
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void edits(void)
{
    size_t result = 0;
    assert(bulk_result_size(8, 3, 5, 10, &result) && result == 10);
    assert(!bulk_result_size(8, 3, 6, 10, &result));
    assert(!bulk_result_size(8, 9, 0, 10, &result));
    assert(!bulk_result_size(SIZE_MAX, 0, 1, SIZE_MAX, NULL));
    assert(bulk_result_size(SIZE_MAX, SIZE_MAX, 0, 10, &result) && result == 0);
    assert(!bulk_growth_fits(6, 3, 2, 10));
    assert(bulk_growth_fits(6, 2, 2, 10));
    assert(!bulk_growth_fits(0, SIZE_MAX, 2, SIZE_MAX));
    assert(bulk_growth_fits(10, 100, 0, 10));
}

static void conversion(void)
{
    const char original[] = "a\r\nb\rc\n\xc3\xa9\r";
    char output[32];
    size_t size;
    assert(bulk_eol_size(original, strlen(original), false, sizeof(output) - 1, &size));
    bulk_eol_write(original, strlen(original), false, output);
    assert(strcmp(output, "a\nb\nc\n\xc3\xa9\n") == 0 && size == strlen(output));
    assert(bulk_eol_size(original, strlen(original), true, sizeof(output) - 1, &size));
    bulk_eol_write(original, strlen(original), true, output);
    assert(strcmp(output, "a\r\nb\r\nc\r\n\xc3\xa9\r\n") == 0 && size == strlen(output));
    assert(!bulk_eol_size(original, strlen(original), true, size - 1, &size));
    assert(bulk_eol_size("", 0, true, 0, &size) && !size);
}

static void boundary(void)
{
    EolScan scan = {0};
    bulk_eol_scan(&scan, "abc\r", 4);
    bulk_eol_scan(&scan, "\nxyz\r", 5);
    bulk_eol_scan(&scan, "\n", 1);
    assert(bulk_eol_finish(&scan) == EOL_CRLF);
    scan = (EolScan){0};
    bulk_eol_scan(&scan, "x\r", 2);
    assert(bulk_eol_finish(&scan) == EOL_CR);
    scan = (EolScan){0};
    bulk_eol_scan(&scan, "\n\r", 2);
    bulk_eol_scan(&scan, "\n", 1);
    assert(bulk_eol_finish(&scan) == (EOL_LF | EOL_CRLF));
    scan = (EolScan){0};
    bulk_eol_scan(&scan, "hello", 5);
    assert(bulk_eol_finish(&scan) == 0);
}

static void size_limit(void)
{
    const size_t limit = 32u * 1024 * 1024;
    const size_t length = limit / 2 + 1;
    char *input = malloc(length);
    assert(input);
    memset(input, '\n', length);
    size_t result;
    assert(bulk_eol_size(input, length - 1, true, limit, &result) && result == limit);
    assert(!bulk_eol_size(input, length, true, limit, &result));
    assert(bulk_eol_size(input, length, false, limit, &result) && result == length);
    free(input);
}

int main(void)
{
    edits();
    conversion();
    boundary();
    size_limit();
    puts("4 bulk-edit safety tests passed");
    return 0;
}
