#ifndef TARBOEDIT_DICTIONARY_MANAGER_H
#define TARBOEDIT_DICTIONARY_MANAGER_H
#include "editor-private.h"
/* All disk operations are performed against the selected validated locale. */
void dictionary_manager_show(Editor *editor, const char *root, const char *selected, gboolean changes_only);
#endif
