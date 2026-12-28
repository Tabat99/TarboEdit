/*
 * Per-instance preference storage and shared on-disk synchronisation.
 * The editor owns a Preferences object; callers may edit its borrowed
 * GKeyFile. Saving merges only this instance's changed keys under a lock.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "preferences.h"
#include "bounded-file.h"
#include <glib/gstdio.h>
#include <errno.h>

#ifdef G_OS_WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#endif

#define PREFERENCES_LIMIT (4u * 1024 * 1024)
#define LOCK_TIMEOUT_US G_TIME_SPAN_SECOND
#define LOCK_POLL_US 25000

struct _Preferences {
    char *path;
    char *lock_path;
    GKeyFile *current;
    GKeyFile *saved;
};

/* Capture the current key values as this instance's last saved baseline. */
static void snapshot_preferences(Preferences *preferences)
{
    gsize length;
    g_autofree char *snapshot = g_key_file_to_data(preferences->current, &length, NULL);
    g_clear_pointer(&preferences->saved, g_key_file_unref);
    preferences->saved = g_key_file_new();
    g_key_file_load_from_data(preferences->saved, snapshot, length, G_KEY_FILE_NONE, NULL);
}

/* Missing or unreadable settings start with the same defaults as before. */
Preferences *preferences_new(const char *config_dir)
{
    Preferences *preferences = g_new0(Preferences, 1);
    preferences->path = g_build_filename(config_dir, "preferences.ini", NULL);
    preferences->lock_path = g_build_filename(config_dir, "preferences.lock", NULL);
    preferences->current = g_key_file_new();
    g_autoptr(GFile) file = g_file_new_for_path(preferences->path);
    gsize length;
    g_autofree char *contents = bounded_file_read(file, PREFERENCES_LIMIT, &length, NULL, NULL, NULL);
    if (!contents || !g_utf8_validate(contents, length, NULL) ||
        !g_key_file_load_from_data(preferences->current, contents, length, G_KEY_FILE_NONE, NULL)) {
        g_clear_pointer(&preferences->current, g_key_file_unref);
        preferences->current = g_key_file_new();
    }
    snapshot_preferences(preferences);
    return preferences;
}

void preferences_free(Preferences *preferences)
{
    if (!preferences)
        return;
    g_key_file_unref(preferences->current);
    g_key_file_unref(preferences->saved);
    g_free(preferences->path);
    g_free(preferences->lock_path);
    g_free(preferences);
}

GKeyFile *preferences_key_file(Preferences *preferences)
{
    return preferences->current;
}

gboolean preferences_appearance_enabled(Preferences *preferences, const char *key,
                                        gboolean fallback)
{
    if (!g_key_file_has_key(preferences->current, "Appearance", key, NULL))
        return fallback;
    return g_key_file_get_boolean(preferences->current, "Appearance", key, NULL);
}

/* Apply only this instance's changed keys to the latest shared settings. */
static void merge_preferences(GKeyFile *latest, GKeyFile *current, GKeyFile *saved)
{
    g_auto(GStrv) groups = g_key_file_get_groups(current, NULL);
    for (guint i = 0; groups[i]; ++i) {
        g_auto(GStrv) keys = g_key_file_get_keys(current, groups[i], NULL, NULL);
        for (guint j = 0; keys && keys[j]; ++j) {
            g_autofree char *now = g_key_file_get_value(current, groups[i], keys[j], NULL);
            g_autofree char *before = g_key_file_get_value(saved, groups[i], keys[j], NULL);
            if (g_strcmp0(now, before) != 0)
                g_key_file_set_value(latest, groups[i], keys[j], now);
        }
    }
    g_auto(GStrv) old_groups = g_key_file_get_groups(saved, NULL);
    for (guint i = 0; old_groups[i]; ++i) {
        g_auto(GStrv) keys = g_key_file_get_keys(saved, old_groups[i], NULL, NULL);
        for (guint j = 0; keys && keys[j]; ++j) {
            if (!g_key_file_has_key(current, old_groups[i], keys[j], NULL))
                g_key_file_remove_key(latest, old_groups[i], keys[j], NULL);
        }
    }
}

/* Lock the shared preferences across processes for a read/merge/write transaction. */
#ifdef G_OS_WIN32
typedef HANDLE PreferencesLock;
#define INVALID_PREFERENCES_LOCK INVALID_HANDLE_VALUE
#else
typedef int PreferencesLock;
#define INVALID_PREFERENCES_LOCK (-1)
#endif

/* Poll a non-blocking lock only until the deadline. A stalled instance must
 * not freeze the editor indefinitely. The lock file is never replaced. */
