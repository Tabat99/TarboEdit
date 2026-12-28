/*
 * Per-instance preference storage and coordinated saving. No GTK dependency.
 */
#ifndef TARBOEDIT_PREFERENCES_H
#define TARBOEDIT_PREFERENCES_H

#include <gio/gio.h>

typedef struct _Preferences Preferences;

/* Load preferences.ini and record the starting revision of the key values. */
Preferences *preferences_new(const char *config_dir);
void preferences_free(Preferences *preferences);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(Preferences, preferences_free)

/* Borrow the editable key file; it remains owned by Preferences. */
GKeyFile *preferences_key_file(Preferences *preferences);

/* Read an appearance flag, using the supplied default for an absent key. */
gboolean preferences_appearance_enabled(Preferences *preferences, const char *key,
                                        gboolean fallback);

/* Recent files are URI strings only; never operate on the referenced files.
 * Update the latest persisted list while holding the preferences lock. */
typedef enum {
    PREFERENCES_RECENT_ADD,
    PREFERENCES_RECENT_REMOVE,
    PREFERENCES_RECENT_CLEAR
} PreferencesRecentOperation;
GPtrArray *preferences_recent_files(Preferences *preferences);
gboolean preferences_update_recent(Preferences *preferences, PreferencesRecentOperation operation,
                                   const char *uri, GError **error);

/* Merge changes with the latest shared settings and save under a process lock.
 * On failure, preserve the previous saved snapshot and return the error. */
gboolean preferences_save(Preferences *preferences, GError **error);

#endif
