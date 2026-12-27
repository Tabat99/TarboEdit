/*
 * TarboEdit native language profiles. The editor stores rules in INI files.
 * This module converts validated profiles to temporary GtkSourceView language
 * and style XML and supplies the marker metadata needed for folding.
 */

#include "dialog-chrome.h"
#include "profile.h"
#include "bounded-file.h"
#include "profile-safety.h"
#include "udl-import.h"

#include <errno.h>
#include <stdlib.h>
#include <glib/gstdio.h>

#define NATIVE_PROFILE_LIMIT (1024u * 1024u)

static const char group[] = "Language";
static const int profile_format_version = 2;

typedef enum { KEYWORD_RULE, DELIMITER_RULE, ANY_RULE } RuleKind;

/* Map a rule kind to the prefix used by its profile section. */
static const char *rule_prefix(RuleKind kind)
{
    return kind == KEYWORD_RULE ? "Keyword " : "Delimiter ";
}

/*
 * Extract the UUID from a section only if it belongs to the requested rule
 * kind.
 */
static const char *rule_id(const char *section, RuleKind kind)
{
    const char *prefix = rule_prefix(kind);
    if (!g_str_has_prefix(section, prefix))
        return NULL;
    const char *id = section + strlen(prefix);
    return g_uuid_string_is_valid(id) ? id : NULL;
}

/* Read a profile key as an allocated string, defaulting to an empty value. */
static char *section_value(GKeyFile *profile, const char *section, const char *key)
{
    char *value = g_key_file_get_string(profile, section, key, NULL);
    return value ? value : g_strdup("");
}


static const struct {
    const char *id;
    const char *label;
    const char *base;
    const char *colour;
} styles[] = {
    {"keyword", "Keywords", "def:keyword", "#6579bb"},
    {"comment", "Comments", "def:comment", "#557d68"},
    {"string", "Strings", "def:string", "#a66a42"},
    {"number", "Numbers", "def:decimal", "#9668aa"},
    {"section", "Code sections", "def:preprocessor", "#88812e"},
    {"operator", "Operators touching other text", "def:operator", "#677b9e"},
    {"spaced-operator", "Whitespace-separated operators", "def:operator", "#8c7298"},
};

/* Build the directory path for native language profiles. */
static char *profile_directory(const char *config_dir)
{
    return g_build_filename(config_dir, "profiles", NULL);
}

/* Recognise the UUID-based names used for installed profile files. */
static gboolean valid_profile_filename(const char *name)
{
    if (!g_str_has_suffix(name, ".ini"))
        return FALSE;
    g_autofree char *uuid = g_strndup(name, strlen(name) - 4);
    return g_uuid_string_is_valid(uuid);
}

/* Read a value from the profile's main Language section. */
static char *profile_value(GKeyFile *profile, const char *key)
{
    return section_value(profile, group, key);
}

/* Emit an escaped metadata property in the generated language XML. */
static void append_property(GString *xml, const char *key, const char *value)
{
    g_autofree char *escaped = g_markup_escape_text(value, -1);
    g_string_append_printf(xml, "    <property name=\"%s\">%s</property>\n", key, escaped);
}

/*
 * Emit a literal marker as an escaped regular expression inside an XML
 * element.
 */
static void append_regex(GString *xml, const char *element, const char *literal)
{
    /*
     * Escape for the regex engine first, then for the XML document that
     * carries the pattern.
     */
    g_autofree char *regex = g_regex_escape_string(literal, -1);
    g_autofree char *escaped = g_markup_escape_text(regex, -1);
    g_string_append_printf(xml, "      <%s>%s</%s>\n", element, escaped, element);
}

/* Define a syntax region and add its reference to the active context list. */
static void append_range(GString *xml, GString *contexts, const char *id, const char *style,
                         const char *start, const char *end, gboolean single_line)
{
    if (!*start)
        return;

    g_string_append_printf(xml, "    <context id=\"%s\" style-ref=\"%s\" class=\"%s\"%s>\n",
        id, style, style, single_line ? " end-at-line-end=\"true\"" : "");
    append_regex(xml, "start", start);
    if (end)
        append_regex(xml, "end", end);
    if (g_str_equal(style, "string"))
        g_string_append(xml, "      <include><context ref=\"def:escape\"/></include>\n");
    g_string_append(xml, "    </context>\n");
    g_string_append_printf(contexts, "        <context ref=\"%s\"/>\n", id);
}

/* Include comment-only rules inside the applicable syntax context. */
static void append_comment(GString *xml, GString *refs, const char *id, const char *start,
                           const char *end, const GString *rules)
{
    if (!*start || (end && !*end))
        return;
    if (!rules->len) {
        append_range(xml, refs, id, "comment", start, end, end == NULL);
        return;
    }
    g_string_append_printf(xml, "    <context id=\"%s\" style-ref=\"comment\" class=\"comment\"%s>\n",
                           id, end ? "" : " end-at-line-end=\"true\"");
    append_regex(xml, "start", start);
    if (end)
        append_regex(xml, "end", end);
    g_string_append_printf(xml, "      <include>\n%s      </include>\n    </context>\n", rules->str);
    g_string_append_printf(refs, "        <context ref=\"%s\"/>\n", id);
}

/* Build the legacy keyword context from the profile's keyword list. */
static void append_keywords(GString *xml, GString *contexts, const char *keywords)
{
    g_auto(GStrv) words = g_strsplit_set(keywords, " \t\r\n", -1);
    g_autoptr(GString) elements = g_string_new(NULL);
    for (guint i = 0; words[i]; ++i) {
        if (*words[i])
            append_regex(elements, "keyword", words[i]);
    }
    if (!elements->len)
        return;

    g_string_append_printf(xml, "    <context id=\"keywords\" style-ref=\"keyword\" class=\"keyword\" extend-parent=\"false\">\n%s    </context>\n",
                           elements->str);
    g_string_append(contexts, "        <context ref=\"keywords\"/>\n");
}

/* Sort longer tokens before shorter tokens that might match the same prefix. */
static int longest_token_first(const void *a, const void *b)
{
    const char *first = *(char *const *)a;
    const char *second = *(char *const *)b;
    gsize first_length = strlen(first);
    gsize second_length = strlen(second);
    return (first_length < second_length) - (first_length > second_length);
}

