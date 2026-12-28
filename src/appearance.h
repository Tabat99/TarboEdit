/* Appearance interface used by the editor and its regression tests. */
#ifndef TARBOEDIT_APPEARANCE_H
#define TARBOEDIT_APPEARANCE_H

#include "editor-private.h"

gboolean load_mode7(Editor *editor);
void remove_mode7(Editor *editor);
void appearance_init_window(Editor *editor);
void appearance_clear_window(Editor *editor, GtkWidget *widget);
void appearance_attach_window_zoom(Editor *editor);
void appearance_attach_document_zoom(Document *doc);
void apply_editor_font(Document *doc);
void apply_scheme(Document *doc);
void apply_appearance(Editor *editor);
GMenu *build_view_menu(Editor *editor);
void appearance_prepare_schemes(Editor *editor);
void appearance_refresh_scheme_picker(Editor *editor);
void appearance_connect_scheme_picker(Editor *editor);

/* Generate theme CSS without requiring a window; caller frees the result. */
char *appearance_build_css(Preferences *preferences, gboolean dark);

/* Generate per-document gutter and scrollbar CSS from the resolved scheme. */
char *appearance_build_scheme_edges_css(GtkSourceStyleSchemeManager *manager,
                                       GtkSourceStyleScheme *scheme,
                                       const GdkRGBA *editor_background,
                                       const GdkRGBA *editor_foreground);

#endif
