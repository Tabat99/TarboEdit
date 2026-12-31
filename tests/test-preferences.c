/* Headless regression tests for independently stored and shared preferences. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "preferences.h"
#include <glib/gstdio.h>
#include <string.h>
#ifdef G_OS_WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#endif

static void remove_test_directory(const char *directory)
{
    g_autofree char *path = g_build_filename(directory, "preferences.ini", NULL);
    g_autofree char *lock = g_build_filename(directory, "preferences.lock", NULL);
    if (g_file_test(path, G_FILE_TEST_EXISTS))
        g_assert_cmpint(g_unlink(path), ==, 0);
    if (g_file_test(lock, G_FILE_TEST_EXISTS))
        g_assert_cmpint(g_unlink(lock), ==, 0);
    g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static void save_ok(Preferences *preferences)
{
    g_autoptr(GError) error = NULL;
    g_assert_true(preferences_save(preferences, &error));
    g_assert_no_error(error);
}

static void roundtrip(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-prefs-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);

    g_autoptr(Preferences) preferences = preferences_new(dir);
    g_assert_true(preferences_appearance_enabled(preferences, "EditorOutline", TRUE));
    g_assert_false(preferences_appearance_enabled(preferences, "CustomHeader", FALSE));

    GKeyFile *keys = preferences_key_file(preferences);
    g_key_file_set_boolean(keys, "Appearance", "EditorOutline", FALSE);
    g_key_file_set_string(keys, "Appearance", "Scheme", "tarbo-dark-grey");
    g_key_file_set_boolean(keys, "General", "AllowMultipleInstances", TRUE);
    save_ok(preferences);

    g_autoptr(Preferences) loaded = preferences_new(dir);
    g_assert_false(preferences_appearance_enabled(loaded, "EditorOutline", TRUE));
    g_assert_true(g_key_file_get_boolean(preferences_key_file(loaded), "General",
                                         "AllowMultipleInstances", &error));
    g_assert_no_error(error);
    g_autofree char *scheme = g_key_file_get_string(preferences_key_file(loaded),
                                                    "Appearance", "Scheme", &error);
    g_assert_no_error(error);
    g_assert_cmpstr(scheme, ==, "tarbo-dark-grey");
    remove_test_directory(dir);
}

/* Toolbar visibility defaults to on and survives saving and restarting. */
static void toolbar_visibility(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-toolbar-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);
    const char *keys[] = {
        "ShowEditMenu", "ShowLanguagesMenu", "ShowToolsMenu",
        "ShowSpellingMenu", "ShowAppearancePicker",
    };

    g_autoptr(Preferences) preferences = preferences_new(dir);
    for (guint i = 0; i < G_N_ELEMENTS(keys); ++i) {
        g_assert_true(preferences_appearance_enabled(preferences, keys[i], TRUE));
        g_key_file_set_boolean(preferences_key_file(preferences), "Appearance", keys[i], FALSE);
    }
    save_ok(preferences);

    g_autoptr(Preferences) loaded = preferences_new(dir);
    for (guint i = 0; i < G_N_ELEMENTS(keys); ++i)
        g_assert_false(preferences_appearance_enabled(loaded, keys[i], TRUE));
    g_assert_true(preferences_appearance_enabled(loaded, "Toolbar", TRUE));

    /* Restore just the Languages controls, without restoring other menus. */
    g_key_file_set_boolean(preferences_key_file(loaded), "Appearance", keys[1], TRUE);
    save_ok(loaded);
    g_autoptr(Preferences) restored = preferences_new(dir);
    for (guint i = 0; i < G_N_ELEMENTS(keys); ++i)
        g_assert_cmpint(preferences_appearance_enabled(restored, keys[i], TRUE), ==, i == 1);

    remove_test_directory(dir);
}

