/* Keep dictionary loading and word checking independent of GTK. */
#include "spell-dictionary.h"
#include "dictionary-lock.h"
#include "bounded-file.h"
#include <glib/gstdio.h>
#include <string.h>
#ifdef TARBOEDIT_HAVE_HUNSPELL
#include <hunspell/hunspell.h>
#endif

enum { MAX_DIC_BYTES = 8 * 1024 * 1024, MAX_AFF_BYTES = 2 * 1024 * 1024,
       MAX_OVERLAY_BYTES = 256 * 1024, MAX_SUGGESTIONS = 8 };

struct SpellDictionary {
#ifdef TARBOEDIT_HAVE_HUNSPELL
    Hunhandle *handle;
#endif
    GHashTable *accepted, *rejected, *replacements;
};

static const char *const ids[] = {"en_GB", "en_US", "en_CA", "en_AU"};
static const char *const labels[] = {"English (UK)", "English (US)", "English (Canadian)", "English (Australian)"};

const char *spell_pack_id(guint index) { return index < G_N_ELEMENTS(ids) ? ids[index] : NULL; }
const char *spell_pack_label(guint index) { return index < G_N_ELEMENTS(labels) ? labels[index] : NULL; }

gboolean spell_dictionary_supported(void)
{
#ifdef TARBOEDIT_HAVE_HUNSPELL
    return TRUE;
#else
    return FALSE;
#endif
}

/* Allow common language, region and script identifiers, never paths.
 * Reject Windows device names even on Unix so exports remain portable. */
static gboolean lower(char c) { return c >= 'a' && c <= 'z'; }
static gboolean upper(char c) { return c >= 'A' && c <= 'Z'; }

gboolean spell_pack_known(const char *id)
{
    if (!id || strlen(id) > 11)
        return FALSE;
    const char *p = id;
    while (lower(*p)) ++p;
    if (p - id < 2 || p - id > 3)
        return FALSE;
    if (!*p)
        return !g_str_equal(id, "con") && !g_str_equal(id, "prn") &&
               !g_str_equal(id, "aux") && !g_str_equal(id, "nul");
    if (*p++ != '_')
        return FALSE;
    if (strlen(p) >= 4 && upper(p[0]) && lower(p[1]) && lower(p[2]) && lower(p[3])) {
        p += 4;
        if (!*p) return TRUE;
        if (*p++ != '_') return FALSE;
    }
    return strlen(p) == 2 && upper(p[0]) && upper(p[1]);
}

char *spell_pack_display_name(const char *id)
{
    if (!spell_pack_known(id))
        return g_strdup("");
    for (guint i = 0; i < G_N_ELEMENTS(ids); ++i)
        if (g_str_equal(id, ids[i]))
            return g_strdup(labels[i]);
    static const struct { const char *code, *name; } names[] = {
        {"af","Afrikaans"}, {"ar","Arabic"}, {"be","Belarusian"}, {"bg","Bulgarian"},
        {"br","Breton"}, {"ca","Catalan"}, {"cs","Czech"}, {"cy","Welsh"},
        {"da","Danish"}, {"de","German"}, {"el","Greek"}, {"en","English"},
        {"eo","Esperanto"}, {"es","Spanish"}, {"et","Estonian"}, {"eu","Basque"},
        {"fa","Persian"}, {"fi","Finnish"}, {"fo","Faroese"}, {"fr","French"},
        {"ga","Irish"}, {"gd","Scottish Gaelic"}, {"gl","Galician"}, {"he","Hebrew"},
        {"hi","Hindi"}, {"hr","Croatian"}, {"hu","Hungarian"}, {"id","Indonesian"},
        {"is","Icelandic"}, {"it","Italian"}, {"kk","Kazakh"}, {"la","Latin"},
        {"lt","Lithuanian"}, {"lv","Latvian"}, {"mk","Macedonian"}, {"ms","Malay"},
        {"nb","Norwegian Bokmål"}, {"nl","Dutch"}, {"nn","Norwegian Nynorsk"},
        {"no","Norwegian"}, {"pl","Polish"}, {"pt","Portuguese"}, {"ro","Romanian"},
        {"ru","Russian"}, {"sk","Slovak"}, {"sl","Slovenian"}, {"sr","Serbian"},
        {"sv","Swedish"}, {"tr","Turkish"}, {"uk","Ukrainian"}, {"vi","Vietnamese"}
    };
    const char *suffix = strchr(id, '_');
    gsize length = suffix ? (gsize)(suffix - id) : strlen(id);
    for (guint i = 0; i < G_N_ELEMENTS(names); ++i)
        if (strlen(names[i].code) == length && strncmp(id, names[i].code, length) == 0)
            return suffix ? g_strdup_printf("%s (%s)", names[i].name, suffix + 1) :
                            g_strdup(names[i].name);
    return g_strdup(id);
}

