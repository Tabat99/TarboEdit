/*
 * Public folding operations for a GtkSourceView, including revealing hidden
 * navigation targets.
 */

#ifndef TARBOEDIT_FOLDING_H
#define TARBOEDIT_FOLDING_H

#include <gtksourceview/gtksource.h>

/*
 * Install the fold gutter renderer and connect the signals for keeping it up
 * to date.
 */
void folding_attach(GtkSourceView *view);
/* Collapse or expand all folds; return FALSE if folding exceeds the safety limits. */
gboolean folding_set_all(GtkSourceView *view, gboolean collapsed);
/* Expand folds that would hide a requested search or navigation position. */
void folding_reveal(GtkSourceView *view, const GtkTextIter *position);

#endif
