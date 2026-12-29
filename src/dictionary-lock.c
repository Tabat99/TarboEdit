/* Shared, time-bounded interprocess locking for dictionary transactions. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "dictionary-lock.h"
#include <glib/gstdio.h>
#include <errno.h>
#ifdef G_OS_WIN32
#include <windows.h>
typedef HANDLE NativeLock;
#define INVALID_NATIVE_LOCK INVALID_HANDLE_VALUE
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
typedef int NativeLock;
#define INVALID_NATIVE_LOCK (-1)
#endif
#define LOCK_TIMEOUT_US G_TIME_SPAN_SECOND
#define LOCK_POLL_US 25000
struct DictionaryLock { NativeLock handle; };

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

static NativeLock lock_native(const char *path, GError **error)
{
    gint64 deadline = g_get_monotonic_time() + LOCK_TIMEOUT_US;
#ifdef G_OS_WIN32
    g_autofree gunichar2 *name = g_utf8_to_utf16(path, -1, NULL, NULL, error);
    if (!name)
        return INVALID_NATIVE_LOCK;
    HANDLE lock = CreateFileW((LPCWSTR)name, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (lock == INVALID_NATIVE_LOCK)
        goto failed;
    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileType(lock) != FILE_TYPE_DISK || !GetFileInformationByHandle(lock, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        CloseHandle(lock);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "The dictionary lock must be a regular file.");
        return INVALID_NATIVE_LOCK;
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
                    "Could not open the dictionary lock: %s", g_strerror(errno));
        return INVALID_NATIVE_LOCK;
    }
    struct stat info;
    if (fstat(lock, &info) != 0 || !S_ISREG(info.st_mode)) {
        g_close(lock, NULL);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "The dictionary lock must be a regular file.");
        return INVALID_NATIVE_LOCK;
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
                        "Another instance is using the dictionary files. Try again.");
    return INVALID_NATIVE_LOCK;

failed:
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                        "Could not lock the dictionary files.");
    return INVALID_NATIVE_LOCK;
}

/* Closing the handle releases the operating system lock, including after a crash. */
static void unlock_native(NativeLock lock)
{
#ifdef G_OS_WIN32
    CloseHandle(lock);
#else
    g_close(lock, NULL);
#endif
}

DictionaryLock *dictionary_lock_acquire(const char *root, const char *name, GError **error)
{
    if (g_mkdir_with_parents(root, 0700) != 0) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                    "Could not create dictionary folder: %s", g_strerror(errno));
        return NULL;
    }
    g_autofree char *path = g_build_filename(root, name, NULL);
    NativeLock handle = lock_native(path, error);
    if (handle == INVALID_NATIVE_LOCK)
        return NULL;
    DictionaryLock *lock = g_new0(DictionaryLock, 1);
    lock->handle = handle;
    return lock;
}

void dictionary_lock_release(DictionaryLock *lock)
{
    if (lock) {
        unlock_native(lock->handle);
        g_free(lock);
    }
}
