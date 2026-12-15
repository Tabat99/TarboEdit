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

/* Apply the same compact OK button sizing in both dialogs. */
static void compact_ok_button(GtkDialog *dialog)
{
    GtkWidget *ok = gtk_dialog_get_widget_for_response(dialog, GTK_RESPONSE_OK);
    GtkWidget *footer = gtk_widget_get_parent(ok);
    gtk_button_box_set_child_non_homogeneous(GTK_BUTTON_BOX(footer), ok, TRUE);
    g_autoptr(GtkCssProvider) style = gtk_css_provider_new();
    gtk_css_provider_load_from_data(style,
        "button { min-height: 18px; min-width: 0; padding: 3px 10px; }", -1, NULL);
    gtk_style_context_add_provider(gtk_widget_get_style_context(ok),
        GTK_STYLE_PROVIDER(style), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    gtk_dialog_set_default_response(dialog, GTK_RESPONSE_OK);
}

/* Present the embedded licence in a scrollable read-only dialog. */
void show_license_dialog(GtkWindow *parent)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons("License", parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_OK", GTK_RESPONSE_OK, NULL);
    theme_dialog(dialog);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 490, 580);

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
    compact_ok_button(GTK_DIALOG(dialog));
    gtk_widget_show_all(dialog);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

/* Show the application information and cat image. */
void show_about_dialog(GtkWindow *parent)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons("About " TARBOEDIT_NAME, parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_OK", GTK_RESPONSE_OK, NULL);
    theme_dialog(dialog);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 20);
    gtk_widget_set_margin_top(grid, 16);
    gtk_widget_set_margin_start(grid, 16);
    gtk_widget_set_margin_end(grid, 16);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid, TRUE, TRUE, 0);

    GtkWidget *title = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(title), "<span size='x-large' weight='bold'>" TARBOEDIT_NAME "</span>");
    GtkWidget *details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_valign(details, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(details), title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(details), gtk_label_new("Version " TARBOEDIT_VERSION), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(details), gtk_label_new("(c) mjd 2026"), FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(grid), details, 0, 0, 1, 1);

    GtkWidget *cat = gtk_image_new_from_resource(RESOURCE_ROOT "/cat.png");
    gtk_widget_set_halign(cat, GTK_ALIGN_END);
    gtk_widget_set_valign(cat, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), cat, 1, 0, 1, 1);

    /* Use the dialog's footer so the content above can expand independently. */
    GtkWidget *ok = gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
    GtkWidget *footer = gtk_widget_get_parent(ok);
    gtk_button_box_set_layout(GTK_BUTTON_BOX(footer), GTK_BUTTONBOX_END);
    gtk_container_set_border_width(GTK_CONTAINER(footer), 0);
    gtk_widget_set_margin_start(footer, 16);
    gtk_widget_set_margin_end(footer, 16);
    gtk_widget_set_margin_top(footer, 12);
    gtk_widget_set_margin_bottom(footer, 8);
    compact_ok_button(GTK_DIALOG(dialog));

    gtk_widget_show_all(dialog);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}