static gboolean wait_for_lock(gint64 deadline)
{
    gint64 remaining = deadline - g_get_monotonic_time();
    if (remaining <= 0)
        return FALSE;
    g_usleep((gulong)MIN(remaining, LOCK_POLL_US));
    return g_get_monotonic_time() < deadline;
}

static PreferencesLock lock_preferences(const char *path, GError **error)
{
    gint64 deadline = g_get_monotonic_time() + LOCK_TIMEOUT_US;
#ifdef G_OS_WIN32
    g_autofree gunichar2 *name = g_utf8_to_utf16(path, -1, NULL, NULL, error);
    if (!name)
        return INVALID_PREFERENCES_LOCK;
    HANDLE lock = CreateFileW((LPCWSTR)name, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (lock == INVALID_PREFERENCES_LOCK)
        goto failed;
    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileType(lock) != FILE_TYPE_DISK || !GetFileInformationByHandle(lock, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        CloseHandle(lock);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "The preference lock must be a regular file.");
        return INVALID_PREFERENCES_LOCK;
    }
    for (;;) {
        OVERLAPPED region = {0};
        if (LockFileEx(lock, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &region))
            return lock;
        if (GetLastError() != ERROR_LOCK_VIOLATION) {
            CloseHandle(lock);
            goto failed;
        }
        if (!wait_for_lock(deadline))
            break;
    }
    CloseHandle(lock);
#else
    int flags = O_CREAT | O_RDWR | O_NONBLOCK;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int lock = g_open(path, flags, 0600);
    if (lock < 0) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                    "Could not open the preference lock: %s", g_strerror(errno));
        return INVALID_PREFERENCES_LOCK;
    }
    struct stat info;
    if (fstat(lock, &info) != 0 || !S_ISREG(info.st_mode)) {
        g_close(lock, NULL);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "The preference lock must be a regular file.");
        return INVALID_PREFERENCES_LOCK;
    }
    for (;;) {
        if (flock(lock, LOCK_EX | LOCK_NB) == 0)
            return lock;
        if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) {
            g_close(lock, NULL);
            goto failed;
        }
        if (!wait_for_lock(deadline))
            break;
    }
    g_close(lock, NULL);
#endif
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
                        "Another instance is using the preference file. Try saving again.");
    return INVALID_PREFERENCES_LOCK;

failed:
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                        "Could not lock the preference file.");
    return INVALID_PREFERENCES_LOCK;
}

/* Closing the handle releases the operating system lock, including after a crash. */
static void unlock_preferences(PreferencesLock lock)
{
#ifdef G_OS_WIN32
    CloseHandle(lock);
#else
    g_close(lock, NULL);
#endif
}

/* Preserve the exact corrupt bytes in a uniquely named private backup. */
static gboolean backup_corrupt_preferences(Preferences *preferences, const char *contents,
                                            gsize length, GError **error)
{
    g_autofree char *uuid = g_uuid_string_random();
    g_autofree char *path = g_strdup_printf("%s.corrupt-%s.bak", preferences->path, uuid);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GFileOutputStream) stream = g_file_create(file, G_FILE_CREATE_PRIVATE, NULL, error);
    if (!stream)
        return FALSE;
    gboolean written = g_output_stream_write_all(G_OUTPUT_STREAM(stream), contents, length,
                                                  NULL, NULL, error);
    gboolean closed = g_output_stream_close(G_OUTPUT_STREAM(stream), NULL, written ? error : NULL);
    if (!written || !closed) {
        g_file_delete(file, NULL, NULL);
        return FALSE;
    }
    g_message("Preserved corrupt preferences in %s", path);
    return TRUE;
}

#define RECENT_FILE_LIMIT 10

/* A bounded, unique, newest-first list. Removing a URI preserves all other
 * entries, and clearing the list needs no filesystem access to their targets. */
static GPtrArray *recent_file_list(GKeyFile *keys, const char *prepend, const char *remove)
{
    g_auto(GStrv) saved = g_key_file_get_string_list(keys, "Files", "Recent", NULL, NULL);
    GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
    if (prepend && *prepend)
        g_ptr_array_add(files, g_strdup(prepend));
    for (guint i = 0; saved && saved[i] && files->len < RECENT_FILE_LIMIT; ++i) {
        if (*saved[i] && g_strcmp0(saved[i], remove) != 0 &&
            !g_ptr_array_find_with_equal_func(files, saved[i], g_str_equal, NULL))
            g_ptr_array_add(files, g_strdup(saved[i]));
    }
    return files;
}

