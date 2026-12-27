/* Compile and scan immutable UTF-8 snapshots without GTK dependencies. */
#include "search-engine.h"
#include <string.h>
/* Decode supported Find and Replace escape sequences into UTF-8 text. */
char *extended_text(const char *input, GError **error)
{
    g_autoptr(GString) output = g_string_new(NULL);
    for (const char *p = input; *p; ++p) {
        if (*p != '\\' || !p[1]) {
            g_string_append_c(output, *p);
            continue;
        }
        const char escape = *++p;
        switch (escape) {
        case 'n': g_string_append_c(output, '\n'); continue;
        case 'r': g_string_append_c(output, '\r'); continue;
        case 't': g_string_append_c(output, '\t'); continue;
        case '\\': g_string_append_c(output, '\\'); continue;
        case '0': break;
        default: {
            const char *formats = "bodxu";
            const char *form = strchr(formats, escape);
            if (!form) {
                g_string_append_c(output, '\\');
                g_string_append_c(output, escape);
                continue;
            }
            const guint bases[] = {2, 8, 10, 16, 16};
            const guint digits[] = {8, 3, 3, 2, 4};
            guint index = form - formats, value = 0;
            for (guint digit = 0; digit < digits[index]; ++digit) {
                int parsed = g_ascii_xdigit_value(p[1]);
                if (parsed < 0 || (guint)parsed >= bases[index])
                    goto invalid;
                value = value * bases[index] + parsed;
                ++p;
            }
            if (value && (escape == 'u' || value <= 255) && g_unichar_validate(value)) {
                g_string_append_unichar(output, value);
                continue;
            }
            break;
        }}
invalid:
        g_set_error_literal(error, G_REGEX_ERROR, G_REGEX_ERROR_REPLACE,
                            "Invalid extended escape. The editor cannot store NUL characters.");
        return NULL;
    }
    return g_string_free(g_steal_pointer(&output), FALSE);
}

/*
 * Compile the pattern and apply the user's literal, word, case, and newline
 * settings.
 */
GRegex *compile_search(const char *input, int mode, gboolean case_sensitive,
                              gboolean whole_word, gboolean dot_all, GError **error)
{
    if (strlen(input) > SEARCH_PATTERN_LIMIT) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The search expression exceeds 32 KiB.");
        return NULL;
    }
    if (!*input) {
        g_set_error_literal(error, G_REGEX_ERROR, G_REGEX_ERROR_COMPILE, "Enter text to find.");
        return NULL;
    }
    g_autofree char *extended = mode == MODE_EXTENDED ? extended_text(input, error) : NULL;
    if (mode == MODE_EXTENDED && !extended)
        return NULL;
    g_autofree char *literal = mode != MODE_REGEX ? g_regex_escape_string(extended ? extended : input, -1) : NULL;
    const char *pattern = literal ? literal : input;
    g_autofree char *words = whole_word ?
        g_strdup_printf("(?<![\\p{L}\\p{M}\\p{N}_])(?:%s)(?![\\p{L}\\p{M}\\p{N}_])", pattern) : NULL;
    GRegexCompileFlags flags = G_REGEX_MULTILINE | G_REGEX_NEWLINE_ANYCRLF;
    if (!case_sensitive)
        flags |= G_REGEX_CASELESS;
    if (mode == MODE_REGEX && dot_all)
        flags |= G_REGEX_DOTALL;
    g_autofree char *bounded = g_strconcat("(*LIMIT_MATCH=250000)(*LIMIT_RECURSION=1000)",
                                           words ? words : pattern, NULL);
    return g_regex_new(bounded, flags, 0, error);
}

