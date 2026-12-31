/* Headless regression tests for bounded file reading, encoded document limits and safe saving. */
#include "textfile.h"
#include <glib/gstdio.h>
#include <string.h>

static void encoding_roundtrip(void)
{
    const char *text = "Hello\r\n";
    for (int i = TEXT_UTF8; i < TEXT_ENCODING_COUNT; ++i) {
        g_autoptr(GError) error = NULL;
        g_autoptr(GBytes) bytes = textfile_encode_document(text, i, &error);
        g_assert_no_error(error);
        g_assert_nonnull(bytes);
        gsize length;
        const char *data = g_bytes_get_data(bytes, &length);
        TextEncoding actual;
        g_autofree char *decoded = textfile_decode(data, length, i, &actual, &error);
        g_assert_no_error(error);
        g_assert_cmpstr(decoded, ==, text);
        g_assert_cmpint(actual, ==, i);
    }
}

static void size_limits(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *text = g_malloc(TEXTFILE_LIMIT + 2);
    memset(text, 'a', TEXTFILE_LIMIT + 1);
    text[TEXTFILE_LIMIT + 1] = '\0';
    g_assert_null(textfile_encode_document(text, TEXT_UTF8, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_error(&error);

    text[TEXTFILE_LIMIT] = '\0';
    g_autoptr(GBytes) exact = textfile_encode_document(text, TEXT_UTF8, &error);
    g_assert_no_error(error);
    g_assert_nonnull(exact);
    g_assert_cmpuint(g_bytes_get_size(exact), ==, TEXTFILE_LIMIT);
    g_assert_null(textfile_encode_document(text, TEXT_UTF8_BOM, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_error(&error);

    text[TEXTFILE_LIMIT / 2] = '\0';
    g_assert_null(textfile_encode_document(text, TEXT_UTF16_LE, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_error(&error);
    text[TEXTFILE_LIMIT / 2 - 1] = '\0';
    g_autoptr(GBytes) utf16 = textfile_encode_document(text, TEXT_UTF16_LE, &error);
    g_assert_no_error(error);
    g_assert_nonnull(utf16);
    g_assert_cmpuint(g_bytes_get_size(utf16), ==, TEXTFILE_LIMIT);
}

static void bounded_read(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-read-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);
    g_autofree char *path = g_build_filename(dir, "document.txt", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autofree char *etag = NULL;
    TextEncoding encoding;

    /* Exact byte limit and automatic BOM detection. */
    g_assert_true(g_file_set_contents(path, "\xef\xbb\xbf" "abc", 6, &error));
    g_assert_no_error(error);
    g_autofree char *text = textfile_read(file, 6, TEXT_AUTO, &encoding, &etag, NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(text, ==, "abc");
    g_assert_cmpint(encoding, ==, TEXT_UTF8_BOM);
    g_assert_nonnull(etag);
    g_autoptr(GFileInfo) info = g_file_query_info(file, G_FILE_ATTRIBUTE_ETAG_VALUE,
                                                 G_FILE_QUERY_INFO_NONE, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(info);
    g_assert_true(textfile_revision_valid(etag));
    g_assert_false(textfile_revision_valid(g_file_info_get_etag(info)));
    g_autofree char *current = textfile_revision(file, NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(etag, ==, current);

    /* The raw-byte budget is enforced even when decoding would shrink it. */
    g_assert_null(textfile_read(file, 5, TEXT_AUTO, &encoding, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_error(&error);

    /* Latin-1 expands to two UTF-8 bytes; raw size alone is insufficient. */
    g_assert_true(g_file_set_contents(path, "\xe9", 1, &error));
    g_assert_no_error(error);
    g_assert_null(textfile_read(file, 1, TEXT_ISO_8859_1, &encoding, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_error(&error);
    g_clear_pointer(&text, g_free);
    text = textfile_read(file, 2, TEXT_ISO_8859_1, &encoding, NULL, NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(text, ==, "\xc3\xa9");
    g_assert_cmpint(encoding, ==, TEXT_ISO_8859_1);

    g_assert_null(textfile_read(file, 2, TEXT_AUTO, &encoding, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);

    g_assert_true(g_file_set_contents(path, "", 0, &error));
    g_assert_no_error(error);
    g_clear_pointer(&text, g_free);
    text = textfile_read(file, 0, TEXT_AUTO, &encoding, NULL, NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(text, ==, "");
    g_assert_cmpint(encoding, ==, TEXT_UTF8);

    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    g_assert_null(textfile_read(file, 6, TEXT_AUTO, &encoding, NULL, cancel, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_clear_error(&error);

    g_autoptr(GFile) folder = g_file_new_for_path(dir);
    g_assert_null(textfile_read(folder, 6, TEXT_AUTO, &encoding, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_clear_error(&error);

    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void assert_contents(const char *path, const char *expected)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, NULL, &error));
    g_assert_no_error(error);
    g_assert_cmpstr(contents, ==, expected);
}

static void protected_save(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);
    g_autofree char *path = g_build_filename(dir, "document.txt", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autofree char *etag = NULL;

    g_assert_true(textfile_write(file, "first", 5, NULL, TRUE, &etag, &error));
    g_assert_no_error(error);
    g_assert_nonnull(etag);
    g_assert_cmpstr(etag, !=, "");
    assert_contents(path, "first");

    g_autofree char *replacement = NULL;
    g_assert_false(textfile_write(file, "conflict", 8, NULL, TRUE, &replacement, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    g_clear_error(&error);
    assert_contents(path, "first");

    g_assert_false(textfile_write(file, "conflict", 8, NULL, FALSE, &replacement, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    assert_contents(path, "first");

    g_assert_true(textfile_write(file, "second", 6, etag, FALSE, &replacement, &error));
    g_assert_no_error(error);
    assert_contents(path, "second");

    /* An external replacement creates a new revision; ensure mtime changes
     * even on filesystems with coarse timestamps. */
    g_usleep(2100000);
    g_assert_true(g_file_set_contents(path, "external", -1, &error));
    g_assert_no_error(error);
    g_clear_pointer(&etag, g_free);
    g_assert_false(textfile_write(file, "stale", 5, replacement, FALSE, &etag, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    assert_contents(path, "external");

    g_assert_cmpint(g_unlink(path), ==, 0);
    /* Both failed and successful staged saves must leave no temporary file. */
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* Same-size external edits can preserve the backend's timestamp-derived ETag. */
static void preserved_timestamp(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-revision-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "document.txt", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autofree char *revision = NULL;
    g_assert_true(textfile_write(file, "first", 5, NULL, TRUE, &revision, &error));
    g_assert_no_error(error);
    g_autoptr(GFileInfo) times = g_file_query_info(file,
        G_FILE_ATTRIBUTE_TIME_MODIFIED "," G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC ",time::modified-nsec",
        G_FILE_QUERY_INFO_NONE, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(times);
    g_assert_true(g_file_set_contents(path, "other", 5, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_attributes_from_info(file, times, G_FILE_QUERY_INFO_NONE, NULL, &error));
    g_assert_no_error(error);
    g_autofree char *actual = textfile_revision(file, NULL, &error);
    g_assert_no_error(error);
    g_assert_true(textfile_revision_valid(actual));
    g_assert_cmpint(strncmp(revision + 7, actual + 7, 64), !=, 0);
    if (strcmp(revision + 72, actual + 72) == 0)
        g_test_message("Reproduced identical ETags after external edit.");
    g_autofree char *result = NULL;
    g_assert_false(textfile_write(file, "stale", 5, revision, FALSE, &result, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    g_assert_false(textfile_write(file, "stale", 5, actual + 72, FALSE, &result, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    assert_contents(path, "other");
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/textfile/encoding-roundtrip", encoding_roundtrip);
    g_test_add_func("/textfile/size-limits", size_limits);
    g_test_add_func("/textfile/protected-save", protected_save);
    g_test_add_func("/textfile/bounded-read", bounded_read);
    g_test_add_func("/textfile/preserved-timestamp", preserved_timestamp);
    return g_test_run();
}