/* Emit a token alternation with the requested prefix or boundary rules. */
static void append_token_rule(GString *xml, GString *refs, const char *id,
                                  const char *token_list, gboolean prefix,
                                  gboolean whitespace, gboolean touching)
{
    g_auto(GStrv) tokens = g_strsplit_set(token_list, " \t\r\n", -1);
    qsort(tokens, g_strv_length(tokens), sizeof(char *), longest_token_first);
    g_autoptr(GString) alternatives = g_string_new(NULL);
    for (guint i = 0; tokens[i]; ++i) {
        if (!*tokens[i])
            continue;
        g_autofree char *literal = g_regex_escape_string(tokens[i], -1);
        if (alternatives->len)
            g_string_append_c(alternatives, '|');
        g_string_append(alternatives, literal);
    }
    if (!alternatives->len)
        return;

    g_autofree char *escaped = g_markup_escape_text(alternatives->str, -1);
    const char *before = touching ? "" : whitespace ? "(?&lt;!\\S)" : "(?&lt;![\\p{L}\\p{N}_])";
    const char *after = touching ? "" : whitespace ? "(?!\\S)" :
        prefix ? "[\\p{L}\\p{N}_]*" : "(?![\\p{L}\\p{N}_])";
    g_string_append_printf(xml, "    <context id=\"%s\" class=\"%s\" style-ref=\"%s\" extend-parent=\"false\">"
                                "<match>%s(?:%s)%s</match></context>\n",
                           id, id, id, before, escaped, after);
    g_string_append_printf(refs, "        <context ref=\"%s\"/>\n", id);
}

/* Emit the custom number pattern as a syntax highlighting context. */
static void append_match(GString *xml, GString *refs, const char *regex)
{
    g_autofree char *escaped = g_markup_escape_text(regex, -1);
    g_string_append_printf(xml, "    <context id=\"numbers\" style-ref=\"number\" class=\"number\" extend-parent=\"false\">"
                                "<match>%s</match></context>\n", escaped);
    g_string_append(refs, "        <context ref=\"numbers\"/>\n");
}

/* Build the escaped literal marker pattern for language XML. */
static char *delimiter_pattern(const char *marker, gboolean whole_words)
{
    g_autofree char *regex = g_regex_escape_string(marker, -1);
    g_autofree char *escaped = g_markup_escape_text(regex, -1);
    if (!whole_words)
        return g_steal_pointer(&escaped);
    return g_strdup_printf("(?&lt;![\\p{L}\\p{N}_])%s(?![\\p{L}\\p{N}_])", escaped);
}

/* Emit a literal delimiter with optional word boundaries. */
static void append_delimiter_marker(GString *xml, const char *element, const char *marker,
                                    gboolean whole_words)
{
    g_autofree char *pattern = delimiter_pattern(marker, whole_words);
    g_string_append_printf(xml, "      <%s>%s</%s>\n", element, pattern, element);
}

/* Translate a delimiter rule and its nesting options into language contexts. */
static void append_delimiter(GKeyFile *profile, const char *section, const char *id,
                             GString *xml, const GString *tokens, const GString *remarks,
                             const GString *strings, const GString *ranges)
{
    g_autofree char *start = section_value(profile, section, "Start");
    g_autofree char *end = section_value(profile, section, "End");
    g_autofree char *escape = section_value(profile, section, "Escape");
    if (!*start || !*end)
        return;

    gboolean whole_words = g_key_file_get_boolean(profile, section, "WholeWords", NULL);
    gboolean markers_only = g_key_file_get_boolean(profile, section, "MarkersOnly", NULL);
    gboolean single_line = g_key_file_get_boolean(profile, section, "SingleLine", NULL);
    gboolean in_comment = g_key_file_get_boolean(profile, section, "InComment", NULL);
    g_string_append_printf(xml, "    <context id=\"delimiter-%s\" class=\"section delimiter-%s\"", id, id);
    if (!markers_only)
        g_string_append_printf(xml, " style-ref=\"delimiter-%s\"", id);
    if (in_comment)
        g_string_append(xml, " extend-parent=\"false\"");
    g_string_append(xml, single_line ? " end-at-line-end=\"true\">\n" : ">\n");
    append_delimiter_marker(xml, "start", start, whole_words);
    append_delimiter_marker(xml, "end", end, whole_words);
    g_autoptr(GString) nested = g_string_new(NULL);
    gboolean foldable = !single_line && g_key_file_get_boolean(profile, section, "Foldable", NULL);
    if (markers_only || foldable) {
        g_autofree char *style = markers_only ? g_strdup_printf(" style-ref=\"delimiter-%s\"", id) : g_strdup("");
        const char *markers[] = {"start", "end"};
        for (guint i = 0; i < G_N_ELEMENTS(markers); ++i) {
            g_autofree char *fold_class = foldable ?
                g_strdup_printf(" class=\"tarbo-fold-%s tarbo-fold-rule-%s\"", markers[i], id) : g_strdup("");
            g_string_append_printf(nested, "        <context sub-pattern=\"0\" where=\"%s\"%s%s/>\n",
                                   markers[i], style, fold_class);
        }
    }
    if (*escape) {
        g_autofree char *literal = g_regex_escape_string(escape, -1);
        g_autofree char *escaped = g_markup_escape_text(literal, -1);
        g_string_append_printf(nested, "        <context><match>%s.</match></context>\n", escaped);
    }
    g_autofree char *middle = section_value(profile, section, "Middle");
    if (foldable && *middle) {
        g_autofree char *pattern = delimiter_pattern(middle, whole_words);
        g_autofree char *style = markers_only ? g_strdup_printf(" style-ref=\"delimiter-%s\"", id) : g_strdup("");
        g_string_append_printf(nested, "        <context class=\"tarbo-fold-middle tarbo-fold-rule-%s\"%s "
                               "extend-parent=\"false\"><match>%s</match></context>\n", id, style, pattern);
    }
    if (!in_comment && g_key_file_get_boolean(profile, section, "Comments", NULL))
        g_string_append(nested, remarks->str);
    if (g_key_file_get_boolean(profile, section, "Delimiters", NULL))
        g_string_append(nested, ranges->str);
    if (g_key_file_get_boolean(profile, section, "Strings", NULL))
        g_string_append(nested, strings->str);
    // Token contexts let this delimiter close even if its end marker is also a keyword.
    if (g_key_file_get_boolean(profile, section, "Tokens", NULL))
        g_string_append(nested, tokens->str);
    if (nested->len)
        g_string_append_printf(xml, "      <include>\n%s      </include>\n", nested->str);
    g_string_append(xml, "    </context>\n");
}

/* Declare the styles referenced by generated keyword or delimiter rules. */
static void append_rule_styles(GString *xml, GKeyFile *profile, GStrv sections, RuleKind kind)
{
    for (guint i = 0; sections[i]; ++i) {
        const char *id = rule_id(sections[i], kind);
        if (!id)
            continue;
        g_autofree char *name = section_value(profile, sections[i], "Name");
        g_autofree char *escaped = g_markup_escape_text(*name ? name : "Custom rule", -1);
        g_string_append_printf(xml, "    <style id=\"%s-%s\" name=\"%s\" map-to=\"%s\"/>\n",
            kind == KEYWORD_RULE ? "keyword" : "delimiter", id, escaped,
            kind == KEYWORD_RULE ? "def:keyword" : "def:string");
    }
}

/*
 * Generate a complete GtkSourceView language definition from a native
 * profile.
 */
