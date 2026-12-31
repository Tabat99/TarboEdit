/* Exercise the actual shared reader independently of the GTK application. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "bounded-file.h"
#include <glib/gstdio.h>
#include <string.h>
#ifndef G_OS_WIN32
#include <sys/stat.h>
#endif

static void limits(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-bounded-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "contents", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    const char content[] = {'a', 0, 'b'};
    g_assert_true(g_file_set_contents(path, content, sizeof content, &error));
    g_assert_no_error(error);
    gsize length;
    g_autofree char *etag = NULL;
    g_autofree char *bytes = bounded_file_read(file, 3, &length, &etag, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(bytes);
    g_assert_cmpuint(length, ==, sizeof content);
    g_assert_cmpint(memcmp(bytes, content, length), ==, 0);
    g_assert_cmpint(bytes[length], ==, 0);
    g_assert_nonnull(etag);
    g_clear_pointer(&etag, g_free);
    g_assert_null(bounded_file_read(file, 2, &length, &etag, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_error(&error);
    g_assert_cmpuint(length, ==, 0);
    g_assert_null(etag);
    g_assert_true(g_file_set_contents(path, "", 0, &error));
    g_assert_no_error(error);
    g_clear_pointer(&bytes, g_free);
    bytes = bounded_file_read(file, 0, &length, NULL, NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(bytes, ==, "");
    g_assert_cmpuint(length, ==, 0);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    g_assert_null(bounded_file_read(file, 3, NULL, NULL, cancel, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_clear_error(&error);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void streaming_digest(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-digest-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "binary", NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    guint8 data[32771];
    for (guint i = 0; i < sizeof data; ++i)
        data[i] = (guint8)(i % 251);
    g_assert_true(g_file_set_contents(path, (char *)data, sizeof data, &error));
    g_assert_no_error(error);
    g_autofree char *expected = g_compute_checksum_for_data(G_CHECKSUM_SHA256, data, sizeof data);
    g_autofree char *etag = NULL;
    g_autofree char *digest = bounded_file_sha256(file, sizeof data, &etag, NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(digest, ==, expected);
    g_assert_nonnull(etag);
    g_clear_pointer(&etag, g_free);
    g_assert_null(bounded_file_sha256(file, sizeof data - 1, &etag, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_assert_null(etag);
    g_clear_error(&error);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    g_assert_null(bounded_file_sha256(file, sizeof data, NULL, cancel, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_clear_error(&error);
    g_assert_true(g_file_set_contents(path, "", 0, &error));
    g_clear_pointer(&digest, g_free);
    digest = bounded_file_sha256(file, 0, NULL, NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(digest, ==, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* A directory or named pipe must be rejected before attempting a read. */
static void special_files(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-bounded-XXXXXX", &error);
    g_assert_no_error(error);
    g_autoptr(GFile) file = g_file_new_for_path(dir);
    g_assert_null(bounded_file_read(file, 100, NULL, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_clear_error(&error);
#ifndef G_OS_WIN32
    g_autofree char *fifo = g_build_filename(dir, "pipe", NULL);
    g_assert_cmpint(mkfifo(fifo, 0600), ==, 0);
    g_autoptr(GFile) pipe = g_file_new_for_path(fifo);
    g_assert_null(bounded_file_read(pipe, 100, NULL, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_clear_error(&error);
    g_assert_cmpint(g_unlink(fifo), ==, 0);
#endif
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

#ifdef __linux__
/* procfs reports zero bytes for cmdline, even though streaming yields data.
 * This verifies the stream limit itself, not just the metadata preflight. */
static void underreported_size(void)
{
    g_autoptr(GFile) file = g_file_new_for_path("/proc/self/cmdline");
    if (!g_file_test("/proc/self/cmdline", G_FILE_TEST_EXISTS)) {
        g_test_skip("procfs is unavailable");
        return;
    }
    g_autoptr(GError) error = NULL;
    g_autoptr(GFileInfo) info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_SIZE,
        G_FILE_QUERY_INFO_NONE, NULL, &error);
    g_assert_no_error(error);
    if (g_file_info_get_size(info) != 0) {
        g_test_skip("procfs did not underreport the file size");
        return;
    }
    g_assert_null(bounded_file_read(file, 0, NULL, NULL, NULL, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
}
#endif

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/bounded-file/limits", limits);
    g_test_add_func("/bounded-file/streaming-digest", streaming_digest);
    g_test_add_func("/bounded-file/special-files", special_files);
#ifdef __linux__
    g_test_add_func("/bounded-file/underreported-size", underreported_size);
#endif
    return g_test_run();
}
