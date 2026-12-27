/* Per-window menu and per-document spell checking. */
#ifndef TARBOEDIT_SPELL_CHECK_H
#define TARBOEDIT_SPELL_CHECK_H
#include "editor-private.h"
GMenu *spell_check_menu(Editor *editor);
void spell_check_attach(Document *doc, GtkAdjustment *vertical);
void spell_check_detach(Document *doc);
void spell_check_refresh(Editor *editor);
void spell_check_language_changed(Document *doc);
void spell_check_clear(Editor *editor);
#endif
