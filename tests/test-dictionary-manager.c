#include "dictionary-archive.h"
#include "dictionary-changes.h"
#include "dictionary-lock.h"
#include "spell-dictionary.h"
#include <archive.h>
#include <archive_entry.h>
#include <glib/gstdio.h>
#include <string.h>

static char *temp_dir(void)
{
    g_autoptr(GError) error = NULL;
    char *root = g_dir_make_tmp("tarboedit-dictionary-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(root);
    return root;
}
static void cleanup(const char *path)
{
    if (g_file_test(path, G_FILE_TEST_IS_DIR) && !g_file_test(path, G_FILE_TEST_IS_SYMLINK)) {
        GDir *dir = g_dir_open(path, 0, NULL);
        const char *name;
        while (dir && (name = g_dir_read_name(dir))) {
            g_autofree char *child = g_build_filename(path, name, NULL);
            cleanup(child);
        }
        if (dir) g_dir_close(dir);
        g_rmdir(path);
    } else g_unlink(path);
}
static void add(struct archive *a, const char *name, const char *text)
{
    struct archive_entry *entry = archive_entry_new();
    archive_entry_set_pathname(entry, name);
    archive_entry_set_filetype(entry, AE_IFREG);
    archive_entry_set_perm(entry, 0600);
    archive_entry_set_size(entry, (la_int64_t)strlen(text));
    g_assert_cmpint(archive_write_header(a, entry), ==, ARCHIVE_OK);
    g_assert_cmpint(archive_write_data(a, text, strlen(text)), ==, (la_ssize_t)strlen(text));
    archive_entry_free(entry);
}
static void make_zip(const char *path, const char *id, const char *extra, gboolean broken)
{
    struct archive *a = archive_write_new();
    g_assert_cmpint(archive_write_set_format_zip(a), ==, ARCHIVE_OK);
    g_assert_cmpint(archive_write_open_filename(a, path), ==, ARCHIVE_OK);
    g_autofree char *aff = g_strdup_printf("nested/%s.aff", id);
    g_autofree char *dic = g_strdup_printf("nested/%s.dic", id);
    add(a, aff, broken ? "SET ISO8859-1\n" : "SET UTF-8\nTRY abcdefghijklmnopqrstuvwxyz\n");
    add(a, dic, "2\ncolour\ncat\n");
    add(a, "nested/LICENSE.txt", "Synthetic test dictionary notice.");
    if (extra) add(a, extra, "unsafe");
    g_assert_cmpint(archive_write_close(a), ==, ARCHIVE_OK);
    archive_write_free(a);
}

static void test_changes(void)
{
    g_autofree char *root = temp_dir();
    g_autofree char *zip = g_build_filename(root, "changes.zip", NULL);
    g_autoptr(GError) error = NULL;
    g_autoptr(GKeyFile) legacy = g_key_file_new();
    g_key_file_set_string(legacy, "SpellingPersonal-en_GB", "oldkey", "TarboEdit");
    g_autoptr(GHashTable) rules = dictionary_changes_load(root, "en_GB", legacy, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(g_hash_table_lookup(rules, "TarboEdit"), ==, DICTIONARY_ACCEPT);
    g_assert_true(dictionary_changes_set(rules, "color", "replace:colour", &error));
    g_assert_true(dictionary_changes_set(rules, "badword", DICTIONARY_REJECT, &error));
    g_assert_true(dictionary_changes_save(root, "en_GB", rules, &error));
    g_assert_true(dictionary_archive_export_changes("en_GB", rules, zip, &error));
    g_assert_no_error(error);
    g_autoptr(GHashTable) imported = dictionary_archive_import_changes("en_GB", zip, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(g_hash_table_size(imported), ==, 3);
    g_assert_cmpstr(g_hash_table_lookup(imported, "color"), ==, "replace:colour");
    g_assert_null(dictionary_archive_import_changes("en_US", zip, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_autoptr(GHashTable) existing = dictionary_changes_new();
    g_assert_true(dictionary_changes_set(existing, "color", DICTIONARY_ACCEPT, &error));
    g_autoptr(GHashTable) kept = dictionary_changes_merge(existing, imported, FALSE, &error);
    g_autoptr(GHashTable) replaced = dictionary_changes_merge(existing, imported, TRUE, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(g_hash_table_lookup(kept, "color"), ==, DICTIONARY_ACCEPT);
    g_assert_cmpstr(g_hash_table_lookup(replaced, "color"), ==, "replace:colour");
    g_autoptr(GHashTable) empty = dictionary_changes_new();
    g_assert_true(dictionary_changes_save(root, "en_GB", empty, &error));
    g_autoptr(GHashTable) reset = dictionary_changes_load(root, "en_GB", legacy, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(g_hash_table_size(reset), ==, 0);
    g_assert_false(dictionary_changes_parse(reset, "one two", 7, DICTIONARY_ACCEPT, &error));
    g_clear_error(&error);
    cleanup(root);
}

typedef struct {
    const char *root;
    const char *word;
} ConcurrentRule;

static gpointer add_concurrent_rule(gpointer data)
{
    ConcurrentRule *item = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(GHashTable) incoming = dictionary_changes_new();
    g_assert_true(dictionary_changes_set(incoming, item->word, DICTIONARY_ACCEPT, &error));
    g_autoptr(GHashTable) saved = dictionary_changes_update(item->root, "en_GB", NULL,
        NULL, incoming, DICTIONARY_CHANGES_MERGE_IMPORTED, &error);
    g_assert_no_error(error);
    g_assert_nonnull(saved);
    return NULL;
}

static void test_concurrent_changes(void)
{
    g_autofree char *root = temp_dir();
    g_autoptr(GError) error = NULL;
    g_autoptr(GHashTable) before = dictionary_changes_load(root, "en_GB", NULL, &error);
    g_assert_no_error(error);
    ConcurrentRule a = {root, "colour"}, b = {root, "organise"};
    GThread *one = g_thread_new("dictionary-a", add_concurrent_rule, &a);
    GThread *two = g_thread_new("dictionary-b", add_concurrent_rule, &b);
    g_thread_join(one);
    g_thread_join(two);
    g_autoptr(GHashTable) current = dictionary_changes_load(root, "en_GB", NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(g_hash_table_size(current), ==, 2);
    g_assert_cmpstr(g_hash_table_lookup(current, "colour"), ==, DICTIONARY_ACCEPT);
    g_assert_cmpstr(g_hash_table_lookup(current, "organise"), ==, DICTIONARY_ACCEPT);
    g_autoptr(GHashTable) empty = dictionary_changes_new();
    /* Stale edit/reset cannot silently remove the concurrent additions. */
    g_assert_null(dictionary_changes_update(root, "en_GB", NULL, before, empty,
        DICTIONARY_CHANGES_REPLACE, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    g_autoptr(GHashTable) retained = dictionary_changes_load(root, "en_GB", NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpuint(g_hash_table_size(retained), ==, 2);
    /* Locks time out instead of freezing a second instance. */
    g_autoptr(DictionaryLock) held = dictionary_lock_acquire(root, ".dictionary-changes.lock", &error);
    g_assert_no_error(error);
    g_assert_nonnull(held);
    g_assert_null(dictionary_changes_update(root, "en_GB", NULL, retained, empty,
        DICTIONARY_CHANGES_REPLACE, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT);
    g_clear_error(&error);
    g_clear_pointer(&held, dictionary_lock_release);
    g_autoptr(GHashTable) reset = dictionary_changes_update(root, "en_GB", NULL, retained, empty,
        DICTIONARY_CHANGES_REPLACE, &error);
    g_assert_no_error(error);
    g_assert_nonnull(reset);
    g_assert_cmpuint(g_hash_table_size(reset), ==, 0);
    cleanup(root);
}

static void test_pack(void)
{
    g_autofree char *root = temp_dir();
    g_autofree char *packs = g_build_filename(root, "packs", NULL);
    g_autofree char *zip = g_build_filename(root, "pack.zip", NULL);
    g_autofree char *exported = g_build_filename(root, "export.zip", NULL);
    g_autoptr(GError) error = NULL;
    if (!spell_dictionary_supported()) { g_test_skip("Hunspell not built"); cleanup(root); return; }
    for (guint i = 0; i < SPELL_PACK_COUNT; ++i) {
        const char *id = spell_pack_id(i);
        make_zip(zip, id, NULL, FALSE);
        g_assert_true(dictionary_archive_import_pack(packs, id, zip, &error));
        g_assert_no_error(error);
        g_assert_true(spell_pack_present(packs, id));
        g_autofree char *notice = g_build_filename(packs, id, "LICENSE.txt", NULL);
        g_assert_true(g_file_test(notice, G_FILE_TEST_IS_REGULAR));
        g_assert_true(dictionary_archive_export_pack(packs, id, exported, &error));
        g_assert_true(dictionary_archive_delete_pack(packs, id, &error));
        g_assert_false(spell_pack_present(packs, id));
        g_assert_true(dictionary_archive_import_pack(packs, id, exported, &error));
        g_assert_true(g_file_test(notice, G_FILE_TEST_IS_REGULAR));
        g_assert_no_error(error);
    }
    /* Pack mutation is prevented while another process is snapshotting it. */
    g_autoptr(DictionaryLock) held = dictionary_lock_acquire(packs, ".dictionary-packs.lock", &error);
    g_assert_no_error(error);
    g_assert_nonnull(held);
    g_assert_false(dictionary_archive_delete_pack(packs, "en_GB", &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT);
    g_clear_error(&error);
    g_assert_true(spell_pack_present(packs, "en_GB"));
    g_clear_pointer(&held, dictionary_lock_release);

    make_zip(zip, "en_GB", "../evil.txt", FALSE);
    g_assert_false(dictionary_archive_import_pack(packs, "en_GB", zip, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_assert_true(spell_pack_present(packs, "en_GB"));
    make_zip(zip, "en_GB", "another/en_GB.dic", FALSE);
    g_assert_false(dictionary_archive_import_pack(packs, "en_GB", zip, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    make_zip(zip, "en_US", NULL, FALSE);
    g_assert_false(dictionary_archive_import_pack(packs, "en_GB", zip, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    make_zip(zip, "en_GB", NULL, TRUE);
    g_assert_false(dictionary_archive_import_pack(packs, "en_GB", zip, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    /* An empty or severely truncated replacement must leave the installed
     * dictionary intact, even if Hunspell would initialise successfully. */
    const char *bad_lists[] = {"100\n", "100\ncat\n"};
    for (guint i = 0; i < G_N_ELEMENTS(bad_lists); ++i) {
        struct archive *a = archive_write_new();
        g_assert_cmpint(archive_write_set_format_zip(a), ==, ARCHIVE_OK);
        g_assert_cmpint(archive_write_open_filename(a, zip), ==, ARCHIVE_OK);
        add(a, "en_GB.aff", "SET UTF-8\n");
        add(a, "en_GB.dic", bad_lists[i]);
        g_assert_cmpint(archive_write_close(a), ==, ARCHIVE_OK);
        archive_write_free(a);
        g_assert_false(dictionary_archive_import_pack(packs, "en_GB", zip, &error));
        g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
        g_clear_error(&error);
    }
    SpellDictionary *dict = spell_dictionary_open(packs, "en_GB", &error);
    g_assert_no_error(error);
    g_assert_true(spell_dictionary_correct(dict, "colour"));
    spell_dictionary_free(dict);
    g_autoptr(GHashTable) rules = dictionary_changes_new();
    g_assert_true(dictionary_changes_set(rules, "customword", DICTIONARY_ACCEPT, &error));
    g_assert_true(dictionary_changes_save(root, "en_GB", rules, &error));
    g_assert_true(dictionary_archive_delete_pack(packs, "en_GB", &error));
    g_autoptr(GHashTable) saved = dictionary_changes_load(root, "en_GB", NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(g_hash_table_lookup(saved, "customword"), ==, DICTIONARY_ACCEPT);
    cleanup(root);
}
static void test_prepared_import(void)
{
    g_autofree char *root = temp_dir();
    g_autofree char *packs = g_build_filename(root, "packs", NULL);
    g_autofree char *zip = g_build_filename(root, "arbitrary-name.zip", NULL);
    g_autofree char *au = g_build_filename(packs, "en_AU", NULL);
    g_autofree char *ca = g_build_filename(packs, "en_CA", NULL);
    g_autoptr(GError) error = NULL;
    if (!spell_dictionary_supported()) { g_test_skip("Hunspell not built"); cleanup(root); return; }
    /* The existing UK pack is unrelated to the Australian ZIP. */
    make_zip(zip, "en_GB", NULL, FALSE);
    g_assert_true(dictionary_archive_import_pack(packs, "en_GB", zip, &error));
    g_assert_cmpint(g_mkdir(au, 0700), ==, 0);
    gboolean replace = TRUE;
    g_assert_true(dictionary_archive_pack_has_files(packs, "en_AU", &replace, &error));
    g_assert_false(replace); /* Open Folder pre-created an empty directory. */
    g_assert_true(dictionary_archive_pack_has_files(packs, "en_CA", &replace, &error));
    g_assert_false(replace); /* Missing folder also needs no prompt. */

    make_zip(zip, "en_AU", NULL, FALSE);
    g_autoptr(DictionaryPackImport) first = dictionary_archive_prepare_pack(packs, zip, &error);
    g_assert_no_error(error);
    g_assert_nonnull(first);
    g_assert_cmpstr(dictionary_archive_prepared_language(first), ==, "en_AU");
    g_assert_false(spell_pack_present(packs, "en_AU")); /* Validation has not installed it. */
    g_assert_true(spell_pack_present(packs, "en_GB"));
    g_assert_true(dictionary_archive_pack_has_files(packs, "en_AU", &replace, &error));
    g_assert_false(replace);

    /* Changing the original ZIP after validation cannot change the staged import. */
    make_zip(zip, "en_US", NULL, TRUE);
    g_assert_true(dictionary_archive_commit_pack(first, FALSE, &error));
    g_assert_no_error(error);
    g_clear_pointer(&first, dictionary_archive_prepared_free);
    g_assert_true(spell_pack_present(packs, "en_AU"));
    g_assert_true(spell_pack_present(packs, "en_GB"));
    g_assert_false(spell_pack_present(packs, "en_US"));
    g_assert_true(dictionary_archive_pack_has_files(packs, "en_AU", &replace, &error));
    g_assert_true(replace);

    /* A malformed replacement never reaches the confirmation stage. */
    make_zip(zip, "en_AU", NULL, TRUE);
    g_assert_null(dictionary_archive_prepare_pack(packs, zip, &error));
    g_assert_nonnull(error); g_clear_error(&error);
    g_assert_true(spell_pack_present(packs, "en_AU"));

    make_zip(zip, "en_AU", NULL, FALSE);
    g_autoptr(DictionaryPackImport) replacement = dictionary_archive_prepare_pack(packs, zip, &error);
    g_assert_nonnull(replacement);
    g_assert_false(dictionary_archive_commit_pack(replacement, FALSE, &error));
    g_assert_nonnull(error); g_clear_error(&error);
    g_assert_true(spell_pack_present(packs, "en_AU"));
    /* Canceling destroys only the prepared snapshot. */
    g_clear_pointer(&replacement, dictionary_archive_prepared_free);
    g_assert_true(spell_pack_present(packs, "en_AU"));

    /* Real files appearing after validation still need a replacement decision. */
    make_zip(zip, "en_CA", NULL, FALSE);
    replacement = dictionary_archive_prepare_pack(packs, zip, &error);
    g_assert_nonnull(replacement);
    g_assert_true(dictionary_archive_pack_has_files(packs, "en_CA", &replace, &error));
    g_assert_false(replace);
    g_assert_cmpint(g_mkdir(ca, 0700), ==, 0);
    g_autofree char *partial = g_build_filename(ca, "accepted.txt", NULL);
    g_assert_true(g_file_set_contents(partial, "oldword\n", -1, &error));
    g_assert_true(dictionary_archive_pack_has_files(packs, "en_CA", &replace, &error));
    g_assert_true(replace);
    g_assert_false(dictionary_archive_commit_pack(replacement, FALSE, &error));
    g_assert_nonnull(error); g_clear_error(&error);
    g_assert_true(g_file_test(partial, G_FILE_TEST_IS_REGULAR));
    g_assert_true(dictionary_archive_commit_pack(replacement, TRUE, &error));
    g_assert_no_error(error);
    g_clear_pointer(&replacement, dictionary_archive_prepared_free);
    g_assert_true(spell_pack_present(packs, "en_CA"));
    g_assert_false(g_file_test(partial, G_FILE_TEST_EXISTS));

    /* UK -ise filenames still auto-detect as UK. */
    make_zip(zip, "en_GB-ise", NULL, FALSE);
    replacement = dictionary_archive_prepare_pack(packs, zip, &error);
    g_assert_nonnull(replacement);
    g_assert_cmpstr(dictionary_archive_prepared_language(replacement), ==, "en_GB");
    g_clear_pointer(&replacement, dictionary_archive_prepared_free);

    /* Never silently select one language out of several. */
    struct archive *a = archive_write_new();
    g_assert_cmpint(archive_write_set_format_zip(a), ==, ARCHIVE_OK);
    g_assert_cmpint(archive_write_open_filename(a, zip), ==, ARCHIVE_OK);
    add(a, "en_CA.aff", "SET UTF-8\n"); add(a, "en_CA.dic", "1\ncat\n");
    add(a, "en_AU.aff", "SET UTF-8\n"); add(a, "en_AU.dic", "1\ncat\n");
    g_assert_cmpint(archive_write_close(a), ==, ARCHIVE_OK); archive_write_free(a);
    g_assert_null(dictionary_archive_prepare_pack(packs, zip, &error));
    g_assert_nonnull(error); g_clear_error(&error);
    cleanup(root);
}

static void test_multilingual(void)
{
    g_autofree char *root = temp_dir();
    g_autofree char *packs = g_build_filename(root, "packs", NULL);
    g_autofree char *changes = g_build_filename(root, "dictionary-changes", NULL);
    g_autofree char *zip = g_build_filename(root, "dictionary.zip", NULL);
    g_autofree char *exported = g_build_filename(root, "exported.zip", NULL);
    g_autoptr(GError) error = NULL;
    g_autoptr(GHashTable) personal = dictionary_changes_new();
    g_assert_true(dictionary_changes_set(personal, "café", DICTIONARY_ACCEPT, &error));
    g_assert_true(dictionary_changes_save(root, "fr", personal, &error));
    g_assert_true(dictionary_archive_export_changes("fr", personal, zip, &error));
    g_autoptr(GHashTable) imported = dictionary_archive_import_changes("fr", zip, &error);
    g_assert_nonnull(imported);
    g_assert_cmpstr(g_hash_table_lookup(imported, "café"), ==, DICTIONARY_ACCEPT);
    g_assert_null(dictionary_archive_import_changes("de_DE", zip, &error));
    g_assert_nonnull(error); g_clear_error(&error);
    g_autoptr(GPtrArray) list = spell_pack_list(packs, changes);
    g_assert_cmpuint(list->len, ==, SPELL_PACK_COUNT + 1);
    g_assert_cmpstr(g_ptr_array_index(list, SPELL_PACK_COUNT), ==, "fr");
    if (spell_dictionary_supported()) {
        /* Language-only and region-specific packs use the same workflow. */
        const char *ids[] = {"fr", "de_DE", "sr_Latn_RS"};
        for (guint i = 0; i < G_N_ELEMENTS(ids); ++i) {
            make_zip(zip, ids[i], NULL, FALSE);
            g_autoptr(DictionaryPackImport) prepared = dictionary_archive_prepare_pack(packs, zip, &error);
            g_assert_no_error(error); g_assert_nonnull(prepared);
            g_assert_cmpstr(dictionary_archive_prepared_language(prepared), ==, ids[i]);
            g_assert_true(dictionary_archive_commit_pack(prepared, FALSE, &error));
            g_assert_true(spell_pack_present(packs, ids[i]));
            g_assert_true(dictionary_archive_export_pack(packs, ids[i], exported, &error));
            g_assert_true(dictionary_archive_delete_pack(packs, ids[i], &error));
            g_assert_true(dictionary_archive_import_pack(packs, ids[i], exported, &error));
            g_assert_no_error(error);
        }
        g_clear_pointer(&list, g_ptr_array_unref);
        list = spell_pack_list(packs, changes);
        g_assert_cmpuint(list->len, ==, SPELL_PACK_COUNT + 3);
        g_assert_cmpstr(g_ptr_array_index(list, SPELL_PACK_COUNT), ==, "de_DE");
        g_assert_cmpstr(g_ptr_array_index(list, SPELL_PACK_COUNT + 1), ==, "fr");
        g_assert_cmpstr(g_ptr_array_index(list, SPELL_PACK_COUNT + 2), ==, "sr_Latn_RS");
        g_assert_true(dictionary_archive_delete_pack(packs, "fr", &error));
        g_assert_false(spell_pack_present(packs, "fr"));
        g_autoptr(GHashTable) retained = dictionary_changes_load(root, "fr", NULL, &error);
        g_assert_cmpstr(g_hash_table_lookup(retained, "café"), ==, DICTIONARY_ACCEPT);
        make_zip(zip, "con", NULL, FALSE);
        g_assert_null(dictionary_archive_prepare_pack(packs, zip, &error));
        g_assert_nonnull(error); g_clear_error(&error);
        /* Metadata cannot claim a different locale from the actual files. */
        struct archive *a = archive_write_new();
        g_assert_cmpint(archive_write_set_format_zip(a), ==, ARCHIVE_OK);
        g_assert_cmpint(archive_write_open_filename(a, zip), ==, ARCHIVE_OK);
        add(a, "fr.aff", "SET UTF-8\n"); add(a, "fr.dic", "1\ncafé\n");
        add(a, "pack.ini", "[TarboEdit]\nFormat=1\nType=Dictionary\nLanguage=de_DE\n");
        g_assert_cmpint(archive_write_close(a), ==, ARCHIVE_OK); archive_write_free(a);
        g_assert_null(dictionary_archive_prepare_pack(packs, zip, &error));
        g_assert_nonnull(error); g_clear_error(&error);
    }
    cleanup(root);
}

static GBytes *zip_bytes(const char *path)
{
    char *contents = NULL;
    gsize size = 0;
    g_autoptr(GError) error = NULL;
    g_assert_true(g_file_get_contents(path, &contents, &size, &error));
    g_assert_no_error(error);
    return g_bytes_new_take(contents, size);
}

static void test_bundled_provisioning(void)
{
    if (!spell_dictionary_supported()) {
        g_test_skip("Hunspell is not enabled.");
        return;
    }
    g_autofree char *root = temp_dir();
    g_autofree char *packs = g_build_filename(root, "packs", NULL);
    g_autofree char *zip = g_build_filename(root, "dictionary.zip", NULL);
    g_autoptr(GError) error = NULL;

    make_zip(zip, "en_GB-ise", NULL, FALSE);
    g_autoptr(GBytes) uk = zip_bytes(zip);
    make_zip(zip, "en_US", NULL, FALSE);
    g_autoptr(GBytes) us = zip_bytes(zip);
    /* A wrong language or damaged ZIP must not consume the one-time attempt. */
    g_assert_false(dictionary_archive_provision_pack(packs, "en_GB", us, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_autoptr(GBytes) broken = g_bytes_new_static("invalid", 7);
    g_assert_false(dictionary_archive_provision_pack(packs, "en_GB", broken, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_assert_true(dictionary_archive_provision_pack(packs, "en_GB", uk, &error));
    g_assert_no_error(error);
    g_assert_true(spell_pack_present(packs, "en_GB"));

    /* Preserve a custom existing US pack rather than replacing it. */
    g_assert_true(dictionary_archive_import_pack(packs, "en_US", zip, &error));
    g_autofree char *custom = g_build_filename(packs, "en_US", "accepted.txt", NULL);
    g_assert_true(g_file_set_contents(custom, "TarboEdit\n", -1, &error));
    g_assert_true(dictionary_archive_provision_pack(packs, "en_US", us, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_test(custom, G_FILE_TEST_IS_REGULAR));

    g_autoptr(GHashTable) personal = dictionary_changes_new();
    g_assert_true(dictionary_changes_set(personal, "TarboEdit", DICTIONARY_ACCEPT, &error));
    g_assert_true(dictionary_changes_save(root, "en_GB", personal, &error));
    g_assert_true(dictionary_archive_delete_pack(packs, "en_GB", &error));
    g_assert_true(dictionary_archive_delete_pack(packs, "en_US", &error));
    g_assert_true(dictionary_archive_provision_pack(packs, "en_GB", uk, &error));
    g_assert_true(dictionary_archive_provision_pack(packs, "en_US", us, &error));
    g_assert_false(spell_pack_present(packs, "en_GB"));
    g_assert_false(spell_pack_present(packs, "en_US"));
    g_autoptr(GHashTable) retained = dictionary_changes_load(root, "en_GB", NULL, &error);
    g_assert_no_error(error);
    g_assert_cmpstr(g_hash_table_lookup(retained, "TarboEdit"), ==, DICTIONARY_ACCEPT);
    cleanup(root);
}

static void test_real_bundled_packs(void)
{
    const char *directory = g_getenv("TARBOEDIT_TEST_DICTIONARY_DIR");
    if (!spell_dictionary_supported() || !directory) {
        g_test_skip("Hunspell or the bundled pack directory is unavailable.");
        return;
    }
    g_autofree char *root = temp_dir();
    static const struct { const char *id, *zip, *notice; } packs[] = {
        {"en_GB", "hunspell-en_GB-ise-2026.02.25.zip", "README_en_GB-ise.txt"},
        {"en_US", "hunspell-en_US-2026.02.25.zip", "README_en_US.txt"}
    };
    for (guint i = 0; i < G_N_ELEMENTS(packs); ++i) {
        g_autofree char *path = g_build_filename(directory, packs[i].zip, NULL);
        g_autoptr(GBytes) bytes = zip_bytes(path);
        g_autoptr(GError) error = NULL;
        g_assert_true(dictionary_archive_provision_pack(root, packs[i].id, bytes, &error));
        g_assert_no_error(error);
        g_assert_true(spell_pack_present(root, packs[i].id));
        g_autofree char *notice = g_build_filename(root, packs[i].id, packs[i].notice, NULL);
        g_assert_true(g_file_test(notice, G_FILE_TEST_IS_REGULAR));
        SpellDictionary *dictionary = spell_dictionary_open(root, packs[i].id, &error);
        g_assert_no_error(error);
        g_assert_nonnull(dictionary);
        g_assert_true(spell_dictionary_correct(dictionary, "cat"));
        g_assert_true(spell_dictionary_correct(dictionary, i == 0 ? "colour" : "color"));
        spell_dictionary_free(dictionary);
    }
    cleanup(root);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/dictionary-manager/changes", test_changes);
    g_test_add_func("/dictionary-manager/concurrent-changes", test_concurrent_changes);
    g_test_add_func("/dictionary-manager/multilingual", test_multilingual);
    g_test_add_func("/dictionary-manager/packs", test_pack);
    g_test_add_func("/dictionary-manager/prepared-import", test_prepared_import);
    g_test_add_func("/dictionary-manager/bundled-provisioning", test_bundled_provisioning);
    g_test_add_func("/dictionary-manager/real-bundled-packs", test_real_bundled_packs);
    return g_test_run();
}
