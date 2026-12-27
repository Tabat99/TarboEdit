/* Binary request/response protocol for an isolated, killable search worker. */
#include "search-engine.h"
#include <stdio.h>
#include <string.h>
#ifdef G_OS_WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

#define REQUEST_TYPE "(ssiiiiiiibbbbbsbut)"
#define RESPONSE_TYPE "(sutta(iiiisb))"

GBytes *search_request_encode(const SearchRequest *r)
{
    g_autoptr(GVariant) value = g_variant_ref_sink(g_variant_new(REQUEST_TYPE,
        r->text, r->pattern, r->mode, r->action, r->first, r->last, r->left, r->right,
        r->previous_zero, r->case_sensitive, r->whole_word, r->dot_all, r->backward, r->wrap,
        r->replacement ? r->replacement : "", r->replacement != NULL, r->rows, (guint64)r->budget));
    return g_variant_get_data_as_bytes(value);
}

static gboolean valid_offset(const char *text, gsize length, int offset)
{
    return offset >= 0 && (gsize)offset <= length &&
        ((guchar)text[offset] & 0xc0) != 0x80;
}

GBytes *search_worker_execute(GBytes *bytes, GError **error)
{
    if (g_bytes_get_size(bytes) > SEARCH_REQUEST_LIMIT) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Search request exceeds its size limit.");
        return NULL;
    }
    g_autoptr(GVariant) request = g_variant_ref_sink(g_variant_new_from_bytes(
        G_VARIANT_TYPE(REQUEST_TYPE), bytes, FALSE));
    if (!g_variant_is_normal_form(request)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid search worker request.");
        return NULL;
    }
    SearchRequest r = {0};
    gboolean has_replacement;
    guint64 budget;
    g_variant_get(request, "(&s&siiiiiiibbbbb&sbut)", &r.text, &r.pattern, &r.mode, &r.action,
        &r.first, &r.last, &r.left, &r.right, &r.previous_zero, &r.case_sensitive,
        &r.whole_word, &r.dot_all, &r.backward, &r.wrap, &r.replacement,
        &has_replacement, &r.rows, &budget);
    gsize length = strlen(r.text);
    if (length > SEARCH_MEMORY_LIMIT || strlen(r.pattern) > SEARCH_PATTERN_LIMIT ||
        strlen(r.replacement) > 4 * SEARCH_PATTERN_LIMIT ||
        r.mode < MODE_NORMAL || r.mode > MODE_REGEX || r.action < FIND_NEXT ||
        r.action > REPLACE_OPEN || r.rows > SEARCH_RESULTS_LIMIT || budget > SEARCH_MEMORY_LIMIT ||
        !valid_offset(r.text, length, r.first) || !valid_offset(r.text, length, r.last) ||
        !valid_offset(r.text, length, r.left) || !valid_offset(r.text, length, r.right) ||
        r.first > r.last || r.left > r.right) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid search range or operation limit.");
        return NULL;
    }
    r.budget = (gsize)budget;
    Scan scan = {.text = (char *)r.text};
    g_autoptr(GError) failure = NULL;
    g_autoptr(GRegex) regex = compile_search(r.pattern, r.mode, r.case_sensitive, r.whole_word,
                                           r.dot_all, &failure);
    if (regex && !collect_matches(regex, &scan, r.first, r.last, r.action, r.left, r.right, r.previous_zero,
            r.backward, r.wrap, has_replacement ? r.replacement : NULL, r.mode == MODE_REGEX,
            &r.rows, &r.budget, &failure) && !failure)
        g_set_error_literal(&failure, G_IO_ERROR, G_IO_ERROR_FAILED, "Search could not be completed.");

    GVariantBuilder matches;
    g_variant_builder_init(&matches, G_VARIANT_TYPE("a(iiiisb)"));
    if (!failure && scan.matches) {
        for (guint i = 0; i < scan.matches->len; ++i) {
            Match *m = &g_array_index(scan.matches, Match, i);
            g_variant_builder_add(&matches, "(iiiisb)", m->start, m->end, m->char_start, m->char_end,
                                  m->replacement ? m->replacement : "", m->replacement != NULL);
        }
    }
    g_clear_pointer(&scan.matches, g_array_unref);
    g_autoptr(GVariant) result = g_variant_ref_sink(g_variant_new("(sutt@a(iiiisb))",
        failure ? failure->message : "", r.rows, (guint64)r.budget, scan.count,
        g_variant_builder_end(&matches)));
    if (g_variant_get_size(result) > SEARCH_RESPONSE_LIMIT) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Search results exceed the worker response limit.");
        return NULL;
    }
    return g_variant_get_data_as_bytes(result);
}