static gint compare_ids(gconstpointer a, gconstpointer b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void collect_locales(GPtrArray *list, const char *root)
{
    if (!root) return;
    g_autoptr(GDir) dir = g_dir_open(root, 0, NULL);
    if (!dir) return;
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        if (!spell_pack_known(name) || g_ptr_array_find_with_equal_func(list, name, g_str_equal, NULL))
            continue;
        g_autofree char *path = g_build_filename(root, name, NULL);
        if (g_file_test(path, G_FILE_TEST_IS_DIR) && !g_file_test(path, G_FILE_TEST_IS_SYMLINK))
            g_ptr_array_add(list, g_strdup(name));
    }
}

GPtrArray *spell_pack_list(const char *root, const char *changes_root)
{
    GPtrArray *list = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < G_N_ELEMENTS(ids); ++i)
        g_ptr_array_add(list, g_strdup(ids[i]));
    g_autoptr(GPtrArray) extra = g_ptr_array_new_with_free_func(g_free);
    collect_locales(extra, root);
    collect_locales(extra, changes_root);
    g_ptr_array_sort(extra, compare_ids);
    for (guint i = 0; i < extra->len; ++i) {
        const char *id = g_ptr_array_index(extra, i);
        if (!g_ptr_array_find_with_equal_func(list, id, g_str_equal, NULL))
            g_ptr_array_add(list, g_strdup(id));
    }
    return list;
}

const char *spell_pack_shortcut_key(guint key)
{
    static const char *const keys[] = {"ShortcutF2", "ShortcutF3", "ShortcutF4"};
    return key >= 2 && key <= 4 ? keys[key - 2] : NULL;
}

char *spell_pack_shortcut(GKeyFile *prefs, guint key)
{
    if (key == 1) return g_strdup(ids[0]);
    const char *pref = spell_pack_shortcut_key(key);
    if (!pref) return NULL;
    char *id = g_key_file_get_string(prefs, "Spelling", pref, NULL);
    if (spell_pack_known(id) || g_strcmp0(id, "none") == 0)
        return id;
    g_free(id);
    return g_strdup(ids[key - 1]);
}

gboolean spell_pack_paths(const char *root, const char *id, char **aff, char **dic)
{
    if (!spell_pack_known(id))
        return FALSE;
    const char *names[] = {id, g_str_equal(id, "en_GB") ? "en_GB-ise" : NULL, NULL};
    for (guint i = 0; names[i]; ++i) {
        g_autofree char *a = g_strconcat(names[i], ".aff", NULL);
        g_autofree char *d = g_strconcat(names[i], ".dic", NULL);
        g_autofree char *ap = g_build_filename(root, id, a, NULL);
        g_autofree char *dp = g_build_filename(root, id, d, NULL);
        if (g_file_test(ap, G_FILE_TEST_IS_REGULAR) && g_file_test(dp, G_FILE_TEST_IS_REGULAR)) {
            *aff = g_steal_pointer(&ap);
            *dic = g_steal_pointer(&dp);
            return TRUE;
        }
    }
    return FALSE;
}

gboolean spell_pack_present(const char *root, const char *id)
{
    g_autofree char *aff = NULL, *dic = NULL;
    return spell_pack_paths(root, id, &aff, &dic);
}

void spell_dictionary_free(SpellDictionary *dict)
{
    if (!dict)
        return;
#ifdef TARBOEDIT_HAVE_HUNSPELL
    if (dict->handle)
        Hunspell_destroy(dict->handle);
#endif
    g_clear_pointer(&dict->accepted, g_hash_table_unref);
    g_clear_pointer(&dict->rejected, g_hash_table_unref);
    g_clear_pointer(&dict->replacements, g_hash_table_unref);
    g_free(dict);
}