static GString *language_xml(GKeyFile *profile, const char *id)
{
    g_autofree char *name = profile_value(profile, "Name");
    g_autofree char *escaped = g_markup_escape_text(name, -1);
    g_autofree char *globs = profile_value(profile, "Globs");
    g_autofree char *keywords = profile_value(profile, "Keywords");
    g_autofree char *line = profile_value(profile, "LineComment");
    g_autofree char *block_start = profile_value(profile, "BlockStart");
    g_autofree char *block_end = profile_value(profile, "BlockEnd");
    g_autofree char *quote = profile_value(profile, "Quote");
    g_autofree char *other_quote = profile_value(profile, "OtherQuote");
    g_autofree char *section_start = profile_value(profile, "SectionStart");
    g_autofree char *section_end = profile_value(profile, "SectionEnd");
    gboolean numbers = g_key_file_get_boolean(profile, group, "Numbers", NULL);

    GString *xml = g_string_new("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
    g_string_append_printf(xml, "<language id=\"%s\" name=\"%s\" version=\"2.0\" section=\"Custom\">\n"
                               "  <metadata>\n", id, escaped);
    if (*globs) {
        g_auto(GStrv) patterns = g_strsplit(globs, ";", -1);
        for (guint i = 0; patterns[i]; ++i)
            g_strstrip(patterns[i]);
        g_autofree char *joined = g_strjoinv(";", patterns);
        append_property(xml, "globs", joined);
    }
    if (*line)
        append_property(xml, "line-comment-start", line);
    g_autofree char *tab_width = profile_value(profile, "TabWidth");
    g_autofree char *indent_style = profile_value(profile, "IndentStyle");
    if (*tab_width)
        append_property(xml, "tarbo-tab-width", tab_width);
    if (*indent_style)
        append_property(xml, "tarbo-indent-style", indent_style);
    if (*block_start && *block_end) {
        append_property(xml, "block-comment-start", block_start);
        append_property(xml, "block-comment-end", block_end);
    }
    g_auto(GStrv) sections = g_key_file_get_groups(profile, NULL);
    gboolean has_folding = FALSE;
    for (guint i = 0; sections[i]; ++i) {
        const char *id = rule_id(sections[i], DELIMITER_RULE);
        if (!id || !g_key_file_get_boolean(profile, sections[i], "Foldable", NULL) ||
            g_key_file_get_boolean(profile, sections[i], "SingleLine", NULL))
            continue;
        g_autofree char *start = section_value(profile, sections[i], "Start");
        g_autofree char *end = section_value(profile, sections[i], "End");
        if (!*start || !*end)
            continue;
        /*
         * The folding module uses these character counts to advance past
         * highlighted delimiter tokens.
         */
        g_autofree char *start_key = g_strconcat("tarbo-fold-start-", id, NULL);
        g_autofree char *end_key = g_strconcat("tarbo-fold-end-", id, NULL);
        g_autofree char *start_length = g_strdup_printf("%ld", g_utf8_strlen(start, -1));
        g_autofree char *end_length = g_strdup_printf("%ld", g_utf8_strlen(end, -1));
        append_property(xml, start_key, start_length);
        append_property(xml, end_key, end_length);
        g_autofree char *middle = section_value(profile, sections[i], "Middle");
        if (*middle) {
            g_autofree char *key = g_strconcat("tarbo-fold-middle-", id, NULL);
            g_autofree char *length = g_strdup_printf("%ld", g_utf8_strlen(middle, -1));
            append_property(xml, key, length);
        }
        has_folding = TRUE;
    }
    if (has_folding)
        append_property(xml, "tarbo-foldable", "true");
    g_string_append(xml, "  </metadata>\n  <styles>\n");
    for (guint i = 0; i < G_N_ELEMENTS(styles); ++i)
        g_string_append_printf(xml, "    <style id=\"%s\" name=\"%s\" map-to=\"%s\"/>\n",
                               styles[i].id, styles[i].label, styles[i].base);
    append_rule_styles(xml, profile, sections, KEYWORD_RULE);
    append_rule_styles(xml, profile, sections, DELIMITER_RULE);
    g_string_append(xml, "  </styles>\n");
    if (g_key_file_get_boolean(profile, group, "IgnoreCase", NULL))
        g_string_append(xml, "  <default-regex-options case-sensitive=\"false\"/>\n");
    g_string_append(xml, "  <definitions>\n");

    g_autoptr(GString) remarks = g_string_new(NULL);
    g_autoptr(GString) strings = g_string_new(NULL);
    g_autoptr(GString) tokens = g_string_new(NULL);
    g_autoptr(GString) ranges = g_string_new(NULL);
    g_autoptr(GString) comment_ranges = g_string_new(NULL);
    for (guint i = 0; sections[i]; ++i) {
        const char *id = rule_id(sections[i], DELIMITER_RULE);
        if (!id || !g_key_file_get_boolean(profile, sections[i], "InComment", NULL))
            continue;
        g_autofree char *start = section_value(profile, sections[i], "Start");
        g_autofree char *end = section_value(profile, sections[i], "End");
        if (*start && *end)
            g_string_append_printf(comment_ranges, "        <context ref=\"delimiter-%s\"/>\n", id);
    }
    append_comment(xml, remarks, "block-comment", block_start, block_end, comment_ranges);
    append_range(xml, remarks, "line-comment", "comment", line, NULL, TRUE);
    append_range(xml, strings, "first-string", "string", quote, quote, TRUE);
    if (!g_str_equal(quote, other_quote))
        append_range(xml, strings, "second-string", "string", other_quote, other_quote, TRUE);

    for (guint i = 0; sections[i]; ++i) {
        const char *keyword_id = rule_id(sections[i], KEYWORD_RULE);
        if (keyword_id) {
            g_autofree char *context_id = g_strconcat("keyword-", keyword_id, NULL);
            g_autofree char *words = section_value(profile, sections[i], "Tokens");
            append_token_rule(xml, tokens, context_id, words,
                g_key_file_get_boolean(profile, sections[i], "Prefix", NULL), FALSE, FALSE);
        }

        const char *delimiter_id = rule_id(sections[i], DELIMITER_RULE);
        if (delimiter_id && !g_key_file_get_boolean(profile, sections[i], "InComment", NULL)) {
            g_autofree char *start = section_value(profile, sections[i], "Start");
            g_autofree char *end = section_value(profile, sections[i], "End");
            if (*start && *end)
                g_string_append_printf(ranges, "        <context ref=\"delimiter-%s\"/>\n", delimiter_id);
        }
    }

    append_keywords(xml, tokens, keywords);
    if (numbers) {
        g_autofree char *regex = profile_value(profile, "NumberPattern");
        append_match(xml, tokens, *regex ? regex : "\\b[0-9]+(?:\\.[0-9]+)?\\b");
    }
    g_autofree char *operators = profile_value(profile, "Operators");
    g_autofree char *spaced = profile_value(profile, "SpacedOperators");
    append_token_rule(xml, tokens, "operator", operators, FALSE, FALSE, TRUE);
    append_token_rule(xml, tokens, "spaced-operator", spaced, FALSE, TRUE, FALSE);

    for (guint i = 0; sections[i]; ++i) {
        const char *delimiter_id = rule_id(sections[i], DELIMITER_RULE);
        if (delimiter_id)
            append_delimiter(profile, sections[i], delimiter_id, xml, tokens, remarks, strings, ranges);
    }

    g_autoptr(GString) contexts = g_string_new(remarks->str);
    g_string_append(contexts, ranges->str);
    if (*section_end)
        append_range(xml, contexts, "code-section", "section", section_start, section_end, FALSE);
    g_string_append(contexts, strings->str);
    g_string_append(contexts, tokens->str);
    if (contexts->len)
        g_string_append_printf(xml, "    <context id=\"%s\">\n      <include>\n%s"
                                   "      </include>\n    </context>\n", id, contexts->str);
    else
        g_string_append_printf(xml, "    <context id=\"%s\"/>\n", id);
    g_string_append(xml, "  </definitions>\n</language>\n");
    return xml;
}

/* Generate a light or dark colour scheme for the profile's styles. */
static GString *scheme_xml(GKeyFile *profile, const char *id, gboolean dark)
{
    g_autofree char *name = profile_value(profile, "Name");
    g_autofree char *escaped = g_markup_escape_text(name, -1);
    GString *xml = g_string_new("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
    g_string_append_printf(xml, "<style-scheme id=\"%s-%s\" name=\"%s\" version=\"1.0\" parent-scheme=\"%s\">\n",
                           id, dark ? "dark" : "light", escaped, dark ? APPEARANCE_DARK : APPEARANCE_LIGHT);
    for (guint i = 0; i < G_N_ELEMENTS(styles); ++i) {
        g_autofree char *value = g_key_file_get_string(profile, "Colours", styles[i].id, NULL);
        GdkRGBA colour;
        if (value && gdk_rgba_parse(&colour, value)) {
            g_string_append_printf(xml, "  <style name=\"%s:%s\" foreground=\"#%02x%02x%02x\"/>\n",
                id, styles[i].id, (unsigned)(colour.red * 255 + 0.5),
                (unsigned)(colour.green * 255 + 0.5), (unsigned)(colour.blue * 255 + 0.5));
        }
    }
    g_auto(GStrv) sections = g_key_file_get_groups(profile, NULL);
    for (guint i = 0; sections[i]; ++i) {
        const char *section = sections[i];
        const char *id_keyword = rule_id(section, KEYWORD_RULE);
        const char *id_delimiter = rule_id(section, DELIMITER_RULE);
        if (!id_keyword && !id_delimiter)
            continue;

        g_string_append_printf(xml, "  <style name=\"%s:%s-%s\"", id,
            id_keyword ? "keyword" : "delimiter", id_keyword ? id_keyword : id_delimiter);
        const char *colours[] = {"Foreground", "Background"};
        const char *attributes[] = {"foreground", "background"};
        for (guint j = 0; j < G_N_ELEMENTS(colours); ++j) {
            g_autofree char *value = section_value(profile, section, colours[j]);
            GdkRGBA colour;
            if (gdk_rgba_parse(&colour, value))
                g_string_append_printf(xml, " %s=\"#%02x%02x%02x\"", attributes[j],
                    (unsigned)(colour.red * 255 + 0.5), (unsigned)(colour.green * 255 + 0.5),
                    (unsigned)(colour.blue * 255 + 0.5));
        }
        const char *formatting[] = {"bold", "italic", "underline"};
        for (guint j = 0; j < G_N_ELEMENTS(formatting); ++j) {
            if (g_key_file_get_boolean(profile, section, formatting[j], NULL))
                g_string_append_printf(xml, " %s=\"true\"", formatting[j]);
        }
        g_string_append(xml, "/>\n");
    }
    g_string_append(xml, "</style-scheme>\n");
    return xml;
}

/*
 * Write one generated XML file to the application's temporary profile
 * directory.
 */
static void write_generated(const char *dir, const char *id, const char *suffix, GString *xml)
{
    g_autofree char *filename = g_strconcat(id, suffix, NULL);
    g_autofree char *path = g_build_filename(dir, filename, NULL);
    g_autoptr(GError) error = NULL;
    if (!g_file_set_contents(path, xml->str, xml->len, &error))
        g_warning("Could not generate %s: %s", filename, error->message);
}

/* Remove old files from the private directory used for generated profiles. */
void profile_remove_generated(const char *output_dir)
{
    g_autoptr(GDir) dir = g_dir_open(output_dir, 0, NULL);
    const char *name;
    while (dir && (name = g_dir_read_name(dir))) {
        g_autofree char *path = g_build_filename(output_dir, name, NULL);
        g_unlink(path);
    }
}

static gboolean valid_number_pattern(GKeyFile *profile, GError **error)
{
    g_autofree char *pattern = profile_value(profile, "NumberPattern");
    return profile_number_pattern_valid(pattern, error);
}

static gboolean load_profile(GKeyFile *profile, const char *filename, GError **error);

/* Validate installed profiles and regenerate their language and style XML. */
void profile_generate_all(const char *config_dir, const char *output_dir)
{
    profile_remove_generated(output_dir);
    g_autofree char *directory = profile_directory(config_dir);
    g_autoptr(GDir) dir = g_dir_open(directory, 0, NULL);
    const char *name;
    guint generated = 0, examined = 0;
    gsize remaining = PROFILE_TOTAL_XML_LIMIT;
    while (dir && (name = g_dir_read_name(dir))) {
        if (!valid_profile_filename(name))
            continue;
        g_autofree char *path = g_build_filename(directory, name, NULL);
        g_autoptr(GKeyFile) profile = g_key_file_new();
        g_autoptr(GError) error = NULL;
        if (generated >= PROFILE_INSTALLED_LIMIT || remaining == 0 || examined >= PROFILE_SCAN_LIMIT) {
            g_warning("Skipping additional language profiles: generation limit reached.");
            break;
        }
        ++examined;
        if (!load_profile(profile, path, &error) || !profile_limits_valid(profile, &error)) {
            g_warning("Skipping profile %s: %s", name, error->message);
            continue;
        }
        g_autofree char *uuid = g_strndup(name, strlen(name) - 4);
        g_autofree char *id = g_strconcat(PROFILE_PREFIX, uuid, NULL);
        g_autoptr(GString) language = language_xml(profile, id);
        g_autoptr(GString) dark = NULL;
        g_autoptr(GString) light = NULL;
        if (g_key_file_get_boolean(profile, group, "CustomColours", NULL)) {
            dark = scheme_xml(profile, id, TRUE);
            light = scheme_xml(profile, id, FALSE);
        }
        gsize total = language->len + (dark ? dark->len : 0) + (light ? light->len : 0);
        if (total > PROFILE_XML_LIMIT || total > remaining) {
            g_warning("Skipping profile %s: generated XML exceeds its size limit.", name);
            continue;
        }
        remaining -= total;
        ++generated;
        write_generated(output_dir, id, ".lang", language);
        if (dark) {
            write_generated(output_dir, id, "-dark.xml", dark);
            write_generated(output_dir, id, "-light.xml", light);
        }
    }
}

static const struct {
    const char *key;
    const char *label;
    const char *placeholder;
    const char *initial;
} fields[] = {
    {"Name", "_Profile name", "My language", ""},
    {"Globs", "File _patterns", "*.mys;*.ms", ""},
    {"Keywords", "_Keywords", "if else return", ""},
    {"LineComment", "_Line comment", "", ""},
    {"BlockStart", "Block comment _start", "", ""},
    {"BlockEnd", "Block comment _end", "", ""},
    {"Quote", "String _delimiter", "", "\""},
    {"OtherQuote", "Second string deli_miter", "", "'"},
    {"SectionStart", "Code section s_tart", "", ""},
    {"SectionEnd", "Code section en_d", "", ""},
    {"Operators", "Touching _operators", "+ - == ->", ""},
    {"SpacedOperators", "_Spaced operators", "and or in", ""},
    {"NumberPattern", "Number _regular expression", "Blank uses decimal numbers", ""},
    {"TabWidth", "Tab _width", "1–32 (default 4)", ""},
    {"IndentStyle", "_Indent with", "tabs or spaces (default tabs)", ""},
};

/* Attach a mnemonic label and its control to one row of the profile editor. */
static void dialog_row(GtkGrid *grid, int row, const char *label_text, GtkWidget *control)
{
    GtkWidget *label = gtk_label_new_with_mnemonic(label_text);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), control);
    gtk_grid_attach(grid, label, 0, row, 1, 1);
    gtk_grid_attach(grid, control, 1, row, 1, 1);
}

