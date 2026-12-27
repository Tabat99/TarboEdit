/*
 * Supported file encodings and conversion functions for the editor's UTF-8
 * text.
 */

#ifndef TARBOEDIT_TEXTFILE_H
#define TARBOEDIT_TEXTFILE_H

#include <gio/gio.h>

/* Both on-disk bytes and decoded document text must fit this limit. */
#define TEXTFILE_LIMIT (32u * 1024 * 1024)

typedef enum {
    TEXT_AUTO = -1,
    TEXT_UTF8,
    TEXT_UTF8_BOM,
    TEXT_UTF16_LE,
    TEXT_UTF16_BE,
    TEXT_UTF32_LE,
    TEXT_UTF32_BE,
    TEXT_WINDOWS_1252,
    TEXT_CP437,
    TEXT_ISO_8859_1,
    TEXT_ENCODING_COUNT
} TextEncoding;

/* Read and decode a regular file within the raw and decoded byte budget.
 * The caller owns the returned text and optional content-aware revision. */
char *textfile_read(GFile *file, gsize limit, TextEncoding requested, TextEncoding *encoding,
                    char **revision, GCancellable *cancel, GError **error);
/* Capture a bounded raw-file digest and ETag; NULL means unverifiable. */
char *textfile_revision(GFile *file, GCancellable *cancel, GError **error);
gboolean textfile_revision_valid(const char *revision);
/*
 * Decode a specified encoding, or auto-detect a Unicode BOM, and validate
 * the UTF-8 result.
 */
char *textfile_decode(const char *bytes, gsize length, TextEncoding requested, TextEncoding *encoding, GError **error);
/*
 * Convert editor text to the requested encoding and restore that encoding's
 * BOM.
 */
GBytes *textfile_encode(const char *text, TextEncoding encoding, GError **error);
/* Encode a document only if both its UTF-8 and on-disk forms are reopenable. */
GBytes *textfile_encode_document(const char *text, TextEncoding encoding, GError **error);
/* Replace only an approved revision, or publish a complete new file exclusively. */
gboolean textfile_write(GFile *target, const char *data, gsize length,
                        const char *expected_revision, gboolean create,
                        char **new_revision, GError **error);
/* Return the display label for an encoding. */
const char *textfile_encoding_name(TextEncoding encoding);

#endif
