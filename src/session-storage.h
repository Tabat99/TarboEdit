/* Session storage primitives shared by the coordinator and headless tests. */
#ifndef TARBOEDIT_SESSION_STORAGE_H
#define TARBOEDIT_SESSION_STORAGE_H

#include "textfile.h"

#define SESSION_TAB_LIMIT 256
#define RECOVERY_TEXT_LIMIT ((gsize)64 * 1024 * 1024)
#define SESSION_STORAGE_LIMIT (2 * RECOVERY_TEXT_LIMIT + TEXTFILE_LIMIT)
#define PREVIOUS_SESSION "previous-session.ini"
#define RECOVERY_SESSION "recovery-session.ini"
#define RECOVERY_PREFIX "recovery-session-"

char *session_storage_instance_name(void);
char *session_storage_find_abandoned(const char *config_dir, const char *recovery_name);
gboolean session_storage_save(GKeyFile *session, GFile *file, GCancellable *cancel, GError **error);
/* Reject malformed decoded edits or snapshots over the per-tab/aggregate budget. */
gboolean session_storage_edits_within_limit(GKeyFile *session, gsize per_tab, gsize total);
GKeyFile *session_storage_read(const char *config_dir, const char *name);

#endif