/* Create and pack the grid used for dialog contents. */
static GtkGrid *dialog_grid(GtkWidget *dialog)
{
    GtkGrid *grid = GTK_GRID(gtk_grid_new());
    gtk_grid_set_row_spacing(grid, 8);
    gtk_grid_set_column_spacing(grid, 16);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), GTK_WIDGET(grid));
    return grid;
}

/* Show a profile validation or storage error in a modal dialog. */
static void profile_error(GtkWindow *parent, const char *title, const char *detail)
{
    GtkWidget *error = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", title);
    gtk_window_set_title(GTK_WINDOW(error), "Language Profiles");
    style_dialog(error);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(error), "%s", detail);
    gtk_dialog_run(GTK_DIALOG(error));
    gtk_widget_destroy(error);
}

/* Ask for a native profile or Notepad++ UDL export to import. */
static char *choose_profile_file(GtkWindow *parent)
{
    GtkWidget *dialog = gtk_file_chooser_dialog_new("Load Language Profile", parent,
        GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(dialog);
    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog), TRUE);
    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "TarboEdit profiles (*.ini)");
    gtk_file_filter_add_pattern(filter, "*.ini");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
    GtkFileFilter *udl = gtk_file_filter_new();
    gtk_file_filter_set_name(udl, "Notepad++ UDL exports (*.xml)");
    gtk_file_filter_add_pattern(udl, "*.[xX][mM][lL]");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), udl);
    GtkFileFilter *both = gtk_file_filter_new();
    gtk_file_filter_set_name(both, "Language profiles (*.ini, *.xml)");
    gtk_file_filter_add_pattern(both, "*.ini");
    gtk_file_filter_add_pattern(both, "*.[xX][mM][lL]");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), both);
    gtk_file_chooser_set_filter(GTK_FILE_CHOOSER(dialog), both);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);

    char *path = NULL;
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT)
        path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
    gtk_widget_destroy(dialog);
    return path;
}

