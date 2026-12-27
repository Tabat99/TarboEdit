#include "bulk-edit-buffer.h"
#include <string.h>

static gboolean read_range(const GtkTextIter *start, const GtkTextIter *end,
                           gsize limit, gsize *size, GString *snapshot)
{
    int remaining = gtk_text_iter_get_offset(end) - gtk_text_iter_get_offset(start);
    if (remaining < 0 || (gsize)remaining > limit)
        return FALSE;
    gsize used = 0;
    GtkTextIter at = *start;
    while (remaining > 0) {
        int count = MIN(remaining, 16384);
        GtkTextIter next = at;
        gtk_text_iter_forward_chars(&next, count);
        g_autofree char *chunk = gtk_text_iter_get_text(&at, &next);
        gsize length = strlen(chunk);
        if (length > limit - used)
            return FALSE;
        used += length;
        if (snapshot)
            g_string_append_len(snapshot, chunk, length);
        at = next;
        remaining -= count;
    }
    if (size)
        *size = used;
    return TRUE;
}

gboolean bulk_buffer_range_size(const GtkTextIter *start, const GtkTextIter *end,
                                gsize limit, gsize *size)
{
    return read_range(start, end, limit, size, NULL);
}

gboolean bulk_buffer_size(GtkTextBuffer *buffer, gsize limit, gsize *size)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    return bulk_buffer_range_size(&start, &end, limit, size);
}

char *bulk_buffer_snapshot(const GtkTextIter *start, const GtkTextIter *end, gsize limit)
{
    g_autoptr(GString) text = g_string_new(NULL);
    if (!read_range(start, end, limit, NULL, text))
        return NULL;
    return g_string_free(g_steal_pointer(&text), FALSE);
}
