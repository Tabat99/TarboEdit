#ifndef TARBOEDIT_DICTIONARY_LOCK_H
#define TARBOEDIT_DICTIONARY_LOCK_H
#include <gio/gio.h>

/* Persistent lock file; the OS releases the lock on close or process exit.
 * Never unlink the lock while another instance may have it open. */
typedef struct DictionaryLock DictionaryLock;
DictionaryLock *dictionary_lock_acquire(const char *root, const char *name, GError **error);
void dictionary_lock_release(DictionaryLock *lock);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(DictionaryLock, dictionary_lock_release)
#endif
