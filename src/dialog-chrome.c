/* Apply the main window's header CSS and layout to application dialogs. */
#include "dialog-chrome.h"
#include "about.h"

void style_dialog(GtkWidget *dialog)
{
    gtk_style_context_add_class(gtk_widget_get_style_context(dialog), "tarbo-profile-dialog");
    if (GTK_IS_FILE_CHOOSER_DIALOG(dialog))
        gtk_style_context_add_class(gtk_widget_get_style_context(dialog), "tarbo-file-dialog");
    GtkWindow *window = GTK_WINDOW(dialog);
    const char *title = gtk_window_get_title(window);
    if (!title || !*title)
        gtk_window_set_title(window, TARBOEDIT_NAME);
    GtkWidget *header = gtk_window_get_titlebar(window);
    if (!GTK_IS_HEADER_BAR(header)) {
        header = gtk_header_bar_new();
        gtk_window_set_titlebar(window, header);
    }

    gtk_style_context_add_class(gtk_widget_get_style_context(header), "tarbo-header");
    gtk_header_bar_set_has_subtitle(GTK_HEADER_BAR(header), FALSE);
    gtk_header_bar_set_decoration_layout(GTK_HEADER_BAR(header), ":close");
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
    /* Keep the visible title independent of GTK's native decoration label. */
    if (!gtk_header_bar_get_custom_title(GTK_HEADER_BAR(header))) {
        GtkWidget *label = gtk_label_new(NULL);
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
        gtk_style_context_add_class(gtk_widget_get_style_context(label), "title");
        gtk_header_bar_set_custom_title(GTK_HEADER_BAR(header), label);
        g_object_bind_property(dialog, "title", label, "label", G_BINDING_SYNC_CREATE);
        gtk_widget_show(label);
    }
    gtk_widget_show(header);
}
