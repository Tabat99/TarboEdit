/* Convert one Notepad++ UDL 2.x XML export into an editable native profile. */
#ifndef TARBOEDIT_UDL_IMPORT_H
#define TARBOEDIT_UDL_IMPORT_H

#include <gio/gio.h>

/* Report any settings which need manual review in the native editor. */
gboolean udl_import(GKeyFile *profile, const char *path, char **warnings, GError **error);

#endif
