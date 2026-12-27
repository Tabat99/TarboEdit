/*
 * Conversion between on-disk text encodings and the editor's UTF-8 buffer. A
 * BOM selects the input encoding in automatic mode. Explicit decoding also
 * supports legacy code pages, and saving uses the selected output encoding.
 */

#ifdef __linux__
#define _GNU_SOURCE
#endif
#include "textfile.h"
#include "bounded-file.h"

#include <glib/gstdio.h>
#include <errno.h>
#ifdef G_OS_WIN32
#include <windows.h>
#elif defined(__linux__)
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#include <string.h>

static const struct {
    const char *name;
    const char *charset;
    const char *bom;
    gsize bom_length;
} encodings[TEXT_ENCODING_COUNT] = {
    [TEXT_UTF8] = {"UTF-8", NULL, "", 0},
    [TEXT_UTF8_BOM] = {"UTF-8 BOM", NULL, "\xef\xbb\xbf", 3},
    [TEXT_UTF16_LE] = {"UTF-16 LE", "UTF-16LE", "\xff\xfe", 2},
    [TEXT_UTF16_BE] = {"UTF-16 BE", "UTF-16BE", "\xfe\xff", 2},
    [TEXT_UTF32_LE] = {"UTF-32 LE", "UTF-32LE", "\xff\xfe\x00\x00", 4},
    [TEXT_WINDOWS_1252] = {"Windows-1252", "WINDOWS-1252", "", 0},
    [TEXT_CP437] = {"DOS (CP437)", "CP437", "", 0},
    [TEXT_ISO_8859_1] = {"ISO-8859-1", "ISO-8859-1", "", 0},
    [TEXT_UTF32_BE] = {"UTF-32 BE", "UTF-32BE", "\x00\x00\xfe\xff", 4},
};

/* Store both a content digest and the backend's conditional-write token. */
static char *make_revision(const guint8 *data, gsize length, const char *etag)
{
    if (!etag || !*etag)
        return NULL;
    g_autofree char *digest = g_compute_checksum_for_data(G_CHECKSUM_SHA256,
        data ? data : (const guint8 *)"", length);
    return g_strdup_printf("sha256:%s:%s", digest, etag);
}

/* Return the backend ETag only for a well-formed content-aware revision. */
static const char *revision_etag(const char *revision)
{
    if (!revision || !g_str_has_prefix(revision, "sha256:") || strlen(revision) < 73 ||
        revision[71] != ':' || !revision[72])
        return NULL;
    for (int i = 7; i < 71; ++i)
        if (!g_ascii_isxdigit(revision[i]))
            return NULL;
    return revision + 72;
}

gboolean textfile_revision_valid(const char *revision)
{
    return revision_etag(revision) != NULL;
}

char *textfile_revision(GFile *file, GCancellable *cancel, GError **error)
{
    g_autofree char *etag = NULL;
    g_autofree char *digest = bounded_file_sha256(file, TEXTFILE_LIMIT, &etag, cancel, error);
    if (!digest)
        return NULL;
    if (!etag || !*etag) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                            "The original file revision could not be verified.");
        return NULL;
    }
    return g_strdup_printf("sha256:%s:%s", digest, etag);
}

/* Decode the exact snapshot whose content digest will protect future saves. */
char *textfile_read(GFile *file, gsize limit, TextEncoding requested, TextEncoding *encoding,
                    char **revision, GCancellable *cancel, GError **error)
{
    if (revision)
        *revision = NULL;
    g_autofree char *etag = NULL;
    gsize length;
    g_autofree char *bytes = bounded_file_read(file, limit, &length, &etag, cancel, error);
    if (!bytes)
        return NULL;
    g_autofree char *text = textfile_decode(bytes, length, requested, encoding, error);
    if (!text)
        return NULL;
    if (strlen(text) > limit) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                            "The file exceeds the document or combined drop size limit (32 MiB).");
        return NULL;
    }
    if (revision)
        *revision = make_revision((const guint8 *)bytes, length, etag);
    return g_steal_pointer(&text);
}

/*
 * Decode the requested encoding or detect a Unicode BOM, then validate
 * the UTF-8 result.
 */
