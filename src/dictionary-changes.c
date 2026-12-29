#include "dictionary-changes.h"
#include "dictionary-lock.h"
#include "spell-dictionary.h"
#include "bounded-file.h"
#include <glib/gstdio.h>
#include <errno.h>
#include <string.h>

GHashTable *dictionary_changes_new(void)
{
    return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
}

GHashTable *dictionary_changes_copy(GHashTable *rules)
{
    GHashTable *copy = dictionary_changes_new();
    if (rules) {
        GHashTableIter iter;
        gpointer key, value;
        g_hash_table_iter_init(&iter, rules);
        while (g_hash_table_iter_next(&iter, &key, &value))
            g_hash_table_insert(copy, g_strdup(key), g_strdup(value));
    }
    return copy;
}

gboolean dictionary_changes_set(GHashTable *rules, const char *word, const char *rule, GError **error)
{
    if (!spell_dictionary_word_valid(word) || !rule ||
        !(g_str_equal(rule, DICTIONARY_ACCEPT) || g_str_equal(rule, DICTIONARY_REJECT) ||
          (g_str_has_prefix(rule, DICTIONARY_REPLACE) &&
           spell_dictionary_word_valid(rule + strlen(DICTIONARY_REPLACE)) &&
           !g_str_equal(word, rule + strlen(DICTIONARY_REPLACE))))) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Invalid word or rule. Use single words, with different words for replacements.");
        return FALSE;
    }
    if (g_hash_table_size(rules) >= DICTIONARY_RULE_LIMIT && !g_hash_table_contains(rules, word)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Too many personal dictionary rules.");
        return FALSE;
    }
    g_hash_table_replace(rules, g_strdup(word), g_strdup(rule));
    return TRUE;
}

static char *rule_path(const char *config, const char *id)
{
    return spell_pack_known(id) ? g_build_filename(config, "dictionary-changes", id, "changes.ini", NULL) : NULL;
}

static gboolean save_unlocked(const char *config, const char *id, GHashTable *rules, GError **error)
{
    g_autofree char *path = rule_path(config, id);
    if (!path) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Unknown dictionary language.");
        return FALSE;
    }
    g_autofree char *folder = g_path_get_dirname(path);
    if (g_mkdir_with_parents(folder, 0700) != 0) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), "Could not create user dictionary folder: %s", g_strerror(errno));
        return FALSE;
    }
    g_autoptr(GKeyFile) key = g_key_file_new();
    g_key_file_set_integer(key, "TarboEdit", "Format", 1);
    g_key_file_set_string(key, "TarboEdit", "Language", id);
    GHashTableIter iter;
    gpointer word, rule;
    g_hash_table_iter_init(&iter, rules);
    while (g_hash_table_iter_next(&iter, &word, &rule))
        g_key_file_set_string(key, "Rules", word, rule);
    gsize length;
    g_autofree char *data = g_key_file_to_data(key, &length, error);
    if (!data)
        return FALSE;
    if (length > DICTIONARY_RULE_BYTES) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Personal dictionary is too large.");
        return FALSE;
    }
    g_autoptr(GFile) file = g_file_new_for_path(path);
    return g_file_replace_contents(file, data, length, NULL, FALSE,
                                   G_FILE_CREATE_PRIVATE | G_FILE_CREATE_REPLACE_DESTINATION,
                                   NULL, NULL, error);
}

static GHashTable *load_unlocked(const char *config, const char *id, GKeyFile *legacy, GError **error)
{
    g_autofree char *path = rule_path(config, id);
    if (!path) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Unknown dictionary language.");
        return NULL;
    }
    g_autoptr(GHashTable) rules = dictionary_changes_new();
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GError) read_error = NULL;
    gsize length = 0;
    g_autofree char *data = bounded_file_read(file, DICTIONARY_RULE_BYTES, &length, NULL, NULL, &read_error);
    if (!data) {
        if (!g_error_matches(read_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
            g_propagate_error(error, g_steal_pointer(&read_error));
            return NULL;
        }
        /* Migrate old preference entries only when no separate file exists.
         * Even an empty saved file is authoritative (reset must not resurrect words). */
        if (legacy) {
            g_autofree char *group = g_strconcat("SpellingPersonal-", id, NULL);
            g_auto(GStrv) keys = g_key_file_get_keys(legacy, group, NULL, NULL);
            for (guint i = 0; keys && keys[i]; ++i) {
                g_autofree char *word = g_key_file_get_string(legacy, group, keys[i], NULL);
                if (spell_dictionary_word_valid(word) &&
                    !dictionary_changes_set(rules, word, DICTIONARY_ACCEPT, error))
                    return NULL;
            }
            if (g_hash_table_size(rules) && !save_unlocked(config, id, rules, error))
                return NULL;
        }
        return g_steal_pointer(&rules);
    }
    g_autoptr(GKeyFile) key = g_key_file_new();
    if (memchr(data, 0, length) || !g_utf8_validate(data, length, NULL) ||
        !g_key_file_load_from_data(key, data, length, G_KEY_FILE_NONE, NULL)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid personal dictionary file.");
        return NULL;
    }
    g_autofree char *language = g_key_file_get_string(key, "TarboEdit", "Language", NULL);
    if (g_key_file_get_integer(key, "TarboEdit", "Format", NULL) != 1 || g_strcmp0(id, language)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Personal dictionary language or format does not match.");
        return NULL;
    }
    g_auto(GStrv) keys = g_key_file_get_keys(key, "Rules", NULL, NULL);
    for (guint i = 0; keys && keys[i]; ++i) {
        g_autofree char *rule = g_key_file_get_string(key, "Rules", keys[i], NULL);
        if (!dictionary_changes_set(rules, keys[i], rule, error))
            return NULL;
    }
    return g_steal_pointer(&rules);
}