static void merge_instances(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-prefs-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);
    g_autoptr(Preferences) initial = preferences_new(dir);
    GKeyFile *keys = preferences_key_file(initial);
    g_key_file_set_boolean(keys, "Appearance", "Dark", TRUE);
    g_key_file_set_string(keys, "Appearance", "Buttons", ":close");
    save_ok(initial);

    /* Both instances begin with the same saved baseline. One changes a key
     * and the other changes a different key and deletes an existing one. */
    g_autoptr(Preferences) left = preferences_new(dir);
    g_autoptr(Preferences) right = preferences_new(dir);
    g_key_file_set_boolean(preferences_key_file(left), "Appearance", "Dark", FALSE);
    save_ok(left);
    GKeyFile *right_keys = preferences_key_file(right);
    g_key_file_set_boolean(right_keys, "Appearance", "EditorOutline", FALSE);
    g_assert_true(g_key_file_remove_key(right_keys, "Appearance", "Buttons", &error));
    g_assert_no_error(error);
    save_ok(right);

    /* Saving again with the first instance must not restore the other
     * instance's deleted key or overwrite its new key. */
    g_key_file_set_boolean(preferences_key_file(left), "Appearance", "Toolbar", FALSE);
    save_ok(left);

    g_autoptr(Preferences) loaded = preferences_new(dir);
    GKeyFile *loaded_keys = preferences_key_file(loaded);
    g_assert_false(preferences_appearance_enabled(loaded, "Dark", TRUE));
    g_assert_false(preferences_appearance_enabled(loaded, "EditorOutline", TRUE));
    g_assert_false(preferences_appearance_enabled(loaded, "Toolbar", TRUE));
    g_assert_false(g_key_file_has_key(loaded_keys, "Appearance", "Buttons", NULL));
    remove_test_directory(dir);
}

static void failed_save_retry(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-prefs-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_assert_nonnull(dir);
    g_autoptr(Preferences) preferences = preferences_new(dir);
    g_key_file_set_boolean(preferences_key_file(preferences), "Appearance", "Dark", TRUE);
    save_ok(preferences);

    /* A real I/O failure must leave local changes pending for retry. */
    g_autofree char *path = g_build_filename(dir, "preferences.ini", NULL);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_mkdir(path, 0700), ==, 0);
    g_key_file_set_boolean(preferences_key_file(preferences), "Appearance", "Dark", FALSE);
    g_assert_false(preferences_save(preferences, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    g_assert_cmpint(g_rmdir(path), ==, 0);

    g_assert_true(g_file_set_contents(path, "[Appearance]\nDark=true\nToolbar=false\n", -1, &error));
    g_assert_no_error(error);
    save_ok(preferences);
    g_autoptr(Preferences) loaded = preferences_new(dir);
    g_assert_false(preferences_appearance_enabled(loaded, "Dark", TRUE));
    g_assert_false(preferences_appearance_enabled(loaded, "Toolbar", TRUE));
    remove_test_directory(dir);
}

static void assert_corrupt_backup(const char *dir, const char *invalid)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GDir) entries = g_dir_open(dir, 0, &error);
    g_assert_no_error(error);
    guint backups = 0;
    const char *name;
    while ((name = g_dir_read_name(entries))) {
        if (!g_str_has_prefix(name, "preferences.ini.corrupt-"))
            continue;
        g_autofree char *path = g_build_filename(dir, name, NULL);
        g_autofree char *contents = NULL;
        g_assert_true(g_file_get_contents(path, &contents, NULL, &error));
        g_assert_no_error(error);
        g_assert_cmpstr(contents, ==, invalid);
        g_assert_cmpint(g_unlink(path), ==, 0);
        ++backups;
    }
    g_assert_cmpuint(backups, ==, 1);
}

static void corrupt_preferences(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-prefs-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "preferences.ini", NULL);
    const char *invalid = "[Appearance]\nDark=false\nnot a key file\n";
    g_autoptr(Preferences) active = preferences_new(dir);
    g_key_file_set_boolean(preferences_key_file(active), "Appearance", "Toolbar", FALSE);
    save_ok(active);
    g_assert_true(g_file_set_contents(path, invalid, -1, &error));
    g_assert_no_error(error);
    g_key_file_set_boolean(preferences_key_file(active), "Appearance", "EditorOutline", FALSE);
    save_ok(active);
    assert_corrupt_backup(dir, invalid);
    g_autoptr(Preferences) loaded = preferences_new(dir);
    g_assert_false(preferences_appearance_enabled(loaded, "Toolbar", TRUE));
    g_assert_false(preferences_appearance_enabled(loaded, "EditorOutline", TRUE));

    /* Corruption present at startup must not leave a partial parse in use. */
    g_assert_true(g_file_set_contents(path, invalid, -1, &error));
    g_assert_no_error(error);
    g_autoptr(Preferences) fresh = preferences_new(dir);
    g_assert_true(preferences_appearance_enabled(fresh, "Dark", TRUE));
    g_key_file_set_boolean(preferences_key_file(fresh), "Appearance", "EditorOutline", FALSE);
    save_ok(fresh);
    assert_corrupt_backup(dir, invalid);
    g_autoptr(Preferences) restarted = preferences_new(dir);
    g_assert_false(preferences_appearance_enabled(restarted, "EditorOutline", TRUE));
    remove_test_directory(dir);
}