/* Translate supported dollar-style references into GLib replacement syntax. */
char *regex_replacement(const char *input)
{
    GString *output = g_string_new(NULL);
    for (const char *p = input; *p; ++p) {
        if (*p == '\\' && p[1]) {
            g_string_append_c(output, *p++);
        } else if (*p == '$' && p[1] == '$') {
            ++p;
        } else if (*p == '$' && p[1] == '&') {
            g_string_append(output, "\\g<0>");
            ++p;
            continue;
        } else if (*p == '$' && g_ascii_isdigit(p[1])) {
            g_string_append(output, "\\g<");
            while (g_ascii_isdigit(p[1]))
                g_string_append_c(output, *++p);
            g_string_append_c(output, '>');
            continue;
        } else if (*p == '$' && p[1] == '{') {
            const char *end = strchr(p + 2, '}');
            if (end && end > p + 2) {
                g_string_append(output, "\\g<");
                g_string_append_len(output, p + 2, end - p - 2);
                g_string_append_c(output, '>');
                p = end;
                continue;
            }
        }
        g_string_append_c(output, *p);
    }
    return g_string_free(output, FALSE);
}

/* Free any replacement string owned by a match record. */
static void match_clear(gpointer value)
{
    Match *match = value;
    g_free(match->replacement);
}

/* Bound individual reference expansion before GLib allocates the result.
 * Each reference is conservatively budgeted at the largest captured span.
 * Case-changing escapes may expand a Unicode character into several. */
static gboolean replacement_fits(GMatchInfo *info, const char *replacement, gsize budget)
{
    gsize references = 0;
    gboolean casing = FALSE;
    for (const char *p = replacement; *p; ++p) {
        if (*p != '\\' || !p[1])
            continue;
        ++p;
        if (*p == 'g' || g_ascii_isdigit(*p))
            ++references;
        if (strchr("uUlL", *p))
            casing = TRUE;
    }
    gsize largest = 0;
    if (references) {
        int count = g_match_info_get_match_count(info);
        for (int i = 0; i < count; ++i) {
            int start, end;
            if (g_match_info_fetch_pos(info, i, &start, &end) && start >= 0 && end >= start)
                largest = MAX(largest, (gsize)(end - start));
        }
    }
    gsize allowance = casing ? budget / 4 : budget;
    gsize literal = strlen(replacement);
    return literal <= allowance && (!references || largest <= (allowance - literal) / references);
}

/*
 * Scan the requested range, retaining only the records needed for the
 * selected action.
 */