static void result_match_clear(gpointer data)
{
    Match *match = data;
    g_free(match->replacement);
}

gboolean search_response_decode(GBytes *bytes, Scan *scan, guint *rows, gsize *budget, GError **error)
{
    g_autoptr(GVariant) result = NULL;
    g_autoptr(GVariant) array = NULL;
    g_autoptr(GArray) matches = NULL;
    if (!bytes || g_bytes_get_size(bytes) > SEARCH_RESPONSE_LIMIT)
        goto invalid;
    result = g_variant_ref_sink(g_variant_new_from_bytes(G_VARIANT_TYPE(RESPONSE_TYPE), bytes, FALSE));
    if (!g_variant_is_normal_form(result))
        goto invalid;
    const char *message;
    guint left_rows;
    guint64 left_budget, count;
    GVariant *array_value = NULL;
    g_variant_get(result, "(&sutt@a(iiiisb))", &message, &left_rows, &left_budget, &count, &array_value);
    array = array_value;
    if (*message) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, message);
        return FALSE;
    }
    if (left_rows > *rows || left_budget > *budget ||
        g_variant_n_children(array) > MAX((gsize)SEARCH_RESULTS_LIMIT, (gsize)(SEARCH_MEMORY_LIMIT / sizeof(Match))))
        goto invalid;
    matches = g_array_new(FALSE, FALSE, sizeof(Match));
    g_array_set_clear_func(matches, result_match_clear);
    GVariantIter iter;
    g_variant_iter_init(&iter, array);
    Match m = {0};
    const char *replacement;
    gboolean has_replacement;
    gsize length = strlen(scan->text);
    glong char_length = g_utf8_strlen(scan->text, -1);
    while (g_variant_iter_next(&iter, "(iiii&sb)", &m.start, &m.end,
            &m.char_start, &m.char_end, &replacement, &has_replacement)) {
        if (!valid_offset(scan->text, length, m.start) || !valid_offset(scan->text, length, m.end) ||
            m.start > m.end || m.char_start < 0 || m.char_end < m.char_start ||
            m.char_end > char_length || !g_utf8_validate(replacement, -1, NULL))
            goto invalid;
        m.replacement = has_replacement ? g_strdup(replacement) : NULL;
        g_array_append_val(matches, m);
    }
    scan->matches = g_steal_pointer(&matches);
    scan->count = count;
    *rows = left_rows;
    *budget = (gsize)left_budget;
    return TRUE;

invalid:
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid response from the search worker.");
    return FALSE;
}

GSubprocess *search_worker_spawn(GError **error)
{
#ifdef G_OS_WIN32
    g_autofree gunichar2 *wide = g_new(gunichar2, 32768);
    DWORD length = GetModuleFileNameW(NULL, (LPWSTR)wide, 32768);
    if (!length || length >= 32768) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not locate the search worker.");
        return NULL;
    }
    g_autofree char *path = g_utf16_to_utf8(wide, length, NULL, NULL, error);
    if (!path)
        return NULL;
#else
    const char *path = "/proc/self/exe";
#endif
    return g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                           G_SUBPROCESS_FLAGS_STDERR_SILENCE, error, path, SEARCH_WORKER_OPTION, NULL);
}

int search_worker_main(void)
{
#ifdef G_OS_WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) < 0 || _setmode(_fileno(stdout), _O_BINARY) < 0)
        return 125;
#endif
    g_autoptr(GByteArray) input = g_byte_array_new();
    guint8 chunk[16384];
    for (;;) {
        size_t count = fread(chunk, 1, sizeof chunk, stdin);
        if (count > SEARCH_REQUEST_LIMIT - input->len)
            return 125;
        if (count)
            g_byte_array_append(input, chunk, (guint)count);
        if (count < sizeof chunk) {
            if (ferror(stdin))
                return 125;
            if (feof(stdin))
                break;
        }
    }
    g_autoptr(GBytes) bytes = g_byte_array_free_to_bytes(g_steal_pointer(&input));
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) reply = search_worker_execute(bytes, &error);
    if (!reply)
        return 125;
    gsize length;
    const void *data = g_bytes_get_data(reply, &length);
    return fwrite(data, 1, length, stdout) == length && fflush(stdout) == 0 ? 0 : 125;
}