/*
 * Let the user create, edit, or import a profile and return the selected
 * path.
 */
static char *choose_profile(GtkWindow *parent, const char *directory, gboolean *loaded)
{
    const int load_response = 1;
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Language Profiles", parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL,
        "_Load Profile…", load_response, "_Continue", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(dialog);
    GtkGrid *grid = dialog_grid(dialog);
    GtkComboBoxText *picker = GTK_COMBO_BOX_TEXT(gtk_combo_box_text_new());
    gtk_combo_box_text_append(picker, "", "Create a new profile");
    gtk_widget_set_hexpand(GTK_WIDGET(picker), TRUE);
    g_autoptr(GDir) dir = g_dir_open(directory, 0, NULL);
    const char *name;
    guint examined = 0;
    while (dir && (name = g_dir_read_name(dir))) {
        if (!valid_profile_filename(name))
            continue;
        if (examined++ >= PROFILE_SCAN_LIMIT) {
            g_warning("Skipping additional entries in the language profile picker.");
            break;
        }
        g_autofree char *path = g_build_filename(directory, name, NULL);
        g_autoptr(GKeyFile) profile = g_key_file_new();
        if (!load_profile(profile, path, NULL))
            continue;
        g_autofree char *label = profile_value(profile, "Name");
        if (g_utf8_strlen(label, -1) > 128) {
            g_autofree char *short_label = g_utf8_substring(label, 0, 128);
            g_free(label);
            label = g_strconcat(short_label, "…", NULL);
        }
        gtk_combo_box_text_append(picker, name, *label ? label : name);
    }

    dialog_row(grid, 0, "_Profile", GTK_WIDGET(picker));
    gtk_combo_box_set_active(GTK_COMBO_BOX(picker), 0);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(dialog);

    char *selected = NULL;
    int response;
    while ((response = gtk_dialog_run(GTK_DIALOG(dialog))) == load_response) {
        selected = choose_profile_file(GTK_WINDOW(dialog));
        if (selected) {
            *loaded = TRUE;
            break;
        }
    }
    if (response == GTK_RESPONSE_ACCEPT) {
        const char *choice = gtk_combo_box_get_active_id(GTK_COMBO_BOX(picker));
        if (choice)
            selected = *choice ? g_build_filename(directory, choice, NULL) : g_strdup("");
    }
    gtk_widget_destroy(dialog);
    return selected;
}

/* Read a native profile and validate its name and supported format version. */
static gboolean load_profile(GKeyFile *profile, const char *filename, GError **error)
{
    g_autoptr(GFile) file = g_file_new_for_path(filename);
    gsize length;
    g_autofree char *contents = bounded_file_read(file, NATIVE_PROFILE_LIMIT, &length, NULL, NULL, error);
    if (!contents)
        return FALSE;
    if (!g_utf8_validate(contents, length, NULL)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Native profiles must be UTF-8.");
        return FALSE;
    }
    if (!g_key_file_load_from_data(profile, contents, length, G_KEY_FILE_KEEP_COMMENTS, error))
        return FALSE;
    g_autofree char *name = profile_value(profile, "Name");
    if (!*g_strstrip(name)) {
        g_set_error_literal(error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                            "Choose a TarboEdit profile with a [Language] section and a Name.");
        return FALSE;
    }
    if (g_key_file_has_key(profile, group, "FormatVersion", NULL)) {
        g_autoptr(GError) version_error = NULL;
        int version = g_key_file_get_integer(profile, group, "FormatVersion", &version_error);
        if (version_error || version < 1 || version > profile_format_version) {
            g_set_error_literal(error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                                "This TarboEdit profile format version is unsupported.");
            return FALSE;
        }
    }
    return TRUE;
}

