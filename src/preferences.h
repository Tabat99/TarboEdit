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

/* Merge changes with the latest shared settings and save under a process lock.
 * On failure, preserve the previous saved snapshot and return the error. */
gboolean preferences_save(Preferences *preferences, GError **error);

#endif
