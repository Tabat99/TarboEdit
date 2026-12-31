/* Headless regression tests for the session/checkpoint storage format. */
#include "session-storage.h"
#include <glib/gstdio.h>

static void storage_roundtrip(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-session-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);
    g_autofree char *path = g_build_filename(dir, PREVIOUS_SESSION, NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GKeyFile) snapshot = g_key_file_new();
    const char *edits = "  unsaved \\ text\nnext line\t\xc3\xa9\n";

    g_assert_null(session_storage_read(dir, PREVIOUS_SESSION));
    g_key_file_set_integer(snapshot, "Session", "Count", 1);
    g_key_file_set_integer(snapshot, "Session", "Active", 0);
    g_key_file_set_boolean(snapshot, "Session", "OmittedEdits", TRUE);
    g_key_file_set_string(snapshot, "Tab 0", "Edits", edits);
    g_key_file_set_string(snapshot, "Tab 0", "ETag", "original-revision");
    g_key_file_set_integer(snapshot, "Tab 0", "Encoding", TEXT_UTF8_BOM);
    g_assert_true(session_storage_save(snapshot, file, NULL, &error));
    g_assert_no_error(error);

    g_autoptr(GKeyFile) loaded = session_storage_read(dir, PREVIOUS_SESSION);
    g_assert_nonnull(loaded);
    g_assert_cmpint(g_key_file_get_integer(loaded, "Session", "Count", NULL), ==, 1);
    g_assert_cmpint(g_key_file_get_integer(loaded, "Session", "Active", NULL), ==, 0);
    g_assert_true(g_key_file_get_boolean(loaded, "Session", "OmittedEdits", NULL));
    g_autofree char *text = g_key_file_get_string(loaded, "Tab 0", "Edits", NULL);
    g_assert_cmpstr(text, ==, edits);
    g_autofree char *etag = g_key_file_get_string(loaded, "Tab 0", "ETag", NULL);
    g_assert_cmpstr(etag, ==, "original-revision");
    g_assert_cmpint(g_key_file_get_integer(loaded, "Tab 0", "Encoding", NULL), ==, TEXT_UTF8_BOM);

    /* An already cancelled write must not replace the saved checkpoint. */
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    g_key_file_set_integer(snapshot, "Session", "Count", 2);
    g_assert_false(session_storage_save(snapshot, file, cancel, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_clear_error(&error);
    g_autoptr(GKeyFile) preserved = session_storage_read(dir, PREVIOUS_SESSION);
    g_assert_nonnull(preserved);
    g_assert_cmpint(g_key_file_get_integer(preserved, "Session", "Count", NULL), ==, 1);

    g_assert_true(g_file_set_contents(path, "not a key file", -1, &error));
    g_assert_no_error(error);
    g_assert_null(session_storage_read(dir, PREVIOUS_SESSION));
    g_assert_cmpint(g_unlink(path), ==, 0);

    /* A directory cannot masquerade as a session file. */
    g_assert_cmpint(g_mkdir(path, 0700), ==, 0);
    g_assert_null(session_storage_read(dir, PREVIOUS_SESSION));
    g_assert_cmpint(g_rmdir(path), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void checkpoint_discovery(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-discovery-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);
    g_autofree char *own = session_storage_instance_name();
    g_assert_true(g_str_has_prefix(own, RECOVERY_PREFIX));
    g_assert_true(g_str_has_suffix(own, ".ini"));
    g_autofree char *live = g_build_filename(dir, own, NULL);
    g_autofree char *legacy = g_build_filename(dir, RECOVERY_SESSION, NULL);
    g_autofree char *invalid = g_build_filename(dir, "recovery-session-invalid.ini", NULL);
    g_autofree char *stage = g_build_filename(dir, ".recovery-staged", NULL);
    g_autofree char *folder = g_build_filename(dir, "recovery-session-4294967295.ini", NULL);

    g_assert_true(g_file_set_contents(live, "[Session]\nCount=1\n[Tab 0]\nEdits=live\n", -1, &error));
    g_assert_true(g_file_set_contents(invalid, "", 0, &error));
    g_assert_true(g_file_set_contents(stage, "", 0, &error));
    g_assert_no_error(error);
    g_assert_cmpint(g_mkdir(folder, 0700), ==, 0);

    /* This process is alive: a different instance must skip its file. */
    g_assert_null(session_storage_find_abandoned(dir, "different-instance.ini"));
    g_autofree char *found = session_storage_find_abandoned(dir, own);
    g_assert_cmpstr(found, ==, own);

    /* Old single-window checkpoints remain supported. */
    g_assert_true(g_file_set_contents(legacy, "[Session]\nCount=1\n[Tab 0]\nEdits=legacy\n", -1, &error));
    g_assert_no_error(error);
    g_clear_pointer(&found, g_free);
    found = session_storage_find_abandoned(dir, "different-instance.ini");
    g_assert_cmpstr(found, ==, RECOVERY_SESSION);

    /* A newer valid checkpoint wins, but a corrupt or structurally empty
     * checkpoint must not hide the older usable document. */
    g_usleep(2100000);
    g_assert_true(g_file_set_contents(live, "[Session]\nCount=1\n[Tab 0]\nEdits=new\n", -1, &error));
    g_assert_no_error(error);
    g_clear_pointer(&found, g_free);
    found = session_storage_find_abandoned(dir, own);
    g_assert_cmpstr(found, ==, own);
    const char *bad[] = {"not an ini file", "[Session]\nCount=0\n", "[Session]\nCount=1\n",
        "[Session]\nCount=257\n[Tab 0]\nEdits=too many tabs\n",
        "[Session]\nCount=1\n[Tab 0]\nEdits=bad\\q\n"};
    for (guint i = 0; i < G_N_ELEMENTS(bad); ++i) {
        g_assert_true(g_file_set_contents(live, bad[i], -1, &error));
        g_assert_no_error(error);
        g_clear_pointer(&found, g_free);
        found = session_storage_find_abandoned(dir, own);
        g_assert_cmpstr(found, ==, RECOVERY_SESSION);
        g_assert_true(g_file_test(live, G_FILE_TEST_EXISTS));
    }

    g_assert_cmpint(g_unlink(legacy), ==, 0);
    g_assert_cmpint(g_unlink(live), ==, 0);
    g_assert_cmpint(g_unlink(invalid), ==, 0);
    g_assert_cmpint(g_unlink(stage), ==, 0);
    g_assert_cmpint(g_rmdir(folder), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

static void decoded_budget(void)
{
    g_autoptr(GKeyFile) session = g_key_file_new();
    g_key_file_set_integer(session, "Session", "Count", 3);
    g_key_file_set_string(session, "Tab 0", "Edits", "a\n");
    g_key_file_set_string(session, "Tab 1", "Edits", "é");
    g_key_file_set_string(session, "Tab 2", "Edits", "");
    g_assert_true(session_storage_edits_within_limit(session, 2, 4));
    g_assert_false(session_storage_edits_within_limit(session, 1, 4));
    g_assert_false(session_storage_edits_within_limit(session, 2, 3));
    g_key_file_set_integer(session, "Session", "Count", SESSION_TAB_LIMIT + 1);
    g_assert_false(session_storage_edits_within_limit(session, 2, 4));
    g_key_file_set_integer(session, "Session", "Count", 3);
    g_key_file_set_value(session, "Tab 2", "Edits", "bad\\q");
    g_assert_false(session_storage_edits_within_limit(session, 32, 64));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/session-storage/roundtrip", storage_roundtrip);
    g_test_add_func("/session-storage/discovery", checkpoint_discovery);
    g_test_add_func("/session-storage/decoded-budget", decoded_budget);
    return g_test_run();
}