static const struct {
    const char *key;
    const char *label;
    RuleKind kind;
} rule_options[] = {
    {"Prefix", "Match keyword prefixes", KEYWORD_RULE},
    {"SingleLine", "Stop at end of line", DELIMITER_RULE},
    {"WholeWords", "Match whole words only", DELIMITER_RULE},
    {"MarkersOnly", "Style only the start and end markers", DELIMITER_RULE},
    {"Tokens", "Highlight keywords, numbers and operators inside", DELIMITER_RULE},
    {"Comments", "Highlight comments inside", DELIMITER_RULE},
    {"Strings", "Highlight strings inside", DELIMITER_RULE},
    {"Delimiters", "Allow nested delimiter rules", DELIMITER_RULE},
    {"Foldable", "Foldable", DELIMITER_RULE},
    {"InComment", "Match only inside block comments", DELIMITER_RULE},
    {"bold", "Bold", ANY_RULE},
    {"italic", "Italic", ANY_RULE},
    {"underline", "Underline", ANY_RULE},
};

static const char *const rule_fields[] = {"Name", "Tokens", "Start", "End", "Escape", "Middle"};
static const char *const rule_labels[] = {"_Name", "_Keywords", "_Start", "_End", "Es_cape", "_Middle fold marker"};

typedef struct {
    GtkEntry *entries[G_N_ELEMENTS(rule_fields)];
    GtkToggleButton *options[G_N_ELEMENTS(rule_options)];
    GtkToggleButton *use_colour[2];
    GtkColorChooser *colour[2];
    char *section;
} RuleForm;

typedef struct {
    RuleKind kind;
    GtkWidget *rows;
    GKeyFile *profile;
} RulesPage;

/* Release the rule form's owned strings and data. */
static void rule_form_free(gpointer data)
{
    RuleForm *rule = data;
    g_free(rule->section);
    g_free(rule);
}

/* Remove the selected rule's form from the editor. */
static void remove_rule(GtkButton *button, gpointer frame)
{
    (void)button;
    gtk_widget_destroy(frame);
}

/*
 * Build controls for one keyword or delimiter rule, restoring saved values
 * when available.
 */
static void rule_form_add(RulesPage *page, const char *section)
{
    RuleForm *rule = g_new0(RuleForm, 1);
    g_autofree char *uuid = section ? NULL : g_uuid_string_random();
    rule->section = section ? g_strdup(section) : g_strconcat(rule_prefix(page->kind), uuid, NULL);
    GtkWidget *frame = gtk_frame_new(page->kind == KEYWORD_RULE ? "Keyword group" : "Delimiter");
    g_object_set_data_full(G_OBJECT(frame), "rule-form", rule, rule_form_free);
    gtk_box_pack_start(GTK_BOX(page->rows), frame, FALSE, FALSE, 0);
    GtkGrid *grid = GTK_GRID(gtk_grid_new());
    gtk_grid_set_row_spacing(grid, 6);
    gtk_grid_set_column_spacing(grid, 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 10);
    gtk_container_add(GTK_CONTAINER(frame), GTK_WIDGET(grid));

    int row = 0;
    for (guint i = 0; i < G_N_ELEMENTS(rule_fields); ++i) {
        if (i && ((page->kind == KEYWORD_RULE) != (i == 1)))
            continue;
        rule->entries[i] = GTK_ENTRY(gtk_entry_new());
        g_autofree char *value = section_value(page->profile, rule->section, rule_fields[i]);
        gtk_entry_set_text(rule->entries[i], value);
        gtk_widget_set_hexpand(GTK_WIDGET(rule->entries[i]), TRUE);
        if (i == 1)
            gtk_entry_set_placeholder_text(rule->entries[i], "Separate keywords with spaces");
        dialog_row(grid, row++, rule_labels[i], GTK_WIDGET(rule->entries[i]));
    }

    for (guint i = 0; i < G_N_ELEMENTS(rule_options); ++i) {
        if (rule_options[i].kind != ANY_RULE && rule_options[i].kind != page->kind)
            continue;
        GtkWidget *check = gtk_check_button_new_with_label(rule_options[i].label);
        rule->options[i] = GTK_TOGGLE_BUTTON(check);
        gtk_toggle_button_set_active(rule->options[i],
            g_key_file_get_boolean(page->profile, rule->section, rule_options[i].key, NULL));
        gtk_grid_attach(grid, check, 0, row++, 2, 1);
    }

    const char *const colours[] = {"Foreground", "Background"};
    for (guint i = 0; i < G_N_ELEMENTS(colours); ++i) {
        GdkRGBA rgba;
        g_autofree char *value = section_value(page->profile, rule->section, colours[i]);
        gboolean is_set = gdk_rgba_parse(&rgba, value);
        if (!is_set)
            gdk_rgba_parse(&rgba, i ? "#364459" : "#738bc9");
        GtkWidget *check = gtk_check_button_new_with_label(colours[i]);
        GtkWidget *button = gtk_color_button_new_with_rgba(&rgba);
        rule->use_colour[i] = GTK_TOGGLE_BUTTON(check);
        rule->colour[i] = GTK_COLOR_CHOOSER(button);
        gtk_toggle_button_set_active(rule->use_colour[i], is_set);
        g_object_bind_property(check, "active", button, "sensitive", G_BINDING_SYNC_CREATE);
        gtk_grid_attach(grid, check, 0, row, 1, 1);
        gtk_grid_attach(grid, button, 1, row++, 1, 1);
    }
    GtkWidget *remove = gtk_button_new_with_label("Remove");
    g_signal_connect(remove, "clicked", G_CALLBACK(remove_rule), frame);
    gtk_widget_set_halign(remove, GTK_ALIGN_END);
    gtk_grid_attach(grid, remove, 1, row, 1, 1);
    gtk_widget_show_all(frame);
}

/* Create a new rule form when the user presses the add button. */
static void add_rule(GtkButton *button, gpointer data)
{
    (void)button;
    rule_form_add(data, NULL);
}

/*
 * Build the scrollable notebook page for one rule kind and populate its
 * rules.
 */
static void build_rules_page(GtkNotebook *tabs, RulesPage *page)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    GtkWidget *add = gtk_button_new_with_mnemonic(
        page->kind == KEYWORD_RULE ? "_Add keyword group" : "_Add delimiter");
    gtk_widget_set_halign(add, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), add, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Rule formatting uses custom colours with Follow appearance."),
                       FALSE, FALSE, 0);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);
    page->rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_add(GTK_CONTAINER(scroll), page->rows);
    gtk_notebook_append_page(tabs, box,
        gtk_label_new(page->kind == KEYWORD_RULE ? "Keyword groups" : "Delimiters"));
    g_signal_connect(add, "clicked", G_CALLBACK(add_rule), page);

    g_auto(GStrv) sections = g_key_file_get_groups(page->profile, NULL);
    for (guint i = 0; sections[i]; ++i) {
        if (rule_id(sections[i], page->kind))
            rule_form_add(page, sections[i]);
    }
}

