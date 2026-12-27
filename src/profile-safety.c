/* Reject costly custom number regex constructs and excessive profile data. */
#include "profile-safety.h"
#include <string.h>

typedef struct {
    gboolean consumes, alternatives_consume, before_atom, assertion;
    gboolean tail_repeat, before_repeat, entry_repeat, alternatives_repeat;
    int last;
} RegexFrame;

enum { NO_ATOM, SINGLE_ATOM, GROUP_ATOM, ZERO_ATOM, QUANTIFIED };

static void atom(RegexFrame *frame, int kind, gboolean consumes)
{
    frame->before_atom = frame->consumes;
    frame->before_repeat = frame->tail_repeat;
    if (consumes)
        frame->tail_repeat = FALSE;
    frame->consumes |= consumes;
    frame->last = kind;
}

static gboolean pattern_error(GError **error)
{
    g_set_error_literal(error, G_REGEX_ERROR, G_REGEX_ERROR_COMPILE,
        "Use a simple consuming number pattern (literal text, character classes, alternatives and optional groups). "
        "Repeated groups, complex lookarounds, backreferences, control verbs, adjacent variable-length repetitions and excessive repetitions are not supported.");
    return FALSE;
}

gboolean profile_number_pattern_valid(const char *pattern, GError **error)
{
    if (!*pattern)
        return TRUE;
    if (strlen(pattern) > 1024)
        return pattern_error(error);
    RegexFrame frames[17] = {{.alternatives_consume = TRUE}};
    guint depth = 0, repetitions = 0, unbounded = 0;
    /* Keep support for a leading case-insensitive modifier. */
    const char *start = g_str_has_prefix(pattern, "(?i)") ? pattern + 4 : pattern;
    for (const char *p = start; *p; ++p) {
        RegexFrame *frame = &frames[depth];
        switch (*p) {
        case '\\': {
            char escaped = *++p;
            if (!escaped || g_ascii_isdigit(escaped) || strchr("gkKQEC", escaped))
                return pattern_error(error);
            /* Braced Unicode properties and escapes are one atom. */
            if (strchr("pPxo", escaped) && p[1] == '{') {
                const char *end = strchr(p + 2, '}');
                if (!end)
                    return pattern_error(error);
                p = end;
            }
            gboolean anchor = strchr("bBAzZG", escaped) != NULL;
            atom(frame, anchor ? ZERO_ATOM : SINGLE_ATOM, !anchor);
            break;
        }
        case '[': {
            /* A class consumes one character. Skip its internal metacharacters,
             * including POSIX class notation and escaped closing brackets. */
            const char *q = p + 1;
            if (*q == '^')
                ++q;
            if (*q == ']')
                ++q;
            for (; *q && *q != ']'; ++q) {
                if (*q == '\\') {
                    if (!q[1] || q[1] == 'Q' || q[1] == 'E' || q[1] == 'C')
                        return pattern_error(error);
                    ++q;
                } else if (*q == '[' && q[1] == ':') {
                    const char *end = strstr(q + 2, ":]");
                    if (!end)
                        return pattern_error(error);
                    q = end + 1;
                }
            }
            if (!*q)
                return pattern_error(error);
            p = q;
            atom(frame, SINGLE_ATOM, TRUE);
            break;
        }
        case '(': {
            if (frame->assertion || p[1] == '*')
                return pattern_error(error);
            gboolean assertion = FALSE;
            if (p[1] == '?') {
                if (p[2] == ':')
                    p += 2;
                else if (p[2] == '=' || p[2] == '!') {
                    assertion = TRUE;
                    p += 2;
                } else if (p[2] == '<' && (p[3] == '=' || p[3] == '!')) {
                    assertion = TRUE;
                    p += 3;
                } else
                    return pattern_error(error);
            }
            if (depth == G_N_ELEMENTS(frames) - 1)
                return pattern_error(error);
            gboolean entry = !assertion && frame->tail_repeat;
            frames[++depth] = (RegexFrame){.alternatives_consume = TRUE, .assertion = assertion,
                .entry_repeat = entry, .tail_repeat = entry};
            break;
        }
        case ')': {
            if (!depth)
                return pattern_error(error);
            gboolean consumes = !frame->assertion && frame->alternatives_consume && frame->consumes;
            int kind = frame->assertion ? ZERO_ATOM : GROUP_ATOM;
            gboolean tail = frame->tail_repeat || frame->alternatives_repeat;
            --depth;
            atom(&frames[depth], kind, consumes);
            if (kind == GROUP_ATOM)
                frames[depth].tail_repeat |= tail;
            break;
        }
        case '|':
            if (frame->assertion)
                return pattern_error(error);
            frame->alternatives_consume &= frame->consumes;
            frame->consumes = FALSE;
            frame->alternatives_repeat |= frame->tail_repeat;
            frame->tail_repeat = frame->entry_repeat;
            frame->last = NO_ATOM;
            break;
        case '^': case '$':
            atom(frame, ZERO_ATOM, FALSE);
            break;
        case '?': case '*': case '+': case '{': {
            guint64 min = *p == '+' ? 1 : 0, max = *p == '?' ? 1 : G_MAXUINT64;
            if (*p == '{') {
                char *end;
                if (!g_ascii_isdigit(p[1]))
                    return pattern_error(error);
                min = g_ascii_strtoull(p + 1, &end, 10);
                max = min;
                if (*end == ',') {
                    if (g_ascii_isdigit(end[1]))
                        max = g_ascii_strtoull(end + 1, &end, 10);
                    else {
                        max = G_MAXUINT64;
                        ++end;
                    }
                }
                if (*end != '}' || min > 256 || (max != G_MAXUINT64 && (max > 256 || max < min)))
                    return pattern_error(error);
                p = end;
            }
            if (frame->assertion || (frame->last != SINGLE_ATOM && frame->last != GROUP_ATOM) ||
                (frame->last == GROUP_ATOM && max > 1) || ++repetitions > 16 ||
                (max == G_MAXUINT64 && ++unbounded > 8) ||
                (max > 1 && min != max && frame->before_repeat))
                return pattern_error(error);
            if (!min) {
                frame->consumes = frame->before_atom;
                frame->tail_repeat |= frame->before_repeat;
            }
            if (max > 1 && min != max)
                frame->tail_repeat = TRUE;
            frame->last = QUANTIFIED;
            /* Lazy and possessive suffixes are modifiers, not repetitions. */
            if (p[1] == '?' || p[1] == '+')
                ++p;
            break;
        }
        default:
            atom(frame, SINGLE_ATOM, TRUE);
            break;
        }
    }
    if (depth || !frames[0].alternatives_consume || !frames[0].consumes)
        return pattern_error(error);
    g_autoptr(GRegex) regex = g_regex_new(pattern, 0, 0, error);
    if (!regex)
        return FALSE;
    if (g_regex_match(regex, "", 0, NULL))
        return pattern_error(error);
    return TRUE;
}

