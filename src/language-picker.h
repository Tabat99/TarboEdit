/* Language menu, chooser, and recent-history API for the editor window. */

#ifndef TARBOEDIT_LANGUAGE_PICKER_H
#define TARBOEDIT_LANGUAGE_PICKER_H

#include <gtksourceview/gtksource.h>

/* Look up a display label for a language ID, including the plain-text choice. */
const char *language_picker_name(GtkSourceLanguageManager *manager, const char *id);
/*
 * Build the dropdown with Automatic, recently used languages, and the full
 * chooser.
 */
GMenu *language_picker_menu(GtkSourceLanguageManager *manager, GKeyFile *preferences);
/* Update saved language history and report whether it changed. */
gboolean language_picker_remember(GtkSourceLanguageManager *manager, GKeyFile *preferences, const char *id);
/* Open the alphabetic language chooser and return the selected ID or NULL. */
char *language_picker_choose(GtkWindow *parent, GtkSourceLanguageManager *manager, const char *current_id);

#endif
