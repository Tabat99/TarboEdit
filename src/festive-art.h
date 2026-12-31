#ifndef TARBOEDIT_FESTIVE_ART_H
#define TARBOEDIT_FESTIVE_ART_H

#include <cairo.h>
#include "festive-schedule.h"

/* Wider themes reserve their scaled horizontal extent; zero uses the standard slot. */
int festive_art_secondary_half_width(FestiveTheme theme, int height, double max_scale);

/* Non-Christmas artwork shares the protected title-bar drawing area. */
void festive_art_draw(cairo_t *cr, FestiveTheme theme, int width, int height,
                      int first_x, int second_x, double max_scale, guint64 ms,
                      gboolean light);
void festive_art_cat(cairo_t *cr, FestiveTheme theme);

#endif
