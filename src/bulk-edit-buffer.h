/* Bounded GTK text-buffer reads, without an unbounded temporary allocation. */
#ifndef TARBOEDIT_BULK_EDIT_BUFFER_H
#define TARBOEDIT_BULK_EDIT_BUFFER_H
#include <gtk/gtk.h>

gboolean bulk_buffer_range_size(const GtkTextIter *start, const GtkTextIter *end,
                                gsize limit, gsize *size);
gboolean bulk_buffer_size(GtkTextBuffer *buffer, gsize limit, gsize *size);
char *bulk_buffer_snapshot(const GtkTextIter *start, const GtkTextIter *end, gsize limit);
#endif