/* English words, including Unicode letters and interior apostrophes, but
 * not digits, identifiers, arbitrary punctuation, or huge tokens. */
gboolean spell_dictionary_word_valid(const char *word)
{
    if (!word || !*word || strlen(word) > SPELL_WORD_BYTES || !g_utf8_validate(word, -1, NULL))
        return FALSE;
    gboolean letter = FALSE;
    for (const char *p = word; *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (g_unichar_isalpha(c)) {
            letter = TRUE;
        } else if (letter && g_unichar_ismark(c)) {
            continue;
        } else if (letter && (c == '\'' || c == 0x2019) &&
                   g_unichar_isalpha(g_utf8_get_char(g_utf8_next_char(p)))) {
            continue;
        } else {
            return FALSE;
        }
    }
    return letter;
}

#ifdef TARBOEDIT_HAVE_HUNSPELL
static char *read_utf8(const char *path, gsize limit, GError **error)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    gsize length = 0;
    char *bytes = bounded_file_read(file, limit, &length, NULL, NULL, error);
    if (bytes && (memchr(bytes, 0, length) || !g_utf8_validate(bytes, length, NULL))) {
        g_free(bytes);
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Not a UTF-8 text file: %s", path);
        return NULL;
    }
    return bytes;
}

static gboolean load_overlay(SpellDictionary *dict, const char *folder,
                              const char *name, GHashTable *table, GError **error)
{
    g_autofree char *path = g_build_filename(folder, name, NULL);
    if (!g_file_test(path, G_FILE_TEST_EXISTS))
        return TRUE;
    g_autofree char *text = read_utf8(path, MAX_OVERLAY_BYTES, error);
    if (!text)
        return FALSE;
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (guint i = 0; lines[i]; ++i) {
        char *word = g_strstrip(lines[i]);
        if (!*word || *word == '#')
            continue;
        char *replacement = NULL;
        if (table == dict->replacements) {
            replacement = strchr(word, '=');
            if (replacement) {
                *replacement++ = '\0';
                g_strstrip(word);
                g_strstrip(replacement);
            }
        }
        if (!spell_dictionary_word_valid(word) ||
            (table == dict->replacements &&
             (!replacement || !spell_dictionary_word_valid(replacement)))) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                        "Invalid single-word entry in %s, line %u.", name, i + 1);
            return FALSE;
        }
        if (replacement)
            g_hash_table_replace(table, g_strdup(word), g_strdup(replacement));
        else
            g_hash_table_add(table, g_strdup(word));
    }
    return TRUE;
}
#endif

SpellDictionary *spell_dictionary_open(const char *root, const char *id, GError **error)
{
#ifndef TARBOEDIT_HAVE_HUNSPELL
    (void)root; (void)id;
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                       "This build does not include Hunspell.");
    return NULL;
