/*
 * Read Notepad++ UDL 2.x exports and populate TarboEdit's native profile
 * format. Unsupported settings are reported before the converted copy is saved.
 */
#include "udl-import.h"

#include <string.h>

#define UDL_LIMIT (1024u * 1024u)
#define UDL_GROUP "Language"
#define WORD_SPACE " \t\r\n"

typedef struct {
    char *foreground, *background;
    unsigned font;
} UdlStyle;

typedef struct {
    char *name, *extensions, *keyword_list;
    gboolean ignore_case;
    gboolean fold_comments;
    gboolean comment_fold_added;
    gboolean review_options;
    gboolean review_styles;
    gboolean complex_lists;
    gboolean prefix[8];
    GHashTable *lists;
    GHashTable *styles;
    GString *value;
} Udl;

/* Return an XML attribute value, or an empty string when it is absent. */
static const char *attribute(const char **names, const char **values, const char *key)
{
    for (guint i = 0; names[i]; ++i) {
        if (g_str_equal(names[i], key))
            return values[i];
    }
    return "";
}

/* Release an imported style and its optional colours. */
static void free_style(gpointer data)
{
    UdlStyle *style = data;
    g_free(style->foreground);
    g_free(style->background);
    g_free(style);
}

/* Accept RGB hex colours used by the UDL style format. */
static char *colour(const char *value)
{
    return strlen(value) == 6 && strspn(value, "0123456789abcdefABCDEF") == 6 ?
        g_strconcat("#", value, NULL) : NULL;
}

/* Collect each language's settings, keyword lists, and styles from XML. */
static void start_element(GMarkupParseContext *context, const char *element,
                          const char **names, const char **values, gpointer data, GError **error)
{
    Udl *udl = data;
    const GSList *stack = g_markup_parse_context_get_element_stack(context);
    const char *parent = stack->next ? stack->next->data : "";
    if (g_str_equal(element, "UserLang") && g_str_equal(parent, "NotepadPlus")) {
        if (udl->name) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                                "Export a single language from Notepad++ before importing.");
            return;
        }
        if (!g_str_has_prefix(attribute(names, values, "udlVersion"), "2.")) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                                "Export this profile in Notepad++ UDL 2.x format.");
            return;
        }
        udl->name = g_strdup(attribute(names, values, "name"));
        udl->extensions = g_strdup(attribute(names, values, "ext"));
        return;
    }
    const GSList *language = stack->next ? stack->next->next : NULL;
    if (!udl->name || !language || !language->next || language->next->next ||
        !g_str_equal(language->data, "UserLang") || !g_str_equal(language->next->data, "NotepadPlus"))
        return;
    if (g_str_equal(element, "Global") && g_str_equal(parent, "Settings")) {
        udl->ignore_case = g_str_equal(attribute(names, values, "caseIgnored"), "yes");
        udl->fold_comments = g_str_equal(attribute(names, values, "allowFoldOfComments"), "yes");
        udl->review_options = g_str_equal(attribute(names, values, "foldCompact"), "yes") ||
            g_ascii_strtoull(attribute(names, values, "forcePureLC"), NULL, 10) != 0 ||
            g_ascii_strtoull(attribute(names, values, "decimalSeparator"), NULL, 10) != 0;
    } else if (g_str_equal(element, "Prefix") && g_str_equal(parent, "Settings")) {
        for (guint i = 0; i < G_N_ELEMENTS(udl->prefix); ++i) {
            g_autofree char *key = g_strdup_printf("Keywords%u", i + 1);
            udl->prefix[i] = g_str_equal(attribute(names, values, key), "yes");
        }
    } else if (g_str_equal(element, "Keywords") && g_str_equal(parent, "KeywordLists")) {
        g_free(udl->keyword_list);
        udl->keyword_list = g_strdup(attribute(names, values, "name"));
        g_string_truncate(udl->value, 0);
    } else if (g_str_equal(element, "WordsStyle") && g_str_equal(parent, "Styles")) {
        UdlStyle *style = g_new0(UdlStyle, 1);
        const char *enabled = attribute(names, values, "colorStyle");
        unsigned mask = *enabled ? g_ascii_strtoull(enabled, NULL, 10) : 3;
        if (mask & 1)
            style->foreground = colour(attribute(names, values, "fgColor"));
        if (mask & 2)
            style->background = colour(attribute(names, values, "bgColor"));
        style->font = g_ascii_strtoull(attribute(names, values, "fontStyle"), NULL, 10);
        udl->review_styles |= *attribute(names, values, "fontName") != 0 ||
            g_ascii_strtoull(attribute(names, values, "fontSize"), NULL, 10) != 0 ||
            g_ascii_strtoull(attribute(names, values, "nesting"), NULL, 10) != 0;
        g_hash_table_replace(udl->styles, g_strdup(attribute(names, values, "name")), style);
    }
}

