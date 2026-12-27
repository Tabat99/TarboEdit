/* GTK-independent session filenames, checkpoint discovery and storage. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "session-storage.h"
#include "bounded-file.h"
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <errno.h>
#include <string.h>
#ifdef G_OS_WIN32
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

/* Give each process its own checkpoint filename, including single-instance launches. */
char *session_storage_instance_name(void)
{
#ifdef G_OS_WIN32
    guint32 pid = GetCurrentProcessId();
#else
    guint32 pid = (guint32)getpid();
#endif
    return g_strdup_printf(RECOVERY_PREFIX "%u.ini", pid);
}

/* Skip checkpoints still owned by a live process. */
static gboolean recovery_owner_alive(guint32 pid)
{
#ifdef G_OS_WIN32
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process)
        return GetLastError() != ERROR_INVALID_PARAMETER;
    DWORD result = WaitForSingleObject(process, 0);
    CloseHandle(process);
    return result != WAIT_OBJECT_0;
#else
    return pid <= G_MAXINT && (kill((pid_t)pid, 0) == 0 || errno != ESRCH);
#endif
}

/* Choose the newest abandoned checkpoint or the legacy single-window file. */
char *session_storage_find_abandoned(const char *config_dir, const char *recovery_name)
{
    g_autoptr(GDir) dir = g_dir_open(config_dir, 0, NULL);
    const char *name;
    char *best = NULL;
    GStatBuf newest = {0};
    while (dir && (name = g_dir_read_name(dir))) {
        if (g_str_has_prefix(name, RECOVERY_PREFIX)) {
            const char *digits = name + strlen(RECOVERY_PREFIX);
            char *end;
            guint64 pid = g_ascii_strtoull(digits, &end, 10);
            if (!g_ascii_isdigit(*digits) || !pid || pid > G_MAXUINT32 ||
                !g_str_equal(end, ".ini") ||
                (!g_str_equal(name, recovery_name) && recovery_owner_alive(pid)))
                continue;
        } else if (!g_str_equal(name, RECOVERY_SESSION)) {
            continue;
        }
        g_autofree char *path = g_build_filename(config_dir, name, NULL);
        GStatBuf metadata;
        if (g_stat(path, &metadata) == 0 && S_ISREG(metadata.st_mode) &&
            (!best || metadata.st_mtime > newest.st_mtime)) {
            g_autoptr(GKeyFile) candidate = session_storage_read(config_dir, name);
            if (!candidate || g_key_file_get_integer(candidate, "Session", "Count", NULL) <= 0)
                continue;
            gboolean restorable = FALSE;
            int count = CLAMP(g_key_file_get_integer(candidate, "Session", "Count", NULL), 0, SESSION_TAB_LIMIT);
            for (int i = 0; i < count && !restorable; ++i) {
                g_autofree char *group = g_strdup_printf("Tab %d", i);
                g_autofree char *uri = g_key_file_get_string(candidate, group, "File", NULL);
                g_autofree char *edits = g_key_file_get_string(candidate, group, "Edits", NULL);
                restorable = (uri && *uri) || (edits && strlen(edits) <= TEXTFILE_LIMIT &&
                    g_utf8_validate(edits, -1, NULL));
            }
            if (!restorable)
                continue;
            g_free(best);
            best = g_strdup(name);
            newest = metadata;
        }
    }
    return best;
}

/* Serialize and atomically write a private session file. */
gboolean session_storage_save(GKeyFile *session, GFile *file, GCancellable *cancel, GError **error)
{
    gsize size;
    g_autofree char *data = g_key_file_to_data(session, &size, NULL);
    if (size > SESSION_STORAGE_LIMIT) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The session exceeds the recovery file size limit.");
        return FALSE;
    }
    return g_file_replace_contents(file, data, size, NULL, FALSE,
        G_FILE_CREATE_PRIVATE | G_FILE_CREATE_REPLACE_DESTINATION, NULL, cancel, error);
}

/* Validate the decoded budget as well as the serialized file size. A damaged
 * or externally edited checkpoint must not create an unbounded set of tabs. */
gboolean session_storage_edits_within_limit(GKeyFile *session, gsize per_tab, gsize total)
{
    int count = g_key_file_get_integer(session, "Session", "Count", NULL);
    if (count < 0 || count > SESSION_TAB_LIMIT)
        return FALSE;
    for (int i = 0; i < count; ++i) {
        g_autofree char *group = g_strdup_printf("Tab %d", i);
        if (!g_key_file_has_key(session, group, "Edits", NULL))
            continue;
        g_autoptr(GError) error = NULL;
        g_autofree char *edits = g_key_file_get_string(session, group, "Edits", &error);
        if (!edits || error || !g_utf8_validate(edits, -1, NULL))
            return FALSE;
        gsize size = strlen(edits);
        if (size > per_tab || size > total)
            return FALSE;
        total -= size;
    }
    return TRUE;
}

/* Read session metadata and reject files larger than the checkpoint format can produce. */
GKeyFile *session_storage_read(const char *config_dir, const char *name)
{
    g_autofree char *path = g_build_filename(config_dir, name, NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    gsize length;
    g_autofree char *contents = bounded_file_read(file, SESSION_STORAGE_LIMIT, &length,
                                                  NULL, NULL, NULL);
    if (!contents || !g_utf8_validate(contents, length, NULL))
        return NULL;
    g_autoptr(GKeyFile) session = g_key_file_new();
    if (!g_key_file_load_from_data(session, contents, length, G_KEY_FILE_NONE, NULL))
        return NULL;
    g_clear_pointer(&contents, g_free);
    if (!session_storage_edits_within_limit(session, TEXTFILE_LIMIT, RECOVERY_TEXT_LIMIT))
        return NULL;
    return g_steal_pointer(&session);
}
