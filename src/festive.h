#ifndef TARBOEDIT_FESTIVE_H
#define TARBOEDIT_FESTIVE_H

#include <gtk/gtk.h>

/* Local-calendar schedule, including both boundary days. */
gboolean festive_season_on(GKeyFile *preferences, int month, int day);
gboolean festive_enabled_on(GKeyFile *preferences, int month, int day);
gboolean festive_enabled(GKeyFile *preferences);
void festive_set_enabled(GKeyFile *preferences, gboolean enabled);

/* Paint only the application-owned title bar and the About cat. */
void festive_header_set(GtkWidget *header, gboolean enabled);
GtkWidget *festive_cat_overlay(GtkWidget *cat);

#endif