/* Accumulate keyword text after the XML parser has expanded entities. */
static void characters(GMarkupParseContext *context, const char *text, gsize length,
                       gpointer data, GError **error)
{
    (void)error;
    Udl *udl = data;
    if (udl->keyword_list && g_str_equal(g_markup_parse_context_get_element(context), "Keywords"))
        g_string_append_len(udl->value, text, length);
}

/* Store the completed list by its UDL name. */
static void end_element(GMarkupParseContext *context, const char *element,
                        gpointer data, GError **error)
{
    (void)context;
    (void)error;
    Udl *udl = data;
    if (udl->keyword_list && g_str_equal(element, "Keywords"))
        g_hash_table_replace(udl->lists, g_steal_pointer(&udl->keyword_list),
                             g_strdup(g_strstrip(udl->value->str)));
}

/* Return the list contents, using an empty list for omitted values. */
static const char *list(Udl *udl, const char *name)
{
    const char *value = g_hash_table_lookup(udl->lists, name);
    return value ? value : "";
}

/* Copy style properties supported by a native keyword or delimiter rule. */
static void apply_rule_style(GKeyFile *profile, const char *section, UdlStyle *style)
{
    if (!style)
        return;
    if (style->foreground)
        g_key_file_set_string(profile, section, "Foreground", style->foreground);
    if (style->background)
        g_key_file_set_string(profile, section, "Background", style->background);
    g_key_file_set_boolean(profile, section, "bold", (style->font & 1) != 0);
    g_key_file_set_boolean(profile, section, "italic", (style->font & 2) != 0);
    g_key_file_set_boolean(profile, section, "underline", (style->font & 4) != 0);
}

/* Read one literal per numbered UDL slot and flag grouped or repeated values. */
static void read_slots(Udl *udl, const char *value, char **slots, guint count)
{
    g_auto(GStrv) words = g_strsplit_set(value, WORD_SPACE, -1);
    gboolean grouped = FALSE;
    for (guint i = 0; words[i]; ++i) {
        const char *word = words[i];
        if (grouped) {
            grouped = strstr(word, "))") == NULL;
            continue;
        }
        if (!*word)
            continue;
        if (!g_ascii_isdigit(word[0]) || !g_ascii_isdigit(word[1])) {
            udl->complex_lists = TRUE;
            continue;
        }
        guint slot = (word[0] - '0') * 10 + word[1] - '0';
        if (g_str_has_prefix(word + 2, "((")) {
            udl->complex_lists = TRUE;
            grouped = strstr(word + 4, "))") == NULL;
            continue;
        }
        if (slot >= count || slots[slot] || g_str_equal(word + 2, "EOL")) {
            udl->complex_lists = TRUE;
            continue;
        }
        if (word[2])
            slots[slot] = g_strdup(word + 2);
    }
}

/* Keep literal operators and plain keyword groups for the native token engine. */
static void import_keywords(Udl *udl, GKeyFile *profile)
{
    for (guint i = 0; i < G_N_ELEMENTS(udl->prefix); ++i) {
        g_autofree char *key = g_strdup_printf("Keywords%u", i + 1);
        const char *tokens = list(udl, key);
        if (!*tokens)
            continue;
        if (strchr(tokens, '"') || strchr(tokens, '\'')) {
            udl->complex_lists = TRUE;
            continue;
        }
        g_autofree char *uuid = g_uuid_string_random();
        g_autofree char *section = g_strconcat("Keyword ", uuid, NULL);
        g_autofree char *style_name = g_ascii_strup(key, -1);
        g_key_file_set_string(profile, section, "Name", key);
        g_key_file_set_string(profile, section, "Tokens", tokens);
        g_key_file_set_boolean(profile, section, "Prefix", udl->prefix[i]);
        apply_rule_style(profile, section, g_hash_table_lookup(udl->styles, style_name));
    }
    g_key_file_set_string(profile, UDL_GROUP, "Operators", list(udl, "Operators1"));
    g_key_file_set_string(profile, UDL_GROUP, "SpacedOperators", list(udl, "Operators2"));
}

