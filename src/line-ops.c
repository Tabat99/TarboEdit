/*
 * Undoable line operations and line-ending handling. Operations use complete
 * selected lines, or the whole document when there is no selection. Line
 * separators are tracked separately from line contents.
 */

#include "line-ops.h"
#include "bulk-edit.h"
#include "bulk-edit-buffer.h"
#include "textfile.h"

#include <string.h>

/*
 * Replace a changed range as one undo group and restore the selection or
 * cursor.
 */
static void replace_range(GtkTextBuffer *buffer, GtkTextIter *start, GtkTextIter *end,
                          const char *original, const char *replacement, gboolean select)
{
    if (g_str_equal(original, replacement))
        return;

    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
    int line = gtk_text_iter_get_line(&cursor);
    int column = gtk_text_iter_get_line_offset(&cursor);
    int offset = gtk_text_iter_get_offset(start);
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, start, end);
    gtk_text_buffer_insert(buffer, start, replacement, -1);
    if (select) {
        GtkTextIter anchor;
        gtk_text_buffer_get_iter_at_offset(buffer, &anchor, offset);
        gtk_text_buffer_select_range(buffer, start, &anchor);
    } else {
        gtk_text_buffer_get_iter_at_line(buffer, &cursor, MIN(line, gtk_text_buffer_get_line_count(buffer) - 1));
        for (int i = 0; i < column && !gtk_text_iter_ends_line(&cursor); ++i)
            gtk_text_iter_forward_char(&cursor);
        gtk_text_buffer_place_cursor(buffer, &cursor);
    }
    gtk_text_buffer_end_user_action(buffer);
}

/* Test a line for Unicode whitespace without assuming ASCII. */
static gboolean whitespace_only(const char *text)
{
    for (const char *p = text; *p; p = g_utf8_next_char(p)) {
        if (!g_unichar_isspace(g_utf8_get_char(p)))
            return FALSE;
    }
    return TRUE;
}

/* Compare line strings using locale-sensitive Unicode collation. */
static gint compare_lines(gconstpointer a, gconstpointer b)
{
    return g_utf8_collate(*(char *const *)a, *(char *const *)b);
}

static gboolean bulk_edit_error(GError **error, const char *message)
{
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, message);
    return FALSE;
}

static guint range_line_count(const GtkTextIter *start, const GtkTextIter *end)
{
    int lines = gtk_text_iter_get_line(end) - gtk_text_iter_get_line(start);
    return (guint)lines + (!gtk_text_iter_starts_line(end) || lines == 0);
}

static void selected_lines(GtkTextBuffer *buffer, GtkTextIter *start, GtkTextIter *end)
{
    gtk_text_buffer_get_selection_bounds(buffer, start, end);
    gtk_text_iter_set_line_offset(start, 0);
    if (!gtk_text_iter_starts_line(end) || gtk_text_iter_equal(start, end))
        gtk_text_iter_forward_line(end);
}

gboolean line_indent_allowed(GtkTextBuffer *buffer, guint width, gboolean unindent, GError **error)
{
    GtkTextIter start, end;
    selected_lines(buffer, &start, &end);
    guint lines = range_line_count(&start, &end);
    if (lines > BULK_EDIT_COUNT_LIMIT ||
        !bulk_buffer_range_size(&start, &end, TEXTFILE_LIMIT, NULL))
        return bulk_edit_error(error, "Indentation is limited to 25,000 lines and 32 MiB of selected text. Use a smaller selection.");
    gsize size;
    if (!unindent && (!bulk_buffer_size(buffer, TEXTFILE_LIMIT, &size) ||
                      !bulk_growth_fits(size, lines, width, TEXTFILE_LIMIT)))
        return bulk_edit_error(error, "Indentation could exceed the 32 MiB decoded document limit. Use a smaller selection.");
    return TRUE;
}

