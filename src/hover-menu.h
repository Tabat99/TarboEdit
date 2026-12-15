/* Nonmodal hover menus for the main toolbar. */

#ifndef TARBOEDIT_HOVER_MENU_H
#define TARBOEDIT_HOVER_MENU_H

#include <gtk/gtk.h>

/* Attach a single cascading dropdown that opens on hover or click. */
void hover_menu_attach(GtkWidget *button, GMenuModel *model);

#endif
