/*
 * Supported file encodings and conversion functions for the editor's UTF-8
 * text.
 */

#ifndef TARBOEDIT_TEXTFILE_H
#define TARBOEDIT_TEXTFILE_H

#include <gio/gio.h>

typedef enum {
    TEXT_UTF8,
    TEXT_UTF8_BOM,
    TEXT_UTF16_LE,
    TEXT_UTF16_BE,
    TEXT_UTF32_LE,
    TEXT_UTF32_BE
} TextEncoding;

/*
 * Detect a BOM, decode UTF-16 or UTF-32 when needed, and validate the UTF-8
 * result.
 */
char *textfile_decode(const char *bytes, gsize length, TextEncoding *encoding, GError **error);
/*
 * Convert editor text to the requested encoding and restore that encoding's
 * BOM.
 */
GBytes *textfile_encode(const char *text, TextEncoding encoding, GError **error);
/* Return the display label for an encoding. */
const char *textfile_encoding_name(TextEncoding encoding);

#endif