gboolean collect_matches(GRegex *regex, Scan *scan, int first, int last,
                                int action, int left, int right, int previous_zero,
                                gboolean backward, gboolean wrap, const char *replacement,
                                gboolean regex_mode, guint *rows, gsize *budget, GError **error)
{
    gboolean navigation = action == FIND_NEXT || action == REPLACE_ONE;
    /* A forward Find Next should not rescan potentially megabytes of text
     * before the caret on every press. Keep the full snapshot for regex
     * context, and only scan from the scope's beginning when wrapping. */
    if (action == FIND_NEXT && !backward && right > first && right <= last) {
        if (!collect_matches(regex, scan, right, last, action, left, right,
                             previous_zero, FALSE, FALSE, NULL, regex_mode,
                             rows, budget, error))
            return FALSE;
        if (scan->matches->len || !wrap)
            return TRUE;
        g_clear_pointer(&scan->matches, g_array_unref);
        scan->count = 0;
    }
    gsize text_size = strlen(scan->text);
    gsize original_size = replacement ? text_size : 0;
    gsize result_size = original_size;
    Match chosen = {.start = -1}, fallback = {.start = -1};
    g_autoptr(GMatchInfo) info = NULL;
    g_autoptr(GArray) matches = g_array_new(FALSE, FALSE, sizeof(Match));
    g_array_set_clear_func(matches, match_clear);
    /*
     * Match against the full snapshot so anchors and lookarounds retain their
     * normal context. Limit accepted matches to the requested range.
     */
    g_regex_match_full(regex, scan->text, -1, first, 0, &info, error);
    if (*error)
        return FALSE;
    while (g_match_info_matches(info)) {
        Match match = {0};
        g_match_info_fetch_pos(info, 0, &match.start, &match.end);
        if (match.start < 0 || match.end < match.start || (gsize)match.end > text_size ||
            ((guchar)scan->text[match.start] & 0xc0) == 0x80 ||
            ((guchar)scan->text[match.end] & 0xc0) == 0x80) {
            g_set_error_literal(error, G_REGEX_ERROR, G_REGEX_ERROR_MATCH,
                                "The expression matched part of a Unicode character.");
            return FALSE;
        }
        if (match.start > last)
            break;
        if (match.end > last) {
            if (!g_match_info_next(info, error))
                break;
            continue;
        }
        ++scan->count;
        gboolean selected = FALSE;
        if (navigation) {
            gboolean repeated = left == right && left == previous_zero &&
                                match.start == left && match.end == left;
            selected = action == REPLACE_ONE && match.start == left && match.end == right &&
                       (left != right || repeated);
            /*
             * Keep a wraparound candidate separately from the candidate in
             * the requested direction. An exact selection takes priority when
             * replacing one match.
             */
            if (!selected) {
                if (wrap && !repeated && (backward || fallback.start < 0))
                    fallback = match;
                if (!repeated && (backward ? match.end <= left : match.start >= right)) {
                    chosen = match;
                    if (!backward)
                        break;
                }
            }
        }

        gboolean keep = selected || (!navigation && replacement);
        if (!navigation && !replacement && action != COUNT && *rows) {
            --*rows;
            keep = TRUE;
        }
        if (keep) {
            if (replacement) {
                if (regex_mode && !replacement_fits(info, replacement, *budget)) {
                    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                                        "The replacement references exceed the 32 MiB operation limit.");
                    return FALSE;
                }
                match.replacement = regex_mode ?
                    g_match_info_expand_references(info, replacement, error) : g_strdup(replacement);
                if (!match.replacement)
                    return FALSE;
                if (!g_utf8_validate(match.replacement, -1, NULL)) {
                    g_free(match.replacement);
                    g_set_error_literal(error, G_REGEX_ERROR, G_REGEX_ERROR_REPLACE,
                                        "The replacement is not valid Unicode text.");
                    return FALSE;
                }
                gsize replacement_size = strlen(match.replacement);
                gsize cost = MAX(sizeof match + replacement_size + 1, (gsize)256);
                result_size = result_size - (match.end - match.start) + replacement_size;
                if (cost > *budget) {
                    g_free(match.replacement);
                    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                                        "The replacements exceed the 32 MiB operation limit.");
                    return FALSE;
                }
                *budget -= cost;
            }
            g_array_append_val(matches, match);
        }
        if (selected || !g_match_info_next(info, error))
            break;
    }
    if (*error)
        return FALSE;
    if (navigation && !matches->len) {
        Match match = chosen.start >= 0 ? chosen : fallback;
        if (match.start >= 0)
            g_array_append_val(matches, match);
    }
    if (result_size > MAX(original_size, SEARCH_MEMORY_LIMIT)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                            "The replacement would grow this document beyond 32 MiB.");
        return FALSE;
    }
    /* GTK needs character offsets. Walk the UTF-8 snapshot once in match order. */
    const char *previous = scan->text;
    int offset = 0;
    for (guint i = 0; i < matches->len; ++i) {
        Match *match = &g_array_index(matches, Match, i);
        const char *start = scan->text + match->start, *end = scan->text + match->end;
        match->char_start = offset + g_utf8_pointer_to_offset(previous, start);
        match->char_end = match->char_start + g_utf8_pointer_to_offset(start, end);
        previous = end;
        offset = match->char_end;
    }
    scan->matches = g_steal_pointer(&matches);
    return TRUE;
}

/* Free the document snapshot and its retained search matches. */
void scan_clear(gpointer data)
{
    Scan *scan = data;
    g_free(scan->text);
    g_clear_pointer(&scan->matches, g_array_unref);
}

/* Keep the caret or selected match inside the original selection. The first
 * navigation starts at the appropriate boundary, even without wraparound. */
void selection_navigation(int action, int first, int last,
                                 int *left, int *right, gboolean backward,
                                 gboolean started)
{
    if (action != FIND_NEXT && action != REPLACE_ONE)
        return;
    gboolean initial = !started && *left == first && *right == last;
    gboolean outside = *right < first || *left > last;
    if (initial || outside)
        *left = *right = backward ? last : first;
    else {
        *left = CLAMP(*left, first, last);
        *right = CLAMP(*right, first, last);
    }
}

