/* A small, non-interactive fading notification over the editor. */
#ifndef TARBOEDIT_EDITOR_TOAST_H
#define TARBOEDIT_EDITOR_TOAST_H
#include <gtk/gtk.h>

void editor_toast_attach(GtkOverlay *overlay);
void editor_toast_show(GtkWidget *editor_child, const char *message);
#endif
