/*
 * Undoable line operations and line-ending handling. Operations use complete
 * selected lines, or the whole document when there is no selection. Line
 * separators are tracked separately from line contents.
 */

#include "line-ops.h"

#include <string.h>

/*
 * Replace a changed range as one undo group and restore the selection or
 * cursor.
 */
static void replace_range(GtkTextBuffer *buffer, GtkTextIter *start, GtkTextIter *end,
                          const char *replacement, gboolean select)
{
    g_autofree char *original = gtk_text_buffer_get_text(buffer, start, end, TRUE);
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

/* Apply cleanup or sorting to whole selected lines or the entire buffer. */
void line_operation(GtkTextBuffer *buffer, LineOperation operation)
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
            (seen && !g_hash_table_add(seen, g_strdup(line))))
            continue;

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
    replace_range(buffer, &start, &end, result->str, selected);
}

/*
 * Classify the line separator at a byte position and report how many bytes it
 * uses.
 */
static guint read_line_ending(const char *text, int *length)
{
    *length = 1;
    if (*text == '\n')
        return 1;
    if (*text != '\r')
        return 0;
    if (text[1] != '\n')
        return 4;
    *length = 2;
    return 2;
}

/* Classify the buffer as LF, CRLF, CR, mixed, or containing no line endings. */
const char *line_ending_name(GtkTextBuffer *buffer)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    guint mask = 0;
    /* Skip ordinary text and stop once two distinct separator types are found. */
    for (const char *p = text; (p = strpbrk(p, "\r\n")) != NULL;) {
        int length;
        mask |= read_line_ending(p, &length);
        if (mask & (mask - 1))
            return "Mixed";
        p += length;
    }
    switch (mask) {
    case 0: return "No EOL";
    case 1: return "LF";
    case 2: return "CRLF";
    case 4: return "CR";
    default: return "Mixed";
    }
}

/* Rewrite recognised separators as LF or CRLF without changing other text. */
void convert_line_endings(GtkTextBuffer *buffer, gboolean crlf)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    g_autoptr(GString) result = g_string_new(NULL);
    for (const char *p = text; *p;) {
        int length;
        if (read_line_ending(p, &length))
            g_string_append(result, crlf ? "\r\n" : "\n");
        else
            g_string_append_c(result, *p);
        p += length;
    }
    replace_range(buffer, &start, &end, result->str, FALSE);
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
void toggle_line_comments(GtkTextBuffer *buffer, const char *marker)
{
    if (!marker || !*marker || strpbrk(marker, "\r\n"))
        return;
    GtkTextIter start, end;
    gboolean selected = gtk_text_buffer_get_selection_bounds(buffer, &start, &end);
    int first = gtk_text_iter_get_line(&start);
    int last = gtk_text_iter_get_line(&end);
    if (selected && last > first && gtk_text_iter_starts_line(&end))
        --last;

    gboolean uncomment = TRUE;
    for (int line = first; line <= last; ++line) {
        gtk_text_buffer_get_iter_at_line(buffer, &start, line);
        after_indent(&start);
        if (!gtk_text_iter_ends_line(&start) && !starts_with_marker(start, marker, &end)) {
            uncomment = FALSE;
            break;
        }
    }
    gboolean marker_has_space = g_ascii_isspace(marker[strlen(marker) - 1]);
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
}