/* Check that a field contains only characters permitted in XML. */
static gboolean valid_xml_text(const char *value)
{
    for (const char *p = value; *p; p = g_utf8_next_char(p)) {
        gunichar ch = g_utf8_get_char(p);
        if ((ch < 0x20 && ch != '\t') || ch == 0xfffe || ch == 0xffff)
            return FALSE;
    }
    return TRUE;
}

/* Validate rule controls and write their values back to the native profile. */
static gboolean save_rules(GtkWindow *dialog, GKeyFile *profile, RulesPage *page)
{
    g_auto(GStrv) sections = g_key_file_get_groups(profile, NULL);
    for (guint i = 0; sections[i]; ++i) {
        if (rule_id(sections[i], page->kind))
            g_key_file_remove_group(profile, sections[i], NULL);
    }

    g_autoptr(GList) frames = gtk_container_get_children(GTK_CONTAINER(page->rows));
    for (GList *item = frames; item; item = item->next) {
        RuleForm *rule = g_object_get_data(G_OBJECT(item->data), "rule-form");
        for (guint i = 0; i < G_N_ELEMENTS(rule_fields); ++i) {
            if (!rule->entries[i])
                continue;
            g_autofree char *text = g_strdup(gtk_entry_get_text(rule->entries[i]));
            if (i < 2)
                g_strstrip(text);
            if (!valid_xml_text(text) || (i < 4 && !*text)) {
                gtk_widget_grab_focus(GTK_WIDGET(rule->entries[i]));
                profile_error(dialog, "Incomplete highlighting rule",
                    "Enter a name and keyword list or both delimiters. Remove any control characters.");
                return FALSE;
            }
            g_key_file_set_string(profile, rule->section, rule_fields[i], text);
        }

        for (guint i = 0; i < G_N_ELEMENTS(rule_options); ++i) {
            if (rule->options[i])
                g_key_file_set_boolean(profile, rule->section, rule_options[i].key,
                                       gtk_toggle_button_get_active(rule->options[i]));
        }
        const char *const colours[] = {"Foreground", "Background"};
        for (guint i = 0; i < G_N_ELEMENTS(colours); ++i) {
            if (gtk_toggle_button_get_active(rule->use_colour[i])) {
                GdkRGBA rgba;
                gtk_color_chooser_get_rgba(rule->colour[i], &rgba);
                g_autofree char *value = gdk_rgba_to_string(&rgba);
                g_key_file_set_string(profile, rule->section, colours[i], value);
            }
        }
    }
    return TRUE;
}

/* Collect and validate the General tab fields before the profile is saved. */
static gboolean read_form(GtkWindow *dialog, GKeyFile *profile, GtkEntry **entries)
{
    for (guint i = 0; i < G_N_ELEMENTS(fields); ++i) {
        const char *key = fields[i].key;
        g_autofree char *value = g_strdup(gtk_entry_get_text(entries[i]));
        if (g_str_equal(key, "Name") || g_str_equal(key, "Globs"))
            g_strstrip(value);
        if (g_str_equal(key, "TabWidth") && *value) {
            char *end;
            guint64 width = g_ascii_strtoull(value, &end, 10);
            if (*end || width < 1 || width > 32) {
                profile_error(dialog, "Invalid tab width", "Enter a whole number from 1 to 32.");
                gtk_widget_grab_focus(GTK_WIDGET(entries[i]));
                return FALSE;
            }
        }
        if (g_str_equal(key, "IndentStyle") && *value &&
            !g_str_equal(value, "tabs") && !g_str_equal(value, "spaces")) {
            profile_error(dialog, "Invalid indentation style", "Enter tabs or spaces.");
            gtk_widget_grab_focus(GTK_WIDGET(entries[i]));
            return FALSE;
        }
        if (!valid_xml_text(value)) {
            profile_error(dialog, "Invalid profile text", "Remove control characters from the profile fields.");
            gtk_widget_grab_focus(GTK_WIDGET(entries[i]));
            return FALSE;
        }
        g_key_file_set_string(profile, group, key, value);
    }

    g_autofree char *name = profile_value(profile, "Name");
    if (!*name) {
        profile_error(dialog, "Enter a profile name", "This name appears in the Language profile selector.");
        gtk_widget_grab_focus(GTK_WIDGET(entries[0]));
        return FALSE;
    }

    g_autofree char *block_start = profile_value(profile, "BlockStart");
    g_autofree char *block_end = profile_value(profile, "BlockEnd");
    g_autofree char *section_start = profile_value(profile, "SectionStart");
    g_autofree char *section_end = profile_value(profile, "SectionEnd");
    if ((!*block_start != !*block_end) || (!*section_start != !*section_end)) {
        profile_error(dialog, "Incomplete delimiters",
                      "For a block comment or code section, enter both delimiters or leave both blank.");
        return FALSE;
    }
    g_autoptr(GError) error = NULL;
    if (!valid_number_pattern(profile, &error)) {
        profile_error(dialog, "Invalid number pattern", error->message);
        return FALSE;
    }
    return TRUE;
}