/* Apply cleanup or sorting to whole selected lines or the entire buffer. */
gboolean line_operation(GtkTextBuffer *buffer, LineOperation operation, GError **error)
{
    GtkTextIter start, end;
    gboolean selected = gtk_text_buffer_get_selection_bounds(buffer, &start, &end);
    if (selected) {
        gtk_text_iter_set_line_offset(&start, 0);
        if (!gtk_text_iter_starts_line(&end))
            gtk_text_iter_forward_line(&end);
    } else {
        gtk_text_buffer_get_bounds(buffer, &start, &end);
    }

    if (range_line_count(&start, &end) > BULK_CLEANUP_LINE_LIMIT)
        return bulk_edit_error(error, "Line cleanup and sorting are limited to 200,000 lines. Use a smaller selection.");
    g_autofree char *original = bulk_buffer_snapshot(&start, &end, TEXTFILE_LIMIT);
    if (!original)
        return bulk_edit_error(error, "Line operations are limited to 32 MiB of selected text. Use a smaller selection.");

    g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) separators = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GHashTable) seen = operation == REMOVE_DUPLICATES ?
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL) : NULL;
    gboolean terminated = FALSE;
    for (GtkTextIter it = start; gtk_text_iter_compare(&it, &end) < 0;) {
        GtkTextIter content_end = it;
        if (!gtk_text_iter_ends_line(&content_end))
            gtk_text_iter_forward_to_line_end(&content_end);
        GtkTextIter next = it;
        gtk_text_iter_forward_line(&next);
        g_autofree char *line = gtk_text_buffer_get_text(buffer, &it, &content_end, TRUE);
        g_autofree char *separator = gtk_text_buffer_get_text(buffer, &content_end, &next, TRUE);
        it = next;
        terminated = *separator != '\0';

        if ((operation == REMOVE_EMPTY && !*line) ||
            (operation == REMOVE_BLANK && whitespace_only(line)) ||
            (seen && g_hash_table_contains(seen, line)))
            continue;
        if (seen)
            g_hash_table_add(seen, g_strdup(line));

        if (operation == TRIM_TRAILING) {
            char *tail = line + strlen(line);
            while (tail > line && (tail[-1] == ' ' || tail[-1] == '\t'))
                --tail;
            *tail = '\0';
        }
        g_ptr_array_add(lines, g_steal_pointer(&line));
        g_ptr_array_add(separators, g_steal_pointer(&separator));
    }
    gboolean sort = operation == SORT_ASCENDING || operation == SORT_DESCENDING;
    /*
     * Sort the text independently so mixed line separators remain in their
     * original output positions.
     */
    if (sort)
        g_ptr_array_sort(lines, compare_lines);

    g_autoptr(GString) result = g_string_new(NULL);
    for (guint i = 0; i < lines->len; ++i) {
        guint index = operation == SORT_DESCENDING ? lines->len - i - 1 : i;
        g_string_append(result, lines->pdata[index]);
        if (i + 1 < lines->len || terminated)
            g_string_append(result, separators->pdata[i]);
    }
    replace_range(buffer, &start, &end, original, result->str, selected);
    return TRUE;
}

/* Classify EOLs in bounded chunks, including CRLF across a chunk boundary. */
const char *line_ending_name(GtkTextBuffer *buffer)
{
    GtkTextIter at, end;
    gtk_text_buffer_get_bounds(buffer, &at, &end);
    EolScan scan = {0};
    while (gtk_text_iter_compare(&at, &end) < 0) {
        GtkTextIter next = at;
        gtk_text_iter_forward_chars(&next, 16384);
        g_autofree char *chunk = gtk_text_iter_get_text(&at, &next);
        bulk_eol_scan(&scan, chunk, strlen(chunk));
        if (scan.mask & (scan.mask - 1))
            return "Mixed";
        at = next;
    }
    switch (bulk_eol_finish(&scan)) {
    case 0: return "No EOL";
    case EOL_LF: return "LF";
    case EOL_CRLF: return "CRLF";
    case EOL_CR: return "CR";
    default: return "Mixed";
    }
}

/* Calculate the full output size before making a grouped undoable edit. */
gboolean convert_line_endings(GtkTextBuffer *buffer, gboolean crlf, GError **error)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = bulk_buffer_snapshot(&start, &end, TEXTFILE_LIMIT);
    gsize result_size;
    if (!text || !bulk_eol_size(text, strlen(text), crlf, TEXTFILE_LIMIT, &result_size))
        return bulk_edit_error(error, "Line-ending conversion would exceed the 32 MiB decoded document limit.");
    g_autofree char *result = g_malloc(result_size + 1);
    bulk_eol_write(text, strlen(text), crlf, result);
    replace_range(buffer, &start, &end, text, result, FALSE);
    return TRUE;
}

