/* Optional, local Hunspell dictionaries and declarative vocabulary overlays. */
#ifndef TARBOEDIT_SPELL_DICTIONARY_H
#define TARBOEDIT_SPELL_DICTIONARY_H
#include <gio/gio.h>

#define SPELL_WORD_BYTES 128
#define SPELL_PACK_COUNT 4
typedef struct SpellDictionary SpellDictionary;
const char *spell_pack_id(guint index);
const char *spell_pack_label(guint index);
gboolean spell_dictionary_supported(void);
/* Canonical, portable locale identifiers, not a fixed language whitelist. */
gboolean spell_pack_known(const char *id);
char *spell_pack_display_name(const char *id);
GPtrArray *spell_pack_list(const char *root, const char *changes_root);
/* F1 is fixed; F2–F4 retain their original defaults unless configured. */
char *spell_pack_shortcut(GKeyFile *prefs, guint key);
const char *spell_pack_shortcut_key(guint key);
gboolean spell_pack_paths(const char *root, const char *id, char **aff, char **dic);
gboolean spell_pack_present(const char *root, const char *id);
SpellDictionary *spell_dictionary_open(const char *root, const char *id, GError **error);
void spell_dictionary_free(SpellDictionary *dict);
gboolean spell_dictionary_word_valid(const char *word);
gboolean spell_dictionary_correct(SpellDictionary *dict, const char *word);
gboolean spell_dictionary_rejected(SpellDictionary *dict, const char *word);
GPtrArray *spell_dictionary_suggest(SpellDictionary *dict, const char *word);
#endif