GPtrArray *preferences_recent_files(Preferences *preferences)
{
    return recent_file_list(preferences->current, NULL, NULL);
}

static void update_recent_list(GKeyFile *keys, PreferencesRecentOperation operation, const char *uri)
{
    g_autoptr(GPtrArray) files = operation == PREFERENCES_RECENT_CLEAR ?
        g_ptr_array_new_with_free_func(g_free) :
        recent_file_list(keys, operation == PREFERENCES_RECENT_ADD ? uri : NULL,
                         operation == PREFERENCES_RECENT_REMOVE ? uri : NULL);
    if (files->len)
        g_key_file_set_string_list(keys, "Files", "Recent",
                                   (const char *const *)files->pdata, files->len);
    else
        g_key_file_remove_key(keys, "Files", "Recent", NULL);
}

/* Sync just the recent key; keep unrelated local edits and their merge baseline. */
static void sync_recent_list(GKeyFile *current, GKeyFile *latest)
{
    g_autofree char *value = g_key_file_get_value(latest, "Files", "Recent", NULL);
    if (value)
        g_key_file_set_value(current, "Files", "Recent", value);
    else
        g_key_file_remove_key(current, "Files", "Recent", NULL);
}

/* Merge preferences with the latest disk revision and retry on a concurrent save. */
static gboolean save_preferences(Preferences *preferences, gboolean update_recent,
                                 PreferencesRecentOperation operation, const char *uri, GError **error)
{
    PreferencesLock lock = lock_preferences(preferences->lock_path, error);
    if (lock == INVALID_PREFERENCES_LOCK)
        return FALSE;
    g_autoptr(GFile) file = g_file_new_for_path(preferences->path);
    g_autoptr(GError) failure = NULL;
    for (guint attempt = 0; attempt < 3; ++attempt) {
        g_clear_error(&failure);
        g_autoptr(GKeyFile) latest = g_key_file_new();
        g_autofree char *etag = NULL;
        gsize length;
        g_autofree char *contents = bounded_file_read(file, PREFERENCES_LIMIT, &length, &etag, NULL, &failure);
        if (contents) {
            if (!etag || !*etag) {
                g_set_error_literal(&failure, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                                    "Could not verify the existing preference file.");
                break;
            }
            if (!g_utf8_validate(contents, length, NULL) ||
                !g_key_file_load_from_data(latest, contents, length, G_KEY_FILE_KEEP_COMMENTS, &failure)) {
                g_clear_error(&failure);
                if (!backup_corrupt_preferences(preferences, contents, length, &failure))
                    break;
                /* Start from the last known valid local settings, not a partial parse. */
                g_clear_pointer(&latest, g_key_file_unref);
                latest = g_key_file_new();
                gsize saved_length;
                g_autofree char *saved = g_key_file_to_data(preferences->saved, &saved_length, NULL);
                if (!g_key_file_load_from_data(latest, saved, saved_length, G_KEY_FILE_NONE, &failure))
                    break;
            }
        } else if (!g_error_matches(failure, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
            break;
        } else {
            g_clear_error(&failure);
        }
        merge_preferences(latest, preferences->current, preferences->saved);
        if (update_recent)
            update_recent_list(latest, operation, uri);
        g_autofree char *data = g_key_file_to_data(latest, &length, NULL);
        if (length > PREFERENCES_LIMIT) {
            g_set_error_literal(&failure, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                                "The preference file exceeds 4 MiB.");
            break;
        }
        if (g_file_replace_contents(file, data, length, etag, FALSE, G_FILE_CREATE_PRIVATE,
                                    NULL, NULL, &failure)) {
            if (update_recent)
                sync_recent_list(preferences->current, latest);
            snapshot_preferences(preferences);
            unlock_preferences(lock);
            return TRUE;
        }
        if (!g_error_matches(failure, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG))
            break;
    }
    unlock_preferences(lock);
    if (failure)
        g_propagate_error(error, g_steal_pointer(&failure));
    else
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not save preferences.");
    return FALSE;
}

gboolean preferences_save(Preferences *preferences, GError **error)
{
    return save_preferences(preferences, FALSE, PREFERENCES_RECENT_CLEAR, NULL, error);
}

gboolean preferences_update_recent(Preferences *preferences, PreferencesRecentOperation operation,
                                   const char *uri, GError **error)
{
    g_return_val_if_fail(operation == PREFERENCES_RECENT_CLEAR ||
                         ((operation == PREFERENCES_RECENT_ADD || operation == PREFERENCES_RECENT_REMOVE) &&
                          uri && *uri), FALSE);
    return save_preferences(preferences, TRUE, operation, uri, error);
}