char *textfile_decode(const char *bytes, gsize length, TextEncoding requested, TextEncoding *encoding, GError **error)
{
    *encoding = TEXT_UTF8;
    /* A UTF-32 LE BOM begins with the UTF-16 LE BOM. */
    for (int i = TEXT_UTF32_BE; i > TEXT_UTF8; --i) {
        gsize prefix = encodings[i].bom_length;
        if (length >= prefix && memcmp(bytes, encodings[i].bom, prefix) == 0) {
            if (requested >= TEXT_WINDOWS_1252)
                break;
            if (requested != TEXT_AUTO && requested != i &&
                !(requested == TEXT_UTF8 && i == TEXT_UTF8_BOM)) {
                g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                    "The file has a byte-order mark for a different encoding.");
                return NULL;
            }
            *encoding = i;
            bytes += prefix;
            length -= prefix;
            break;
        }
    }

    if (requested != TEXT_AUTO && *encoding == TEXT_UTF8) {
        if (encodings[requested].bom_length) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                "The file is missing the byte-order mark for this encoding.");
            return NULL;
        }
        *encoding = requested;
    }

    g_autofree char *converted = NULL;
    const char *charset = encodings[*encoding].charset;
    if (charset) {
        gsize consumed;
        gsize written;
        converted = g_convert(bytes, length, "UTF-8", charset, &consumed, &written, error);
        if (!converted)
            return NULL;
        if (consumed != length) {
            g_set_error_literal(error, G_CONVERT_ERROR, G_CONVERT_ERROR_PARTIAL_INPUT,
                                "The file ends with an incomplete character.");
            return NULL;
        }
        bytes = converted;
        length = written;
    }

    if (length > G_MAXINT || !g_utf8_validate(bytes, length, NULL)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "The file contains invalid text for this encoding or contains NUL characters.");
        return NULL;
    }
    return converted ? g_steal_pointer(&converted) : g_strndup(bytes, length);
}

/*
 * Convert editor text to the requested encoding and restore that encoding's
 * BOM.
 */
GBytes *textfile_encode(const char *text, TextEncoding encoding, GError **error)
{
    g_autofree char *converted = NULL;
    gsize length = strlen(text);
    const char *charset = encodings[encoding].charset;
    if (charset) {
        converted = g_convert(text, length, charset, "UTF-8", NULL, &length, error);
        if (!converted)
            return NULL;
        text = converted;
    }

    gsize prefix = encodings[encoding].bom_length;
    char *bytes = g_malloc(prefix + length + 1);
    memcpy(bytes, encodings[encoding].bom, prefix);
    memcpy(bytes + prefix, text, length);
    return g_bytes_new_take(bytes, prefix + length);
}

/* Return the display label for an encoding. */
const char *textfile_encoding_name(TextEncoding encoding)
{
    return encodings[encoding].name;
}

/* Reject a save that TarboEdit could not subsequently reopen. */
GBytes *textfile_encode_document(const char *text, TextEncoding encoding, GError **error)
{
    if (strlen(text) > TEXTFILE_LIMIT) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                            "The document exceeds the 32 MiB decoded-text limit. Split it before saving.");
        return NULL;
    }
    g_autoptr(GBytes) bytes = textfile_encode(text, encoding, error);
    if (!bytes)
        return NULL;
    if (g_bytes_get_size(bytes) > TEXTFILE_LIMIT) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                            "The encoded file would exceed the 32 MiB opening limit. Choose a smaller encoding or split the document.");
        return NULL;
    }
    return g_steal_pointer(&bytes);
}

/*
 * Publish a staged local file without replacing a destination that may have
 * appeared during the write. Do not fall back to a copy/delete operation:
 * that could expose a partially written destination.
 */
