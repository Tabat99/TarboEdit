/* Per-user Linux file associations for a desktop-installed copy of TarboEdit. */
#pragma once

#include <gtksourceview/gtksource.h>

gboolean file_defaults_available(void);
gboolean file_defaults_set(GtkSourceLanguageManager *languages, guint *count, GError **error);
