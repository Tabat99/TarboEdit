/* Public About dialog entry point and shared display name for TarboEdit. */

#ifndef TARBOEDIT_ABOUT_H
#define TARBOEDIT_ABOUT_H

#include <gtk/gtk.h>

#define TARBOEDIT_NAME "TarboEdit"
/* Show the application information, cat image, and licence button. */
void show_about_dialog(GtkWindow *parent);

#endif
