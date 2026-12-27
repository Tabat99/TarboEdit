#ifndef TARBOEDIT_DICTIONARY_ARCHIVE_H
#define TARBOEDIT_DICTIONARY_ARCHIVE_H
#include <gio/gio.h>
/* Prepare a validated immutable staging snapshot before any replacement prompt.
 * A ZIP must contain exactly one supported dictionary language. */
typedef struct DictionaryPackImport DictionaryPackImport;
DictionaryPackImport *dictionary_archive_prepare_pack(const char *root, const char *zip, GError **error);
const char *dictionary_archive_prepared_language(const DictionaryPackImport *pack);
gboolean dictionary_archive_pack_has_files(const char *root, const char *id, gboolean *has_files, GError **error);
gboolean dictionary_archive_commit_pack(DictionaryPackImport *pack, gboolean allow_replace, GError **error);
void dictionary_archive_prepared_free(DictionaryPackImport *pack);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(DictionaryPackImport, dictionary_archive_prepared_free)

/* Explicit-language convenience entry point for non-interactive callers. */
gboolean dictionary_archive_import_pack(const char *root, const char *id, const char *zip, GError **error);
/* Install a bundled ZIP only once per user; never replace an existing pack. */
gboolean dictionary_archive_provision_pack(const char *root, const char *id,
                                           GBytes *zip, GError **error);
gboolean dictionary_archive_export_pack(const char *root, const char *id, const char *zip, GError **error);
gboolean dictionary_archive_delete_pack(const char *root, const char *id, GError **error);
GHashTable *dictionary_archive_import_changes(const char *id, const char *zip, GError **error);
gboolean dictionary_archive_export_changes(const char *id, GHashTable *rules, const char *zip, GError **error);
#endif
