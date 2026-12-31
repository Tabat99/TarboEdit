/* Help dialogs and the shared display name for TarboEdit. */

#ifndef TARBOEDIT_ABOUT_H
#define TARBOEDIT_ABOUT_H

#include <gtk/gtk.h>
#include "festive-schedule.h"

#define TARBOEDIT_NAME "TarboEdit"
/* Show the application information and cat image. */
void show_about_dialog(GtkWindow *parent, FestiveTheme theme);

/* Present the embedded licence in its own dialog. */
void show_license_dialog(GtkWindow *parent);

/* Show notices for third-party libraries, fonts and official dictionary packs. */
void show_additional_licensing_dialog(GtkWindow *parent);

#endif
