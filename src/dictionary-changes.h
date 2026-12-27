/* Per-language user rules, deliberately independent of the installed pack. */
#ifndef TARBOEDIT_DICTIONARY_CHANGES_H
#define TARBOEDIT_DICTIONARY_CHANGES_H
#include <gio/gio.h>

#define DICTIONARY_RULE_LIMIT 5000
#define DICTIONARY_RULE_BYTES (1024 * 1024)
#define DICTIONARY_ACCEPT "accept"
#define DICTIONARY_REJECT "reject"
#define DICTIONARY_REPLACE "replace:"
GHashTable *dictionary_changes_new(void);
GHashTable *dictionary_changes_copy(GHashTable *rules);
gboolean dictionary_changes_set(GHashTable *rules, const char *word, const char *rule, GError **error);
GHashTable *dictionary_changes_load(const char *config, const char *id, GKeyFile *legacy, GError **error);
gboolean dictionary_changes_save(const char *config, const char *id, GHashTable *rules, GError **error);
gboolean dictionary_changes_parse(GHashTable *rules, const char *text, gsize length,
                                  const char *kind, GError **error);
GHashTable *dictionary_changes_merge(GHashTable *old, GHashTable *incoming, gboolean use_incoming,
                                     GError **error);
#endif
