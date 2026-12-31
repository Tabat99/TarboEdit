/* Synthetic dictionaries: no external word lists are required for tests. */
#include "spell-dictionary.h"
#include <glib/gstdio.h>

static void write_file(const char *root, const char *folder, const char *name, const char *text)
{
    g_autofree char *path = g_build_filename(root, folder, name, NULL);
    g_autoptr(GError) error = NULL;
    g_assert_true(g_file_set_contents(path, text, -1, &error));
    g_assert_no_error(error);
}

static void remove_file(const char *root, const char *folder, const char *name)
{
    g_autofree char *path = g_build_filename(root, folder, name, NULL);
    g_unlink(path);
}

static void test_words(void)
{
    g_assert_true(spell_dictionary_word_valid("colour"));
    g_assert_true(spell_dictionary_word_valid("don't"));
    g_assert_true(spell_dictionary_word_valid("caf\303\251"));
    g_assert_false(spell_dictionary_word_valid("don't'"));
    g_assert_false(spell_dictionary_word_valid("foo_bar"));
    g_assert_false(spell_dictionary_word_valid("abc123"));
    g_assert_false(spell_dictionary_word_valid("two words"));
    g_assert_false(spell_dictionary_word_valid("\377"));
}

static void test_packs(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *root = g_dir_make_tmp("tarboedit-spell-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(root);
    g_assert_false(spell_pack_present(root, "en_GB"));
    g_assert_false(spell_pack_present(root, "../en_GB"));
    if (!spell_dictionary_supported()) {
        g_assert_null(spell_dictionary_open(root, "en_GB", &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
        g_rmdir(root);
        return;
    }

    g_assert_null(spell_dictionary_open(root, "en_GB", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
    g_clear_error(&error);
    const char *aff = "SET UTF-8\nTRY abcdefghijklmnopqrstuvwxyz\nSFX S Y 1\nSFX S 0 s .\n";
    g_autofree char *uk = g_build_filename(root, "en_GB", NULL);
    g_autofree char *us = g_build_filename(root, "en_US", NULL);
    g_assert_cmpint(g_mkdir(uk, 0700), ==, 0);
    g_assert_cmpint(g_mkdir(us, 0700), ==, 0);
    write_file(root, "en_GB", "en_GB-ise.aff", aff);
    write_file(root, "en_GB", "en_GB-ise.dic", "4\ncolour\norganise\ncat/S\noldword\n");
    write_file(root, "en_US", "en_US.aff", aff);
    write_file(root, "en_US", "en_US.dic", "3\ncolor\norganize\ncat/S\n");
    write_file(root, "en_GB", "accepted.txt", "# Local vocabulary\nTarboEdit\n");
    write_file(root, "en_GB", "rejected.txt", "oldword\n");
    write_file(root, "en_GB", "replacements.txt", "color=colour\n");
    g_assert_true(spell_pack_present(root, "en_GB"));
    g_assert_true(spell_pack_present(root, "en_US"));

    SpellDictionary *british = spell_dictionary_open(root, "en_GB", &error);
    g_assert_no_error(error);
    g_assert_nonnull(british);
    SpellDictionary *american = spell_dictionary_open(root, "en_US", &error);
    g_assert_no_error(error);
    g_assert_nonnull(american);
    g_assert_true(spell_dictionary_correct(british, "colour"));
    g_assert_false(spell_dictionary_correct(british, "color"));
    g_assert_true(spell_dictionary_correct(american, "color"));
    g_assert_false(spell_dictionary_correct(american, "colour"));
    g_assert_true(spell_dictionary_correct(british, "cats"));
    g_assert_true(spell_dictionary_correct(british, "TarboEdit"));
    g_assert_false(spell_dictionary_correct(american, "TarboEdit"));
    g_assert_false(spell_dictionary_correct(british, "oldword"));
    g_assert_true(spell_dictionary_rejected(british, "color"));
    GPtrArray *suggestions = spell_dictionary_suggest(british, "color");
    g_assert_cmpuint(suggestions->len, >, 0);
    g_assert_cmpstr(g_ptr_array_index(suggestions, 0), ==, "colour");
    g_assert_cmpuint(suggestions->len, <=, 8);
    g_ptr_array_unref(suggestions);
    spell_dictionary_free(british);
    spell_dictionary_free(american);

    write_file(root, "en_GB", "accepted.txt", "invalid phrase\n");
    g_assert_null(spell_dictionary_open(root, "en_GB", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);
    write_file(root, "en_GB", "accepted.txt", "\377");
    g_assert_null(spell_dictionary_open(root, "en_GB", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);
    remove_file(root, "en_GB", "accepted.txt");
    write_file(root, "en_GB", "en_GB-ise.aff", "SET ISO8859-1\n");
    g_assert_null(spell_dictionary_open(root, "en_GB", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);
    write_file(root, "en_GB", "en_GB-ise.aff", aff);
    write_file(root, "en_GB", "en_GB-ise.dic", "1000001\ncat\n");
    g_assert_null(spell_dictionary_open(root, "en_GB", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
    g_clear_error(&error);

    const char *invalid_lists[] = {"100\n", "1\n\n", "1\r\n \t\r\n",
                                   "1\n/S\n", "100\ncat\n"};
    for (guint i = 0; i < G_N_ELEMENTS(invalid_lists); ++i) {
        write_file(root, "en_GB", "en_GB-ise.dic", invalid_lists[i]);
        g_assert_null(spell_dictionary_open(root, "en_GB", &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
        g_clear_error(&error);
    }
    /* Hunspell permits approximate counts, CRLF and missing final newlines. */
    write_file(root, "en_GB", "en_GB-ise.dic", "3\r\ncat/S\r\ndog");
    british = spell_dictionary_open(root, "en_GB", &error);
    g_assert_no_error(error);
    g_assert_nonnull(british);
    g_assert_true(spell_dictionary_correct(british, "cats"));
    g_assert_true(spell_dictionary_correct(british, "dog"));
    spell_dictionary_free(british);

    remove_file(root, "en_GB", "en_GB-ise.aff");
    remove_file(root, "en_GB", "en_GB-ise.dic");
    remove_file(root, "en_GB", "rejected.txt");
    remove_file(root, "en_GB", "replacements.txt");
    remove_file(root, "en_US", "en_US.aff");
    remove_file(root, "en_US", "en_US.dic");
    g_rmdir(uk);
    g_rmdir(us);
    g_autofree char *lock = g_build_filename(root, ".dictionary-packs.lock", NULL);
    g_unlink(lock);
    g_rmdir(root);
}

static void test_locales_and_shortcuts(void)
{
    const char *valid[] = {"fr", "de_DE", "pt_BR", "sr_Latn", "sr_Latn_RS", "ast_ES"};
    const char *invalid[] = {"../fr", "fr/FR", "fr\\FR", "FR", "fr_fr", "fr..", "en_GB-ise",
                             "con", "aux", "nul", "none", "fr_FR.exe", "de_DE\n"};
    for (guint i = 0; i < G_N_ELEMENTS(valid); ++i)
        g_assert_true(spell_pack_known(valid[i]));
    for (guint i = 0; i < G_N_ELEMENTS(invalid); ++i)
        g_assert_false(spell_pack_known(invalid[i]));
    g_assert_false(spell_pack_known(NULL));
    g_autofree char *name = spell_pack_display_name("de_DE");
    g_assert_cmpstr(name, ==, "German (DE)");
    g_autoptr(GKeyFile) prefs = g_key_file_new();
    for (guint i = 1; i <= 4; ++i) {
        g_autofree char *id = spell_pack_shortcut(prefs, i);
        g_assert_cmpstr(id, ==, spell_pack_id(i - 1));
    }
    g_key_file_set_string(prefs, "Spelling", "ShortcutF1", "fr");
    g_key_file_set_string(prefs, "Spelling", spell_pack_shortcut_key(2), "fr");
    g_key_file_set_string(prefs, "Spelling", spell_pack_shortcut_key(3), "none");
    g_key_file_set_string(prefs, "Spelling", spell_pack_shortcut_key(4), "../invalid");
    gsize size;
    g_autofree char *data = g_key_file_to_data(prefs, &size, NULL);
    g_autoptr(GKeyFile) restored = g_key_file_new();
    g_assert_true(g_key_file_load_from_data(restored, data, size, G_KEY_FILE_NONE, NULL));
    const char *expected[] = {"en_GB", "fr", "none", "en_AU"};
    for (guint i = 1; i <= 4; ++i) {
        g_autofree char *id = spell_pack_shortcut(restored, i);
        g_assert_cmpstr(id, ==, expected[i - 1]);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/spelling/words", test_words);
    g_test_add_func("/spelling/locales-and-shortcuts", test_locales_and_shortcuts);
    g_test_add_func("/spelling/packs", test_packs);
    return g_test_run();
}
