/* GTK integration coverage for bounded reads, editing and single-step undo. */
#include "bulk-edit-buffer.h"
#include "bulk-edit.h"
#include "line-ops.h"
#include <gtksourceview/gtksource.h>
#include <string.h>

static GtkTextBuffer *make_buffer(const char *text)
{
    GtkSourceBuffer *source = gtk_source_buffer_new(NULL);
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(source);
    gtk_source_buffer_begin_not_undoable_action(source);
    gtk_text_buffer_set_text(buffer, text, -1);
    gtk_source_buffer_end_not_undoable_action(source);
    return buffer;
}

static void assert_text(GtkTextBuffer *buffer, const char *expected)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    g_assert_cmpstr(text, ==, expected);
}

static void select_all(GtkTextBuffer *buffer)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gtk_text_buffer_select_range(buffer, &end, &start);
}

static void conversion_undo(void)
{
    const char *original = "a\r\nb\nc\r";
    g_autoptr(GtkTextBuffer) buffer = make_buffer(original);
    g_autoptr(GError) error = NULL;
    g_assert_true(convert_line_endings(buffer, TRUE, &error));
    g_assert_no_error(error);
    assert_text(buffer, "a\r\nb\r\nc\r\n");
    g_assert_cmpstr(line_ending_name(buffer), ==, "CRLF");
    g_assert_true(gtk_source_buffer_can_undo(GTK_SOURCE_BUFFER(buffer)));
    gtk_source_buffer_undo(GTK_SOURCE_BUFFER(buffer));
    assert_text(buffer, original);
}

static void cleanup_undo(void)
{
    const char *original = "same\nsame\nother\n";
    g_autoptr(GtkTextBuffer) buffer = make_buffer(original);
    g_autoptr(GError) error = NULL;
    select_all(buffer);
    g_assert_true(line_operation(buffer, REMOVE_DUPLICATES, &error));
    g_assert_no_error(error);
    assert_text(buffer, "same\nother\n");
    gtk_source_buffer_undo(GTK_SOURCE_BUFFER(buffer));
    assert_text(buffer, original);
}

static void comments_undo(void)
{
    const char *original = "  a\n\tb\n";
    g_autoptr(GtkTextBuffer) buffer = make_buffer(original);
    g_autoptr(GError) error = NULL;
    select_all(buffer);
    g_assert_true(toggle_line_comments(buffer, "//", &error));
    g_assert_no_error(error);
    assert_text(buffer, "  // a\n\t// b\n");
    gtk_source_buffer_undo(GTK_SOURCE_BUFFER(buffer));
    assert_text(buffer, original);
}

static void rejection_and_chunk_boundary(void)
{
    g_autofree char *many = g_strnfill(BULK_EDIT_COUNT_LIMIT + 1, '\n');
    g_autoptr(GtkTextBuffer) buffer = make_buffer(many);
    g_autoptr(GError) error = NULL;
    select_all(buffer);
    g_assert_false(toggle_line_comments(buffer, "//", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    assert_text(buffer, many);
    g_assert_false(gtk_source_buffer_can_undo(GTK_SOURCE_BUFFER(buffer)));
    g_clear_error(&error);

    g_autofree char *prefix = g_strnfill(16383, 'x');
    g_autofree char *text = g_strconcat(prefix, "\r\n\xc3\xa9", NULL);
    gtk_text_buffer_set_text(buffer, text, -1);
    g_assert_cmpstr(line_ending_name(buffer), ==, "CRLF");
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gsize length = strlen(text), measured = 0;
    g_assert_true(bulk_buffer_range_size(&start, &end, length, &measured));
    g_assert_cmpuint(length, ==, measured);
    g_assert_false(bulk_buffer_range_size(&start, &end, length - 1, NULL));
    g_autofree char *snapshot = bulk_buffer_snapshot(&start, &end, length);
    g_assert_cmpstr(snapshot, ==, text);
}

int main(int argc, char **argv)
{
    if (!gtk_init_check(&argc, &argv))
        return 77; /* CTest skips the GTK integration test without a display. */
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/line-ops/conversion-undo", conversion_undo);
    g_test_add_func("/line-ops/cleanup-undo", cleanup_undo);
    g_test_add_func("/line-ops/comments-undo", comments_undo);
    g_test_add_func("/line-ops/rejection-and-chunk-boundary", rejection_and_chunk_boundary);
    return g_test_run();
}
