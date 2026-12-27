/*
 * Line cleanup and sorting commands, plus line-ending inspection and
 * conversion.
 */

#ifndef TARBOEDIT_LINE_OPS_H
#define TARBOEDIT_LINE_OPS_H

#include <gtk/gtk.h>
#include <gio/gio.h>

typedef enum {
    REMOVE_EMPTY, REMOVE_BLANK, REMOVE_DUPLICATES, TRIM_TRAILING, SORT_ASCENDING, SORT_DESCENDING
} LineOperation;

/* Apply cleanup or sorting to whole selected lines or the entire buffer. */
gboolean line_operation(GtkTextBuffer *buffer, LineOperation operation, GError **error);
/* Classify the buffer as LF, CRLF, CR, mixed, or containing no line endings. */
const char *line_ending_name(GtkTextBuffer *buffer);
/* Rewrite recognised separators as LF or CRLF without changing other text. */
gboolean convert_line_endings(GtkTextBuffer *buffer, gboolean crlf, GError **error);

/* Toggle a language line comment on the current line or selection. */
gboolean toggle_line_comments(GtkTextBuffer *buffer, const char *marker, GError **error);
/* Check selection and potential growth before invoking GTK indentation. */
gboolean line_indent_allowed(GtkTextBuffer *buffer, guint width, gboolean unindent, GError **error);

#endif