/* Oversized settings must not be parsed, overwritten or backed up as corrupt. */
static void oversized_preferences(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-prefs-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "preferences.ini", NULL);
    const gsize size = 4u * 1024 * 1024 + 1;
    g_autofree char *data = g_malloc(size);
    memset(data, 'a', size);
    g_assert_true(g_file_set_contents(path, data, size, &error));
    g_assert_no_error(error);
    g_autoptr(Preferences) preferences = preferences_new(dir);
    g_key_file_set_boolean(preferences_key_file(preferences), "Appearance", "Dark", FALSE);
    g_assert_false(preferences_save(preferences, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_error(&error);
    g_autofree char *preserved = NULL;
    gsize length;
    g_assert_true(g_file_get_contents(path, &preserved, &length, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(length, ==, size);
    g_assert_cmpint(memcmp(preserved, data, size), ==, 0);
    /* Restore a valid file and retry the same unsaved local change. */
    g_assert_true(g_file_set_contents(path, "[Appearance]\nToolbar=false\n", -1, &error));
    g_assert_no_error(error);
    save_ok(preferences);
    g_autoptr(Preferences) loaded = preferences_new(dir);
    g_assert_false(preferences_appearance_enabled(loaded, "Dark", TRUE));
    g_assert_false(preferences_appearance_enabled(loaded, "Toolbar", TRUE));
    /* Refuse a generated configuration which would be too large to reopen. */
    g_autofree char *huge = g_malloc(size + 1);
    memset(huge, 'a', size);
    huge[size] = 0;
    g_key_file_set_string(preferences_key_file(loaded), "General", "Oversized", huge);
    g_assert_false(preferences_save(loaded, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
    g_clear_error(&error);
    g_autoptr(Preferences) unchanged = preferences_new(dir);
    g_assert_false(preferences_appearance_enabled(unchanged, "Dark", TRUE));
    g_assert_false(g_key_file_has_key(preferences_key_file(unchanged), "General", "Oversized", NULL));
    remove_test_directory(dir);
}

/* Hold the same OS lock through a separate handle, then release and retry. */
static void contended_lock(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-prefs-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "preferences.lock", NULL);
    g_autoptr(Preferences) preferences = preferences_new(dir);
    g_key_file_set_boolean(preferences_key_file(preferences), "Appearance", "Dark", FALSE);
#ifdef G_OS_WIN32
    g_autofree gunichar2 *name = g_utf8_to_utf16(path, -1, NULL, NULL, &error);
    g_assert_no_error(error);
    HANDLE lock = CreateFileW((LPCWSTR)name, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    g_assert_true(lock != INVALID_HANDLE_VALUE);
    OVERLAPPED region = {0};
    g_assert_true(LockFileEx(lock, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                             0, 1, 0, &region));
#else
    int lock = g_open(path, O_CREAT | O_RDWR, 0600);
    g_assert_cmpint(lock, >=, 0);
    g_assert_cmpint(flock(lock, LOCK_EX | LOCK_NB), ==, 0);
#endif
    gint64 start = g_get_monotonic_time();
    g_assert_false(preferences_save(preferences, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT);
    g_clear_error(&error);
    gint64 elapsed = g_get_monotonic_time() - start;
    g_assert_cmpint(elapsed, >=, 900000);
    g_assert_cmpint(elapsed, <, 3 * G_TIME_SPAN_SECOND);
#ifdef G_OS_WIN32
    CloseHandle(lock);
#else
    g_assert_true(g_close(lock, &error));
    g_assert_no_error(error);
#endif
    save_ok(preferences);
    g_autoptr(Preferences) loaded = preferences_new(dir);
    g_assert_false(preferences_appearance_enabled(loaded, "Dark", TRUE));
    remove_test_directory(dir);
}

#ifndef G_OS_WIN32
static void special_preferences(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-prefs-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path = g_build_filename(dir, "preferences.ini", NULL);
    g_autofree char *lock = g_build_filename(dir, "preferences.lock", NULL);
    g_assert_cmpint(mkfifo(path, 0600), ==, 0);
    g_autoptr(Preferences) preferences = preferences_new(dir);
    g_assert_true(preferences_appearance_enabled(preferences, "Dark", TRUE));
    g_key_file_set_boolean(preferences_key_file(preferences), "Appearance", "Dark", FALSE);
    g_assert_false(preferences_save(preferences, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_clear_error(&error);
    struct stat info;
    g_assert_cmpint(g_stat(path, &info), ==, 0);
    g_assert_true(S_ISFIFO(info.st_mode));
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(g_unlink(lock), ==, 0);
    g_assert_cmpint(mkfifo(lock, 0600), ==, 0);
    g_assert_false(preferences_save(preferences, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
    g_clear_error(&error);
    g_assert_cmpint(g_stat(lock, &info), ==, 0);
    g_assert_true(S_ISFIFO(info.st_mode));
    g_assert_cmpint(g_unlink(lock), ==, 0);
    save_ok(preferences);
    remove_test_directory(dir);
}
#endif

static void recent_update(Preferences *preferences, PreferencesRecentOperation operation,
                          const char *uri)
{
    g_autoptr(GError) error = NULL;
    g_assert_true(preferences_update_recent(preferences, operation, uri, &error));
    g_assert_no_error(error);
}

static void recent_history(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-recent-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *path_a = g_build_filename(dir, "a.txt", NULL);
    g_autofree char *path_b = g_build_filename(dir, "b.txt", NULL);
    g_assert_true(g_file_set_contents(path_a, "first", -1, &error));
    g_assert_true(g_file_set_contents(path_b, "second", -1, &error));
    g_autoptr(GFile) a = g_file_new_for_path(path_a);
    g_autoptr(GFile) b = g_file_new_for_path(path_b);
    g_autofree char *uri_a = g_file_get_uri(a);
    g_autofree char *uri_b = g_file_get_uri(b);
    g_autoptr(Preferences) prefs = preferences_new(dir);

    recent_update(prefs, PREFERENCES_RECENT_ADD, uri_a);
    recent_update(prefs, PREFERENCES_RECENT_ADD, uri_b);
    recent_update(prefs, PREFERENCES_RECENT_ADD, uri_a);
    g_autoptr(GPtrArray) list = preferences_recent_files(prefs);
    g_assert_cmpuint(list->len, ==, 2);
    g_assert_cmpstr(list->pdata[0], ==, uri_a);
    g_assert_cmpstr(list->pdata[1], ==, uri_b);

    g_autoptr(Preferences) other = preferences_new(dir);
    /* Remove one item, then save an unrelated setting in a stale instance. */
    recent_update(prefs, PREFERENCES_RECENT_REMOVE, uri_a);
    g_key_file_set_boolean(preferences_key_file(other), "Appearance", "EditorOutline", FALSE);
    save_ok(other);
    g_autoptr(Preferences) reloaded = preferences_new(dir);
    g_clear_pointer(&list, g_ptr_array_unref);
    list = preferences_recent_files(reloaded);
    g_assert_cmpuint(list->len, ==, 1);
    g_assert_cmpstr(list->pdata[0], ==, uri_b);
    g_assert_false(preferences_appearance_enabled(reloaded, "EditorOutline", TRUE));

    /* Clear the list, then open a new file in the other stale instance.
     * It must not resurrect either old entry. */
    recent_update(prefs, PREFERENCES_RECENT_CLEAR, NULL);
    recent_update(other, PREFERENCES_RECENT_ADD, "file:///new.txt");
    g_clear_pointer(&list, g_ptr_array_unref);
    list = preferences_recent_files(other);
    g_assert_cmpuint(list->len, ==, 1);
    g_assert_cmpstr(list->pdata[0], ==, "file:///new.txt");

    /* Clearing from a stale menu still clears the latest persisted list. */
    recent_update(prefs, PREFERENCES_RECENT_CLEAR, NULL);
    g_clear_pointer(&reloaded, preferences_free);
    reloaded = preferences_new(dir);
    g_clear_pointer(&list, g_ptr_array_unref);
    list = preferences_recent_files(reloaded);
    g_assert_cmpuint(list->len, ==, 0);

    /* Neither remove operation touched the original files. */
    g_autofree char *contents_a = NULL;
    g_autofree char *contents_b = NULL;
    g_assert_true(g_file_get_contents(path_a, &contents_a, NULL, &error));
    g_assert_true(g_file_get_contents(path_b, &contents_b, NULL, &error));
    g_assert_no_error(error);
    g_assert_cmpstr(contents_a, ==, "first");
    g_assert_cmpstr(contents_b, ==, "second");
    g_assert_cmpint(g_unlink(path_a), ==, 0);
    g_assert_cmpint(g_unlink(path_b), ==, 0);
    remove_test_directory(dir);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/preferences/roundtrip", roundtrip);
    g_test_add_func("/preferences/toolbar-visibility", toolbar_visibility);
    g_test_add_func("/preferences/recent-history", recent_history);
    g_test_add_func("/preferences/merge-instances", merge_instances);
    g_test_add_func("/preferences/failed-save-retry", failed_save_retry);
    g_test_add_func("/preferences/corrupt-file", corrupt_preferences);
    g_test_add_func("/preferences/oversized-file", oversized_preferences);
    g_test_add_func("/preferences/contended-lock", contended_lock);
#ifndef G_OS_WIN32
    g_test_add_func("/preferences/special-files", special_preferences);
#endif
    return g_test_run();
}