/* Count tokens without allocating a potentially enormous split array. */
static gboolean token_list_valid(const char *value, guint *total)
{
    guint count = 0;
    for (const char *p = value; *p;) {
        while (*p && strchr(" \t\r\n", *p))
            ++p;
        const char *start = p;
        while (*p && !strchr(" \t\r\n", *p))
            ++p;
        if (p != start && ((gsize)(p - start) > 256 ||
            ++count > PROFILE_TOKEN_LIST_LIMIT || ++*total > PROFILE_TOKEN_LIMIT))
            return FALSE;
    }
    return TRUE;
}

static gboolean xml_text_valid(const char *text)
{
    if (!g_utf8_validate(text, -1, NULL))
        return FALSE;
    for (const char *p = text; *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if ((c < 0x20 && c != '\t' && c != '\n' && c != '\r') || c == 0xfffe || c == 0xffff)
            return FALSE;
    }
    return TRUE;
}

gboolean profile_structure_valid(GKeyFile *profile, GError **error)
{
    g_auto(GStrv) groups = g_key_file_get_groups(profile, NULL);
    guint rules = 0, tokens = 0;
    for (guint i = 0; groups[i]; ++i) {
        if (i > PROFILE_RULE_LIMIT + 16)
            goto too_large;
        if (g_str_has_prefix(groups[i], "Keyword ") || g_str_has_prefix(groups[i], "Delimiter ")) {
            if (++rules > PROFILE_RULE_LIMIT)
                goto too_large;
        }
        g_auto(GStrv) keys = g_key_file_get_keys(profile, groups[i], NULL, NULL);
        for (guint j = 0; keys && keys[j]; ++j) {
            if (j >= 128)
                goto too_large;
            g_autofree char *value = g_key_file_get_string(profile, groups[i], keys[j], error);
            if (!value)
                return FALSE;
            if (!xml_text_valid(value)) {
                g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "The profile contains invalid XML text.");
                return FALSE;
            }
            gboolean list = g_str_equal(keys[j], "Keywords") || g_str_equal(keys[j], "Tokens") ||
                g_str_equal(keys[j], "Operators") || g_str_equal(keys[j], "SpacedOperators");
            if (list && (g_str_equal(value, "true") || g_str_equal(value, "false")) &&
                g_str_has_prefix(groups[i], "Delimiter "))
                list = FALSE;
            if (list) {
                if (!token_list_valid(value, &tokens))
                    goto too_large;
            } else if (strlen(value) > 4096) {
                goto too_large;
            }
        }
    }
    return TRUE;

too_large:
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
        "Profile exceeds the limits: 128 custom rules, 8192 total tokens, "
        "2048 tokens per list, 256 bytes per token or 4096 bytes per other field.");
    return FALSE;
}

gboolean profile_limits_valid(GKeyFile *profile, GError **error)
{
    if (!profile_structure_valid(profile, error))
        return FALSE;
    g_autofree char *pattern = g_key_file_get_string(profile, "Language", "NumberPattern", NULL);
    return profile_number_pattern_valid(pattern ? pattern : "", error);
}
