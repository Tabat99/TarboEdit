#ifndef TARBOEDIT_FESTIVE_H
#define TARBOEDIT_FESTIVE_H

#include <gtk/gtk.h>
#include "festive-schedule.h"

/* Paint only the application-owned title bar and the About cat. */
void festive_header_set(GtkWidget *header, FestiveTheme theme);
GtkWidget *festive_cat_overlay(GtkWidget *cat, FestiveTheme theme);

#endif
