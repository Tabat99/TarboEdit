/* Configuration and execution for the user-defined F5–F9 shell commands. */

#ifndef TARBOEDIT_SHELL_COMMANDS_H
#define TARBOEDIT_SHELL_COMMANDS_H

#include <gtk/gtk.h>

/* Edit, import, export, and apply the command assignments for this platform. */
void shell_commands_configure(GtkWindow *parent, const char *config_dir, const char *key);

/* Run a saved assignment in the active file's context, or offer to configure it. */
void shell_commands_run(GtkWindow *parent, const char *config_dir, GFile *file, const char *key);

#endif
