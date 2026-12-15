/*
 * About and licence dialogs. Both use the editor theme and read resources
 * embedded by CMake. The cat is a small transparent still image.
 */

#include "about.h"

#define RESOURCE_ROOT "/org/tarboedit/TarboEdit"

/*
 * Give a secondary dialog the same themed header and close control as the
 * editor.
 */
static void theme_dialog(GtkWidget *dialog)
{
    gtk_style_context_add_class(gtk_widget_get_style_context(dialog), "tarbo-profile-dialog");
    GtkWidget *header = gtk_header_bar_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(header), "tarbo-header");
    gtk_header_bar_set_title(GTK_HEADER_BAR(header), gtk_window_get_title(GTK_WINDOW(dialog)));
    gtk_header_bar_set_has_subtitle(GTK_HEADER_BAR(header), FALSE);
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
    gtk_window_set_titlebar(GTK_WINDOW(dialog), header);
}

/* Present the embedded licence in a scrollable read-only dialog. */
static void show_license(GtkWindow *parent)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons("License", parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_OK", GTK_RESPONSE_OK, NULL);
    theme_dialog(dialog);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 700, 580);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), scroll, TRUE, TRUE, 0);
    GtkWidget *view = gtk_text_view_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(view), "tarbo-license");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 14);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 14);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 12);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(view), 12);
    gtk_container_add(GTK_CONTAINER(scroll), view);

    g_autoptr(GBytes) license = g_resources_lookup_data(RESOURCE_ROOT "/License.txt", 0, NULL);
    gsize length = 0;
    const char *text = license ? g_bytes_get_data(license, &length) : "License text unavailable.";
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), text, license ? (gint)length : -1);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
    gtk_widget_show_all(dialog);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

/* Map the custom OK button to the dialog response. */
static void close_about(GtkButton *button, gpointer dialog)
{
    (void)button;
    gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
}

/* Show the application information, cat image, and licence button. */
void show_about_dialog(GtkWindow *parent)
{
    GtkWidget *dialog = g_object_new(GTK_TYPE_DIALOG, "title", "About " TARBOEDIT_NAME,
        "transient-for", parent, "modal", TRUE, "destroy-with-parent", TRUE, NULL);
    theme_dialog(dialog);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 20);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid, TRUE, TRUE, 0);

    GtkWidget *title = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(title), "<span size='x-large' weight='bold'>" TARBOEDIT_NAME "</span>");
    GtkWidget *details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_valign(details, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(details), title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(details), gtk_label_new("(c) mjd 2026"), FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(grid), details, 0, 0, 1, 1);

    GtkWidget *cat = gtk_image_new_from_resource(RESOURCE_ROOT "/cat.png");
    gtk_widget_set_halign(cat, GTK_ALIGN_END);
    gtk_widget_set_valign(cat, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), cat, 1, 0, 1, 1);

    GtkWidget *license = gtk_button_new_with_mnemonic("_License");
    gtk_widget_set_halign(license, GTK_ALIGN_START);
    g_signal_connect_swapped(license, "clicked", G_CALLBACK(show_license), dialog);
    gtk_grid_attach(GTK_GRID(grid), license, 0, 1, 1, 1);

    GtkWidget *ok = gtk_button_new_with_mnemonic("_OK");
    gtk_widget_set_halign(ok, GTK_ALIGN_END);
    gtk_widget_set_hexpand(ok, TRUE);
    gtk_grid_attach(GTK_GRID(grid), ok, 1, 1, 1, 1);
    g_signal_connect(ok, "clicked", G_CALLBACK(close_about), dialog);
    gtk_widget_set_can_default(ok, TRUE);
    gtk_widget_grab_default(ok);

    gtk_widget_show_all(dialog);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}