#else
    g_autoptr(DictionaryLock) lock = dictionary_lock_acquire(root, ".dictionary-packs.lock", error);
    if (!lock)
        return NULL;
    g_autofree char *aff = NULL, *dic = NULL;
    if (!spell_pack_paths(root, id, &aff, &dic)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                            "The dictionary and affix files are not installed.");
        return NULL;
    }
    g_autofree char *aff_text = read_utf8(aff, MAX_AFF_BYTES, error);
    if (!aff_text)
        return NULL;
    g_autofree char *dic_text = read_utf8(dic, MAX_DIC_BYTES, error);
    if (!dic_text)
        return NULL;

    /* A bounded, private snapshot prevents the pack being replaced between
     * validation and Hunspell opening its two files. */
    gboolean encoding_ok = FALSE;
    g_auto(GStrv) aff_lines = g_strsplit(aff_text, "\n", -1);
    for (guint i = 0; aff_lines[i]; ++i)
        if (g_str_equal(g_strstrip(aff_lines[i]), "SET UTF-8"))
            encoding_ok = TRUE;
    char *end = NULL;
    guint64 count = g_ascii_strtoull(dic_text, &end, 10);
    if (!encoding_ok || !count || count > 1000000 ||
        end == dic_text || (*end != '\r' && *end != '\n')) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Expected a UTF-8 Hunspell affix file and dictionary word count.");
        return NULL;
    }

    /* The header is a sizing hint, not an exact count. Count nonblank
     * entries with a word before any flags, allowing normal count drift.
     * A header alone (or a severely truncated list) is not a dictionary. */
    guint64 entries = 0;
    const char *line = strchr(end, '\n');
    if (line) {
        for (++line; *line;) {
            const char *next = strchr(line, '\n');
            if (!next)
                next = line + strlen(line);
            const char *word = line;
            while (word < next && (*word == ' ' || *word == '\t' || *word == '\r'))
                ++word;
            if (word < next && *word != '/' && !g_ascii_isspace(*word))
                ++entries;
            line = *next ? next + 1 : next;
        }
    }
    if (!entries || entries > 1000000 || entries * 2 < count) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "The dictionary has no word entries or its word list is severely incomplete.");
        return NULL;
    }

    SpellDictionary *dict = g_new0(SpellDictionary, 1);
    dict->accepted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    dict->rejected = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    dict->replacements = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    g_autofree char *folder = g_build_filename(root, id, NULL);
    if (!load_overlay(dict, folder, "accepted.txt", dict->accepted, error) ||
        !load_overlay(dict, folder, "rejected.txt", dict->rejected, error) ||
        !load_overlay(dict, folder, "replacements.txt", dict->replacements, error)) {
        spell_dictionary_free(dict);
        return NULL;
    }
    /* All file contents are now private snapshots; release before parsing. */
    g_clear_pointer(&lock, dictionary_lock_release);
    g_autofree char *temp = g_dir_make_tmp("tarboedit-spell-XXXXXX", error);
    if (!temp) {
        spell_dictionary_free(dict);
        return NULL;
    }
    g_autofree char *ta = g_build_filename(temp, "words.aff", NULL);
    g_autofree char *td = g_build_filename(temp, "words.dic", NULL);
    gboolean written = g_file_set_contents(ta, aff_text, -1, error) &&
                       g_file_set_contents(td, dic_text, -1, error);
    if (written)
        dict->handle = Hunspell_create(ta, td);
    g_unlink(ta);
    g_unlink(td);
    g_rmdir(temp);
    if (!written || !dict->handle ||
        g_strcmp0(Hunspell_get_dic_encoding(dict->handle), "UTF-8") != 0) {
        if (written)
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                "Hunspell could not load the UTF-8 dictionary.");
        spell_dictionary_free(dict);
        return NULL;
    }
    return dict;
#endif
}

gboolean spell_dictionary_rejected(SpellDictionary *dict, const char *word)
{
    return dict && (g_hash_table_contains(dict->rejected, word) ||
                    g_hash_table_contains(dict->replacements, word));
}

gboolean spell_dictionary_correct(SpellDictionary *dict, const char *word)
{
    if (!dict || !spell_dictionary_word_valid(word))
        return TRUE;
    if (spell_dictionary_rejected(dict, word))
        return FALSE;
    if (g_hash_table_contains(dict->accepted, word))
        return TRUE;
#ifdef TARBOEDIT_HAVE_HUNSPELL
    return Hunspell_spell(dict->handle, word) != 0;
#else
    return TRUE;
#endif
}

GPtrArray *spell_dictionary_suggest(SpellDictionary *dict, const char *word)
{
    GPtrArray *result = g_ptr_array_new_with_free_func(g_free);
    if (!dict || !spell_dictionary_word_valid(word))
        return result;
    const char *preferred = g_hash_table_lookup(dict->replacements, word);
    if (preferred)
        g_ptr_array_add(result, g_strdup(preferred));
#ifdef TARBOEDIT_HAVE_HUNSPELL
    char **list = NULL;
    int count = Hunspell_suggest(dict->handle, &list, word);
    for (int i = 0; i < count && result->len < MAX_SUGGESTIONS; ++i) {
        const char *value = list[i];
        if (value && strlen(value) <= SPELL_WORD_BYTES && g_utf8_validate(value, -1, NULL) &&
            !spell_dictionary_rejected(dict, value) &&
            !g_ptr_array_find_with_equal_func(result, value, g_str_equal, NULL))
            g_ptr_array_add(result, g_strdup(value));
    }
    if (list)
        Hunspell_free_list(dict->handle, &list, count);
#endif
    return result;
}
