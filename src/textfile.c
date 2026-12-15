/*
 * Conversion between on-disk text encodings and the editor's UTF-8 buffer. A
 * BOM selects the input encoding when present, and the saved encoding
 * preserves the original BOM convention on write.
 */

#include "textfile.h"

#include <string.h>

static const struct {
    const char *name;
    const char *charset;
    const char *bom;
    gsize bom_length;
} encodings[] = {
    [TEXT_UTF8] = {"UTF-8", NULL, "", 0},
    [TEXT_UTF8_BOM] = {"UTF-8 BOM", NULL, "\xef\xbb\xbf", 3},
    [TEXT_UTF16_LE] = {"UTF-16 LE", "UTF-16LE", "\xff\xfe", 2},
    [TEXT_UTF16_BE] = {"UTF-16 BE", "UTF-16BE", "\xfe\xff", 2},
    [TEXT_UTF32_LE] = {"UTF-32 LE", "UTF-32LE", "\xff\xfe\x00\x00", 4},
    [TEXT_UTF32_BE] = {"UTF-32 BE", "UTF-32BE", "\x00\x00\xfe\xff", 4},
};

/*
 * Detect a BOM, decode UTF-16 or UTF-32 when needed, and validate the UTF-8
 * result.
 */
char *textfile_decode(const char *bytes, gsize length, TextEncoding *encoding, GError **error)
{
    *encoding = TEXT_UTF8;
    /* A UTF-32 LE BOM begins with the UTF-16 LE BOM. */
    for (int i = TEXT_UTF32_BE; i > TEXT_UTF8; --i) {
        gsize prefix = encodings[i].bom_length;
        if (length >= prefix && memcmp(bytes, encodings[i].bom, prefix) == 0) {
            *encoding = i;
            bytes += prefix;
            length -= prefix;
            break;
        }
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
                                "The file ends with an incomplete Unicode character.");
            return NULL;
        }
        bytes = converted;
        length = written;
    }

    if (length > G_MAXINT || !g_utf8_validate(bytes, length, NULL)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Expected ASCII, UTF-8, or BOM-marked UTF-16/UTF-32 text without NUL characters.");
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