/* Add one delimiter or fold rule with literal markers. */
static void add_range(Udl *udl, GKeyFile *profile, const char *name, const char *start,
                      const char *middle, const char *end, const char *escape,
                      gboolean foldable, gboolean whole_words, gboolean in_comment)
{
    g_autofree char *uuid = g_uuid_string_random();
    g_autofree char *section = g_strconcat("Delimiter ", uuid, NULL);
    g_key_file_set_string(profile, section, "Name", name);
    g_key_file_set_string(profile, section, "Start", start);
    g_key_file_set_string(profile, section, "End", end);
    g_key_file_set_string(profile, section, "Middle", middle ? middle : "");
    g_key_file_set_string(profile, section, "Escape", escape ? escape : "");
    if (foldable) {
        const char *options[] = {"Foldable", "MarkersOnly", "Tokens", "Delimiters", "Comments", "Strings"};
        for (guint i = 0; i < G_N_ELEMENTS(options); ++i)
            g_key_file_set_boolean(profile, section, options[i], TRUE);
    }
    g_key_file_set_boolean(profile, section, "WholeWords", whole_words);
    g_key_file_set_boolean(profile, section, "InComment", in_comment);
    apply_rule_style(profile, section, g_hash_table_lookup(udl->styles, name));
}

/* Translate comment markers, delimiter triples and simple code folding groups. */
static void import_ranges(Udl *udl, GKeyFile *profile)
{
    char *comments[5] = {0};
    char *delimiters[24] = {0};
    read_slots(udl, list(udl, "Comments"), comments, G_N_ELEMENTS(comments));
    read_slots(udl, list(udl, "Delimiters"), delimiters, G_N_ELEMENTS(delimiters));
    udl->complex_lists |= comments[1] != NULL || comments[2] != NULL ||
        (comments[3] != NULL) != (comments[4] != NULL);
    if (comments[0])
        g_key_file_set_string(profile, UDL_GROUP, "LineComment", comments[0]);
    if (comments[3] && comments[4]) {
        g_key_file_set_string(profile, UDL_GROUP, "BlockStart", comments[3]);
        g_key_file_set_string(profile, UDL_GROUP, "BlockEnd", comments[4]);
    }
    for (guint i = 0; i < G_N_ELEMENTS(comments); ++i)
        g_free(comments[i]);
    for (guint i = 0; i < G_N_ELEMENTS(delimiters); i += 3) {
        if (delimiters[i] && delimiters[i + 2]) {
            g_autofree char *name = g_strdup_printf("DELIMITERS%u", i / 3 + 1);
            add_range(udl, profile, name, delimiters[i], NULL, delimiters[i + 2],
                      delimiters[i + 1], FALSE, FALSE, FALSE);
        } else if (delimiters[i] || delimiters[i + 1] || delimiters[i + 2]) {
            udl->complex_lists = TRUE;
        }
    }
    for (guint i = 0; i < G_N_ELEMENTS(delimiters); ++i)
        g_free(delimiters[i]);

    const char *groups[] = {"Folders in code1, ", "Folders in code2, ", "Folders in comment, "};
    const char *labels[] = {"FOLDER IN CODE1", "FOLDER IN CODE2", "FOLDER IN COMMENT"};
    for (guint i = 0; i < G_N_ELEMENTS(groups); ++i) {
        gboolean in_comment = i == 2;
        g_autofree char *open = g_strconcat(groups[i], "open", NULL);
        g_autofree char *mid = g_strconcat(groups[i], "middle", NULL);
        g_autofree char *close = g_strconcat(groups[i], "close", NULL);
        const char *start = list(udl, open), *middle = list(udl, mid), *end = list(udl, close);
        if (!*start && !*middle && !*end)
            continue;
        if (!*start || !*end || strpbrk(start, WORD_SPACE) ||
            strpbrk(middle, WORD_SPACE) || strpbrk(end, WORD_SPACE)) {
            udl->complex_lists = TRUE;
            continue;
        }
        if (in_comment && !g_key_file_has_key(profile, UDL_GROUP, "BlockStart", NULL))
            continue;
        add_range(udl, profile, labels[i], start, middle, end, NULL, TRUE, i != 0, in_comment);
        udl->comment_fold_added |= in_comment;
    }
}

/* Convert whitespace-separated file suffixes to native filename globs. */
static void import_extensions(GKeyFile *profile, const char *extensions)
{
    g_autoptr(GString) globs = g_string_new(NULL);
    g_auto(GStrv) entries = g_strsplit_set(extensions, WORD_SPACE, -1);
    for (guint i = 0; entries[i]; ++i) {
        const char *ext = entries[i];
        if (!*ext)
            continue;
        if (globs->len)
            g_string_append_c(globs, ';');
        if (!strpbrk(ext, "*?"))
            g_string_append(globs, *ext == '.' ? "*" : "*.");
        g_string_append(globs, ext);
    }
    g_key_file_set_string(profile, UDL_GROUP, "Globs", globs->str);
}

