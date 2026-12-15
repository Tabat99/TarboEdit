/*
 * Find and Replace dialog interface, document descriptors, and reusable
 * search preferences.
 */

#ifndef TARBOEDIT_SEARCH_H
#define TARBOEDIT_SEARCH_H

#include <gtk/gtk.h>

typedef struct {
    GtkTextView *view;
    const char *name;
} SearchDocument;

typedef struct {
    char *needle;
    char *replacement;
    int mode;
    gboolean case_sensitive, whole_word, backward, no_wrap, selection, dot_all;
    gboolean stay_at_replacement, skip_bulk_confirmation;
} SearchPreferences;

/*
 * Build and run the Find or Replace dialog, then return its options to the
 * caller.
 */
void search_dialog(GtkWindow *parent, SearchDocument *documents, guint count, guint active,
                   gboolean replace, SearchPreferences *preferences,
                   void (*activate)(GtkTextView *, gpointer), gpointer data);

#endif
