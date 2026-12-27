/* Numeric tab layout, shared by the GTK tab strip and headless tests. */
#ifndef TARBOEDIT_TAB_LAYOUT_H
#define TARBOEDIT_TAB_LAYOUT_H

#include <glib.h>

typedef struct {
    guint columns;
    guint rows;
    guint visible_rows;
    int shown_height;
} TabLayout;

/* Nonempty strips use positive dimensions and nonnegative gaps. */
TabLayout tab_layout_calculate(guint count, int width, int height, int minimum,
                               int row_height, int column_gap, int row_gap);

#endif
