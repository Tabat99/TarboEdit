/* Read a consistent, size-limited snapshot without trusting the reported size. */
#include "bounded-file.h"

/* Both snapshot and digest callers use the same stream/ETag checks. */
static gboolean read_bounded(GFile *file, gsize limit, gsize *length, char **etag,
                              GByteArray *bytes, GChecksum *checksum,
                              GCancellable *cancel, GError **error)
{
    if (length)
        *length = 0;
    if (etag)
        *etag = NULL;

    const char *attributes = G_FILE_ATTRIBUTE_STANDARD_TYPE "," G_FILE_ATTRIBUTE_STANDARD_SIZE;
    g_autoptr(GFileInfo) info = g_file_query_info(file, attributes, G_FILE_QUERY_INFO_NONE, cancel, error);
    if (!info)
        return FALSE;
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Only regular files can be read.");
        return FALSE;
    }

    g_autoptr(GFileInputStream) stream = NULL;
    g_autoptr(GFileInfo) opened = NULL;
    g_autoptr(GFileInfo) after = NULL;
    /* GByteArray has a guint length; reserve one byte for the terminator. */
    if (limit >= G_MAXUINT || g_file_info_get_size(info) > (goffset)limit)
        goto too_large;

    stream = g_file_read(file, cancel, error);
    if (!stream)
        return FALSE;
    opened = g_file_input_stream_query_info(stream,
        G_FILE_ATTRIBUTE_STANDARD_TYPE "," G_FILE_ATTRIBUTE_STANDARD_SIZE "," G_FILE_ATTRIBUTE_ETAG_VALUE,
        cancel, error);
    if (!opened)
        return FALSE;
    if (g_file_info_get_file_type(opened) != G_FILE_TYPE_REGULAR) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Only regular files can be read.");
        return FALSE;
    }
    if (g_file_info_get_size(opened) > (goffset)limit)
        goto too_large;

    gsize total = 0;
    guint8 chunk[16384];
    for (;;) {
        /* Read at most one byte beyond the remaining budget to detect overflow. */
        gsize remaining = limit - total;
        gssize count = g_input_stream_read(G_INPUT_STREAM(stream), chunk,
            MIN(sizeof chunk, remaining + 1), cancel, error);
        if (count < 0)
            return FALSE;
        if (!count)
            break;
        if ((gsize)count > remaining)
            goto too_large;
        total += (gsize)count;
        if (bytes)
            g_byte_array_append(bytes, chunk, (guint)count);
        if (checksum)
            g_checksum_update(checksum, chunk, count);
    }

    after = g_file_input_stream_query_info(stream, G_FILE_ATTRIBUTE_ETAG_VALUE, cancel, error);
    if (!after)
        return FALSE;
    const char *before_etag = g_file_info_get_etag(opened);
    if (g_strcmp0(before_etag, g_file_info_get_etag(after)) != 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                            "The file changed while it was being read. Try again.");
        return FALSE;
    }
    if (etag)
        *etag = g_strdup(before_etag);
    if (length)
        *length = total;
    return TRUE;

too_large:
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                "The file exceeds the allowed size (%" G_GSIZE_FORMAT " bytes).", limit);
    return FALSE;
}

char *bounded_file_read(GFile *file, gsize limit, gsize *length, char **etag,
                        GCancellable *cancel, GError **error)
{
    g_autoptr(GByteArray) bytes = g_byte_array_new();
    if (!read_bounded(file, limit, length, etag, bytes, NULL, cancel, error))
        return NULL;
    const guint8 terminator = 0;
    g_byte_array_append(bytes, &terminator, 1);
    return (char *)g_byte_array_free(g_steal_pointer(&bytes), FALSE);
}

/* A streaming hash retains only the fixed-size read chunk, not the file. */
char *bounded_file_sha256(GFile *file, gsize limit, char **etag,
                          GCancellable *cancel, GError **error)
{
    g_autoptr(GChecksum) checksum = g_checksum_new(G_CHECKSUM_SHA256);
    if (!read_bounded(file, limit, NULL, etag, NULL, checksum, cancel, error))
        return NULL;
    return g_strdup(g_checksum_get_string(checksum));
}