/* Keep migrations and writes under the same lock. No modal dialog holds it. */
GHashTable *dictionary_changes_load(const char *config, const char *id, GKeyFile *legacy, GError **error)
{
    g_autoptr(DictionaryLock) lock = dictionary_lock_acquire(config, ".dictionary-changes.lock", error);
    return lock ? load_unlocked(config, id, legacy, error) : NULL;
}

gboolean dictionary_changes_save(const char *config, const char *id, GHashTable *rules, GError **error)
{
    g_autoptr(DictionaryLock) lock = dictionary_lock_acquire(config, ".dictionary-changes.lock", error);
    return lock && save_unlocked(config, id, rules, error);
}

static gboolean rules_equal(GHashTable *a, GHashTable *b)
{
    if (g_hash_table_size(a) != g_hash_table_size(b))
        return FALSE;
    GHashTableIter iter;
    gpointer word, rule;
    g_hash_table_iter_init(&iter, a);
    while (g_hash_table_iter_next(&iter, &word, &rule))
        if (g_strcmp0(rule, g_hash_table_lookup(b, word)))
            return FALSE;
    return TRUE;
}

GHashTable *dictionary_changes_update(const char *config, const char *id, GKeyFile *legacy,
                                    GHashTable *expected, GHashTable *incoming,
                                    DictionaryChangesMode mode, GError **error)
{
    g_autoptr(DictionaryLock) lock = dictionary_lock_acquire(config, ".dictionary-changes.lock", error);
    if (!lock)
        return NULL;
    g_autoptr(GHashTable) current = load_unlocked(config, id, legacy, error);
    if (!current)
        return NULL;
    /* Full replacements (including edits and resets) must not overwrite
     * anything changed since the user opened the dialog. */
    if (mode == DICTIONARY_CHANGES_REPLACE &&
        (!expected || !rules_equal(expected, current))) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
            "Another instance changed this dictionary. Copy any unsaved edits, then close and reopen the dialog to review the latest rules.");
        return NULL;
    }
    g_autoptr(GHashTable) result = mode == DICTIONARY_CHANGES_REPLACE ?
        dictionary_changes_copy(incoming) :
        dictionary_changes_merge(current, incoming, mode == DICTIONARY_CHANGES_MERGE_IMPORTED, error);
    if (!result || !save_unlocked(config, id, result, error))
        return NULL;
    return g_steal_pointer(&result);
}

gboolean dictionary_changes_parse(GHashTable *rules, const char *text, gsize length,
                                  const char *kind, GError **error)
{
    if (length > DICTIONARY_RULE_BYTES || memchr(text, 0, length) ||
        !g_utf8_validate(text, length, NULL)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Invalid UTF-8 rule file.");
        return FALSE;
    }
    g_autofree char *copy = g_strndup(text, length);
    g_auto(GStrv) lines = g_strsplit(copy, "\n", -1);
    for (guint i = 0; lines[i]; ++i) {
        char *word = g_strstrip(lines[i]);
        if (!*word || *word == '#')
            continue;
        g_autofree char *replacement = NULL;
        const char *rule = kind;
        if (g_str_equal(kind, DICTIONARY_REPLACE)) {
            char *equal = strchr(word, '=');
            if (!equal) {
                g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "A replacement needs word=replacement.");
                return FALSE;
            }
            *equal++ = 0;
            g_strstrip(word);
            replacement = g_strconcat(DICTIONARY_REPLACE, g_strstrip(equal), NULL);
            rule = replacement;
        }
        const char *previous = g_hash_table_lookup(rules, word);
        if (previous && !g_str_equal(previous, rule)) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Conflicting rules for '%s' in the imported changes.", word);
            return FALSE;
        }
        if (!dictionary_changes_set(rules, word, rule, error))
            return FALSE;
    }
    return TRUE;
}

GHashTable *dictionary_changes_merge(GHashTable *old, GHashTable *incoming, gboolean use_incoming,
                                     GError **error)
{
    g_autoptr(GHashTable) merged = dictionary_changes_copy(old);
    GHashTableIter iter;
    gpointer word, rule;
    g_hash_table_iter_init(&iter, incoming);
    while (g_hash_table_iter_next(&iter, &word, &rule))
        if ((use_incoming || !g_hash_table_contains(merged, word)) &&
            !dictionary_changes_set(merged, word, rule, error))
            return NULL;
    return g_steal_pointer(&merged);
}
