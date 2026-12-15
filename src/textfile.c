/*
 * Conversion between on-disk text encodings and the editor's UTF-8 buffer. A
 * BOM selects the input encoding in automatic mode. Explicit decoding also
 * supports legacy code pages, and saving uses the selected output encoding.
 */

#include "textfile.h"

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