/* Import one bounded XML export and collect the settings requiring review. */
gboolean udl_import(GKeyFile *profile, const char *path, char **warnings, GError **error)
{
    const GMarkupParser parser = {start_element, end_element, characters, NULL, NULL};
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GFileInfo) info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_TYPE,
                                              G_FILE_QUERY_INFO_NONE, NULL, error);
    if (!info)
        return FALSE;
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Select a regular XML file.");
        return FALSE;
    }
    g_autoptr(GFileInputStream) stream = g_file_read(file, NULL, error);
    if (!stream)
        return FALSE;
    g_autofree char *xml = g_malloc(UDL_LIMIT + 1);
    gsize length;
    if (!g_input_stream_read_all(G_INPUT_STREAM(stream), xml, UDL_LIMIT + 1, &length, NULL, error))
        return FALSE;
    if (length > UDL_LIMIT) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The UDL export exceeds 1 MiB.");
        return FALSE;
    }

    g_autoptr(GString) value = g_string_new(NULL);
    g_autoptr(GHashTable) lists = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    g_autoptr(GHashTable) styles = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_style);
    Udl udl = {.lists = lists, .styles = styles, .value = value};
    g_autoptr(GMarkupParseContext) context = g_markup_parse_context_new(&parser,
        G_MARKUP_TREAT_CDATA_AS_TEXT, &udl, NULL);
    gsize bom = length >= 3 && memcmp(xml, "\xef\xbb\xbf", 3) == 0 ? 3 : 0;
    gboolean parsed = g_markup_parse_context_parse(context, xml + bom, length - bom, error) &&
                      g_markup_parse_context_end_parse(context, error);
    g_autofree char *name = udl.name;
    g_autofree char *extensions = udl.extensions;
    g_autofree char *unfinished = udl.keyword_list;
    if (!parsed)
        return FALSE;
    if (!name || !*g_strstrip(name)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "No named UDL language was found.");
        return FALSE;
    }

    g_key_file_set_string(profile, UDL_GROUP, "Name", name);
    import_extensions(profile, extensions);
    g_key_file_set_boolean(profile, UDL_GROUP, "IgnoreCase", udl.ignore_case);
    g_key_file_set_boolean(profile, UDL_GROUP, "CustomColours", TRUE);
    g_key_file_set_boolean(profile, UDL_GROUP, "Numbers", TRUE);
    import_keywords(&udl, profile);
    import_ranges(&udl, profile);
    const char *base[][2] = {{"COMMENT", "comment"}, {"LINE COMMENTS", "comment"},
        {"NUMBERS", "number"}, {"OPERATORS", "operator"}, {"OPERATORS", "spaced-operator"}};
    for (guint i = 0; i < G_N_ELEMENTS(base); ++i) {
        UdlStyle *style = g_hash_table_lookup(styles, base[i][0]);
        if (style && style->foreground)
            g_key_file_set_string(profile, "Colours", base[i][1], style->foreground);
    }

    GString *notes = g_string_new("Review the converted profile before saving. UDL default text styling "
                                 "uses the TarboEdit theme, and line and block comments share a style.");
    if (udl.review_options)
        g_string_append(notes, "\n• Compact folding, line-comment placement or decimal separator options need review.");
    if (udl.review_styles)
        g_string_append(notes, "\n• Custom fonts, sizes and per-token nesting masks were skipped where present.");
    if (udl.complex_lists)
        g_string_append(notes, "\n• Check grouped markers, multiword keywords, comment continuations/end markers and incomplete ranges.");
    if (udl.comment_fold_added)
        g_string_append(notes, "\n• Imported comment markers fold inside block comments only.");
    else if (udl.fold_comments || *list(&udl, "Folders in comment, open"))
        g_string_append(notes, "\n• Comment folding needs a block comment and simple start/end markers.");
    if (*list(&udl, "Numbers, prefix1") || *list(&udl, "Numbers, prefix2") ||
        *list(&udl, "Numbers, extras1") || *list(&udl, "Numbers, extras2") ||
        *list(&udl, "Numbers, suffix1") || *list(&udl, "Numbers, suffix2") || *list(&udl, "Numbers, range"))
        g_string_append(notes, "\n• Custom number syntax needs a native number regular expression.");
    *warnings = g_string_free(notes, FALSE);
    return TRUE;
}