static gboolean publish_new_file(GFile *stage, GFile *target, GError **error)
{
#if defined(G_OS_WIN32) || defined(__linux__)
    g_autofree char *from = g_file_get_path(stage);
    g_autofree char *to = g_file_get_path(target);
#ifdef G_OS_WIN32
    if (from && to) {
        g_autofree gunichar2 *wide_from = g_utf8_to_utf16(from, -1, NULL, NULL, error);
        if (!wide_from)
            return FALSE;
        g_autofree gunichar2 *wide_to = g_utf8_to_utf16(to, -1, NULL, NULL, error);
        if (!wide_to)
            return FALSE;
        if (MoveFileExW((LPCWSTR)wide_from, (LPCWSTR)wide_to, 0))
            return TRUE;
        DWORD code = GetLastError();
        g_set_error(error, G_IO_ERROR,
                    code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS ?
                        G_IO_ERROR_EXISTS : G_IO_ERROR_FAILED,
                    "Could not publish the new file (Windows error %lu).", (unsigned long)code);
        return FALSE;
    }
#elif defined(__linux__)
    if (from && to) {
        if (renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE) == 0)
            return TRUE;
        int code = errno;
        /* Older kernels/filesystems may lack renameat2. A hard link also
         * publishes a complete file exclusively when supported. */
        if (code == ENOSYS || code == EINVAL || code == EOPNOTSUPP) {
            if (link(from, to) == 0)
                return TRUE;
            code = errno;
        }
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(code),
                    "Could not publish the new file: %s", g_strerror(code));
        return FALSE;
    }
#endif
#endif
    return g_file_move(stage, target, G_FILE_COPY_NO_FALLBACK_FOR_MOVE,
                       NULL, NULL, NULL, error);
}

gboolean textfile_write(GFile *target, const char *data, gsize length,
                        const char *expected_revision, gboolean create,
                        char **new_revision, GError **error)
{
    *new_revision = NULL;
    if (!create) {
        const char *expected_etag = revision_etag(expected_revision);
        if (!expected_etag) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                                "The original file revision could not be verified.");
            return FALSE;
        }
        g_autofree char *actual = textfile_revision(target, NULL, error);
        if (!actual)
            return FALSE;
        if (g_strcmp0(actual, expected_revision) != 0) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                                "The original file contents or revision changed on disk.");
            return FALSE;
        }
        /* Keep GIO's conditional replacement as a second check after hashing. */
        g_autofree char *etag = NULL;
        if (!g_file_replace_contents(target, data ? data : "", length, expected_etag,
                                     FALSE, G_FILE_CREATE_NONE, &etag, NULL, error))
            return FALSE;
        *new_revision = make_revision((const guint8 *)data, length, etag);
        return TRUE;
    }

    g_autoptr(GFile) parent = g_file_get_parent(target);
    if (!parent) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                            "Choose a filename inside an existing folder.");
        return FALSE;
    }
    g_autofree char *uuid = g_uuid_string_random();
    g_autofree char *name = g_strconcat(".tarboedit-save-", uuid, ".tmp", NULL);
    g_autoptr(GFile) stage = g_file_get_child(parent, name);
    g_autoptr(GFileOutputStream) stream = g_file_create(stage, G_FILE_CREATE_NONE, NULL, error);
    if (!stream)
        return FALSE;
    GOutputStream *output = G_OUTPUT_STREAM(stream);

    gboolean written = g_output_stream_write_all(output, data ? data : "", length, NULL, NULL, error);
    gboolean closed = g_output_stream_close(output, NULL, written ? error : NULL);
    g_autofree char *revision = written && closed ? g_file_output_stream_get_etag(stream) : NULL;
    if (written && closed && (!revision || !*revision)) {
        g_autoptr(GFileInfo) info = g_file_query_info(stage, G_FILE_ATTRIBUTE_ETAG_VALUE,
                                                    G_FILE_QUERY_INFO_NONE, NULL, NULL);
        if (info) {
            g_free(revision);
            revision = g_strdup(g_file_info_get_etag(info));
        }
    }
    gboolean published = written && closed && publish_new_file(stage, target, error);
    /* Only remove our staging pathname, never the user's destination. On a
     * successful rename it is already gone; on a hard link it still exists. */
    g_autoptr(GError) cleanup_error = NULL;
    if (!g_file_delete(stage, NULL, &cleanup_error) &&
        !g_error_matches(cleanup_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
        g_warning("Could not remove temporary save file: %s", cleanup_error->message);
    if (published)
        *new_revision = make_revision((const guint8 *)data, length, revision);
    return published;
}