/* Find the first non-indent character without moving past this line. */
static void after_indent(GtkTextIter *iter)
{
    gtk_text_iter_set_line_offset(iter, 0);
    while (!gtk_text_iter_ends_line(iter)) {
        gunichar c = gtk_text_iter_get_char(iter);
        if (c != ' ' && c != '\t')
            break;
        gtk_text_iter_forward_char(iter);
    }
}

/* Check a literal comment marker at the first non-indent character. */
static gboolean starts_with_marker(GtkTextIter start, const char *marker, GtkTextIter *end)
{
    for (const char *p = marker; *p; p = g_utf8_next_char(p)) {
        if (gtk_text_iter_ends_line(&start) || gtk_text_iter_get_char(&start) != g_utf8_get_char(p))
            return FALSE;
        gtk_text_iter_forward_char(&start);
    }
    *end = start;
    return TRUE;
}

/* Comment or uncomment the current line or the selected block as one undoable edit. */
gboolean toggle_line_comments(GtkTextBuffer *buffer, const char *marker, GError **error)
{
    if (!marker || !*marker || strlen(marker) > 4096 || !g_utf8_validate(marker, -1, NULL) || strpbrk(marker, "\r\n")) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "The language has an invalid or oversized line comment marker.");
        return FALSE;
    }
    GtkTextIter start, end;
    gboolean selected = gtk_text_buffer_get_selection_bounds(buffer, &start, &end);
    int first = gtk_text_iter_get_line(&start);
    int last = gtk_text_iter_get_line(&end);
    if (selected && last > first && gtk_text_iter_starts_line(&end))
        --last;

    GtkTextIter range_start, range_end;
    gtk_text_buffer_get_iter_at_line(buffer, &range_start, first);
    gtk_text_buffer_get_iter_at_line(buffer, &range_end, last);
    gtk_text_iter_forward_line(&range_end);
    if ((guint)(last - first + 1) > BULK_EDIT_COUNT_LIMIT ||
        !bulk_buffer_range_size(&range_start, &range_end, TEXTFILE_LIMIT, NULL))
        return bulk_edit_error(error, "Line commenting is limited to 25,000 lines and 32 MiB of selected text. Use a smaller selection.");

    gboolean uncomment = TRUE;
    gsize nonblank = 0;
    for (int line = first; line <= last; ++line) {
        gtk_text_buffer_get_iter_at_line(buffer, &start, line);
        after_indent(&start);
        if (!gtk_text_iter_ends_line(&start)) {
            ++nonblank;
            if (uncomment && !starts_with_marker(start, marker, &end))
                uncomment = FALSE;
        }
    }
    if (!nonblank)
        return TRUE;
    gboolean marker_has_space = g_ascii_isspace(marker[strlen(marker) - 1]);
    gsize size;
    if (!uncomment && (!bulk_buffer_size(buffer, TEXTFILE_LIMIT, &size) ||
        !bulk_growth_fits(size, nonblank, strlen(marker) + !marker_has_space, TEXTFILE_LIMIT)))
        return bulk_edit_error(error, "Commenting would exceed the 32 MiB decoded document limit.");
    gtk_text_buffer_begin_user_action(buffer);
    for (int line = last; line >= first; --line) {
        gtk_text_buffer_get_iter_at_line(buffer, &start, line);
        after_indent(&start);
        if (gtk_text_iter_ends_line(&start))
            continue;
        if (uncomment) {
            if (starts_with_marker(start, marker, &end)) {
                if (!marker_has_space && gtk_text_iter_get_char(&end) == ' ')
                    gtk_text_iter_forward_char(&end);
                gtk_text_buffer_delete(buffer, &start, &end);
            }
        } else {
            gtk_text_buffer_insert(buffer, &start, marker, -1);
            if (!marker_has_space)
                gtk_text_buffer_insert(buffer, &start, " ", 1);
        }
    }
    gtk_text_buffer_end_user_action(buffer);
    return TRUE;
}
