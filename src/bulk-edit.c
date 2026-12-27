#include "bulk-edit.h"

bool bulk_result_size(size_t original, size_t removed, size_t added, size_t limit, size_t *result)
{
    if (removed > original)
        return false;
    size_t remaining = original - removed;
    if (remaining > limit || added > limit - remaining)
        return false;
    if (result)
        *result = remaining + added;
    return true;
}

bool bulk_growth_fits(size_t original, size_t count, size_t per_item, size_t limit)
{
    if (original > limit)
        return false;
    return !per_item || count <= (limit - original) / per_item;
}

void bulk_eol_scan(EolScan *scan, const char *text, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        char ch = text[i];
        if (scan->pending_cr) {
            scan->pending_cr = false;
            if (ch == '\n') {
                scan->mask |= EOL_CRLF;
                continue;
            }
            scan->mask |= EOL_CR;
        }
        if (ch == '\r')
            scan->pending_cr = true;
        else if (ch == '\n')
            scan->mask |= EOL_LF;
        if (scan->mask & (scan->mask - 1))
            return; /* Classification cannot change from mixed. */
    }
}

unsigned bulk_eol_finish(EolScan *scan)
{
    if (scan->pending_cr) {
        scan->pending_cr = false;
        scan->mask |= EOL_CR;
    }
    return scan->mask;
}

bool bulk_eol_size(const char *text, size_t length, bool crlf, size_t limit, size_t *result)
{
    size_t size = 0;
    for (size_t i = 0; i < length; ++i) {
        size_t amount = 1;
        if (text[i] == '\r' || text[i] == '\n') {
            if (text[i] == '\r' && i + 1 < length && text[i + 1] == '\n')
                ++i;
            amount = crlf ? 2 : 1;
        }
        if (amount > limit - size)
            return false;
        size += amount;
    }
    *result = size;
    return true;
}

void bulk_eol_write(const char *text, size_t length, bool crlf, char *destination)
{
    for (size_t i = 0; i < length; ++i) {
        if (text[i] == '\r' || text[i] == '\n') {
            if (text[i] == '\r' && i + 1 < length && text[i + 1] == '\n')
                ++i;
            if (crlf)
                *destination++ = '\r';
            *destination++ = '\n';
        } else
            *destination++ = text[i];
    }
    *destination = '\0';
}