/* Run the profile editor and return whether a profile was successfully saved. */
gboolean profile_edit(GtkWindow *parent, const char *config_dir)
{
    g_autofree char *directory = profile_directory(config_dir);
    if (g_mkdir_with_parents(directory, 0700) < 0) {
        profile_error(parent, "Could not create profiles folder", g_strerror(errno));
        return FALSE;
    }
    gboolean loaded = FALSE;
    g_autofree char *selected = choose_profile(parent, directory, &loaded);
    if (!selected)
        return FALSE;

    gboolean is_new = !*selected;
    gboolean save_copy = is_new || loaded;
    g_autofree char *uuid = save_copy ? g_uuid_string_random() : NULL;
    g_autofree char *filename = save_copy ? g_strconcat(uuid, ".ini", NULL) : NULL;
    g_autofree char *path = save_copy ? g_build_filename(directory, filename, NULL) : g_strdup(selected);
    g_autoptr(GKeyFile) profile = g_key_file_new();
    g_autoptr(GError) error = NULL;
    g_autofree char *lower_path = loaded ? g_ascii_strdown(selected, -1) : NULL;
    gboolean imported = lower_path && g_str_has_suffix(lower_path, ".xml");
    g_autofree char *warnings = NULL;
    if (!is_new && !(imported ? udl_import(profile, selected, &warnings, &error) :
                               load_profile(profile, selected, &error))) {
        profile_error(parent, "Could not open profile", error->message);
        return FALSE;
    }

    if (!profile_structure_valid(profile, &error)) {
        profile_error(parent, "Profile exceeds safety limits", error->message);
        return FALSE;
    }

    GtkWidget *dialog = gtk_dialog_new_with_buttons(is_new ? "Create Language Profile" : "Edit Language Profile",
        parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL,
        loaded ? "_Save Copy" : "_Save", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(dialog);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 610, 590);
    if (warnings) {
        GtkWidget *notice = gtk_label_new(warnings);
        gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(notice), 72);
        gtk_label_set_xalign(GTK_LABEL(notice), 0);
        gtk_widget_set_margin_start(notice, 12);
        gtk_widget_set_margin_end(notice, 12);
        gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), notice, FALSE, FALSE, 8);
    }
    GtkNotebook *tabs = GTK_NOTEBOOK(gtk_notebook_new());
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), GTK_WIDGET(tabs), TRUE, TRUE, 0);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_notebook_append_page(tabs, scroll, gtk_label_new("General"));
    RulesPage groups_page = {.kind = KEYWORD_RULE, .profile = profile};
    RulesPage delimiters_page = {.kind = DELIMITER_RULE, .profile = profile};
    build_rules_page(tabs, &groups_page);
    build_rules_page(tabs, &delimiters_page);
    GtkGrid *grid = GTK_GRID(gtk_grid_new());
    gtk_grid_set_row_spacing(grid, 8);
    gtk_grid_set_column_spacing(grid, 16);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
    gtk_container_add(GTK_CONTAINER(scroll), GTK_WIDGET(grid));

    GtkEntry *entries[G_N_ELEMENTS(fields)];
    for (guint i = 0; i < G_N_ELEMENTS(fields); ++i) {
        entries[i] = GTK_ENTRY(gtk_entry_new());
        g_autofree char *value = profile_value(profile, fields[i].key);
        gtk_entry_set_text(entries[i], is_new ? fields[i].initial : value);
        gtk_entry_set_placeholder_text(entries[i], fields[i].placeholder);
        gtk_entry_set_activates_default(entries[i], TRUE);
        gtk_widget_set_hexpand(GTK_WIDGET(entries[i]), TRUE);
        dialog_row(grid, i, fields[i].label, GTK_WIDGET(entries[i]));
    }
    gtk_widget_set_tooltip_text(GTK_WIDGET(entries[1]), "Separate file patterns with semicolons. Leave blank for manual selection.");
    gtk_widget_set_tooltip_text(GTK_WIDGET(entries[2]), "Separate keywords with spaces. Add more sets on the Keyword groups tab.");
    gtk_widget_set_tooltip_text(GTK_WIDGET(entries[8]), "Text from this marker through the end marker is highlighted as one section.");

    int row = G_N_ELEMENTS(fields);
    GtkWidget *ignore_case = gtk_check_button_new_with_label("Ignore case");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ignore_case),
        g_key_file_get_boolean(profile, group, "IgnoreCase", NULL));
    gtk_grid_attach(grid, ignore_case, 0, row++, 2, 1);
    GtkWidget *numbers = gtk_check_button_new_with_mnemonic("Highlight _numbers");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(numbers), is_new ||
        g_key_file_get_boolean(profile, group, "Numbers", NULL));
    gtk_grid_attach(grid, numbers, 0, row++, 2, 1);
    GtkWidget *custom = gtk_check_button_new_with_mnemonic("Use custom colours with _Follow appearance");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(custom),
        g_key_file_get_boolean(profile, group, "CustomColours", NULL));
    gtk_grid_attach(grid, custom, 0, row++, 2, 1);

    GtkColorChooser *colours[G_N_ELEMENTS(styles)];
    for (guint i = 0; i < G_N_ELEMENTS(styles); ++i) {
        g_autofree char *value = g_key_file_get_string(profile, "Colours", styles[i].id, NULL);
        GdkRGBA rgba;
        if (!value || !gdk_rgba_parse(&rgba, value))
            gdk_rgba_parse(&rgba, styles[i].colour);
        GtkWidget *button = gtk_color_button_new_with_rgba(&rgba);
        colours[i] = GTK_COLOR_CHOOSER(button);
        g_object_bind_property(custom, "active", button, "sensitive", G_BINDING_SYNC_CREATE);
        dialog_row(grid, row++, styles[i].label, button);
    }

    gboolean saved = FALSE;
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(dialog);
    while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        if (!read_form(GTK_WINDOW(dialog), profile, entries)) {
            gtk_notebook_set_current_page(tabs, 0);
            continue;
        }
        if (!save_rules(GTK_WINDOW(dialog), profile, &groups_page)) {
            gtk_notebook_set_current_page(tabs, 1);
            continue;
        }
        if (!save_rules(GTK_WINDOW(dialog), profile, &delimiters_page)) {
            gtk_notebook_set_current_page(tabs, 2);
            continue;
        }
        g_key_file_set_boolean(profile, group, "IgnoreCase", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(ignore_case)));
        g_key_file_set_boolean(profile, group, "Numbers", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(numbers)));
        g_key_file_set_boolean(profile, group, "CustomColours", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(custom)));
        for (guint i = 0; i < G_N_ELEMENTS(styles); ++i) {
            GdkRGBA rgba;
            gtk_color_chooser_get_rgba(colours[i], &rgba);
            g_autofree char *value = gdk_rgba_to_string(&rgba);
            g_key_file_set_string(profile, "Colours", styles[i].id, value);
        }
        g_key_file_set_integer(profile, group, "FormatVersion", profile_format_version);
        gsize length;
        g_autofree char *serialized = g_key_file_to_data(profile, &length, NULL);
        if (!profile_limits_valid(profile, &error)) {
            profile_error(GTK_WINDOW(dialog), "Profile exceeds safety limits", error->message);
            g_clear_error(&error);
            continue;
        }
        if (length > NATIVE_PROFILE_LIMIT)
            g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                                "The native profile exceeds 1 MiB.");
        else {
            g_autofree char *basename = g_path_get_basename(path);
            g_autofree char *profile_id = valid_profile_filename(basename) ?
                g_strndup(basename, strlen(basename) - 4) : g_strdup("00000000-0000-0000-0000-000000000000");
            g_autofree char *validation_id = g_strconcat(PROFILE_PREFIX, profile_id, NULL);
            g_autoptr(GString) lang = language_xml(profile, validation_id);
            gsize total = lang->len;
            if (g_key_file_get_boolean(profile, group, "CustomColours", NULL)) {
                g_autoptr(GString) dark = scheme_xml(profile, validation_id, TRUE);
                g_autoptr(GString) light = scheme_xml(profile, validation_id, FALSE);
                total += dark->len + light->len;
            }
            if (total > PROFILE_XML_LIMIT)
                g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                                    "The generated language and styles exceed 4 MiB.");
            else
                saved = g_file_set_contents(path, serialized, length, &error);
        }
        if (saved)
            break;
        profile_error(GTK_WINDOW(dialog), "Could not save profile", error->message);
        g_clear_error(&error);
    }
    gtk_widget_destroy(dialog);
    return saved;
}
