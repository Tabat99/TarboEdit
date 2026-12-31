/*
 * About and licence dialogs. Both use the editor theme and read resources
 * embedded by CMake. The cat is a small transparent still image.
 */

#include "about.h"
#include "dialog-chrome.h"
#include "festive.h"

#define RESOURCE_ROOT "/org/tarboedit/TarboEdit"

/* Give the About and License windows an explicit title label. */
static void style_information_dialog(GtkWidget *dialog, const char *title) {
  GtkWindow *window = GTK_WINDOW(dialog);
  GtkWidget *header = gtk_window_get_titlebar(window);
  if (!GTK_IS_HEADER_BAR(header)) {
    header = gtk_header_bar_new();
    gtk_window_set_titlebar(window, header);
  }

  GtkWidget *label = gtk_label_new(title);
  gtk_style_context_add_class(gtk_widget_get_style_context(label), "title");
  gtk_header_bar_set_custom_title(GTK_HEADER_BAR(header), label);
  gtk_window_set_title(window, title);
  style_dialog(dialog);
  gtk_widget_show(label);
}

/* Apply the same compact OK button sizing in both dialogs. */
static void compact_ok_button(GtkDialog *dialog) {
  GtkWidget *ok = gtk_dialog_get_widget_for_response(dialog, GTK_RESPONSE_OK);
  GtkWidget *footer = gtk_widget_get_parent(ok);
  gtk_button_box_set_child_non_homogeneous(GTK_BUTTON_BOX(footer), ok, TRUE);
  g_autoptr(GtkCssProvider) style = gtk_css_provider_new();
  gtk_css_provider_load_from_data(
      style, "button { min-height: 18px; min-width: 0; padding: 3px 10px; }",
      -1, NULL);
  gtk_style_context_add_provider(gtk_widget_get_style_context(ok),
                                 GTK_STYLE_PROVIDER(style),
                                 GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
  gtk_dialog_set_default_response(dialog, GTK_RESPONSE_OK);
}

/* Present the embedded licence in a scrollable read-only dialog. */
void show_license_dialog(GtkWindow *parent) {
  GtkWidget *dialog = gtk_dialog_new_with_buttons(
      "License", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
      "_OK", GTK_RESPONSE_OK, NULL);
  style_information_dialog(dialog, "License");
  gtk_window_set_default_size(GTK_WINDOW(dialog), 490, 580);

  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),
                     scroll, TRUE, TRUE, 0);
  GtkWidget *view = gtk_text_view_new();
  gtk_style_context_add_class(gtk_widget_get_style_context(view),
                              "tarbo-license");
  gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 14);
  gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 14);
  gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 12);
  gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(view), 12);
  gtk_container_add(GTK_CONTAINER(scroll), view);

  g_autoptr(GBytes) license =
      g_resources_lookup_data(RESOURCE_ROOT "/License.txt", 0, NULL);
  gsize length = 0;
  const char *text = license ? g_bytes_get_data(license, &length)
                             : "License text unavailable.";
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), text,
                           license ? (gint)length : -1);
  compact_ok_button(GTK_DIALOG(dialog));
  gtk_widget_show_all(dialog);
  gtk_dialog_run(GTK_DIALOG(dialog));
  gtk_widget_destroy(dialog);
}

/* Append a trusted, embedded text resource; never load notices from a
 * document or user-selected path. The font includes its full GPL text. */
static void append_licence_resource(GString *text, const char *path) {
  g_autoptr(GBytes) bytes =
      g_resources_lookup_data(path, G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
  gsize length = 0;
  const char *data = bytes ? g_bytes_get_data(bytes, &length) : NULL;
  if (data && length && g_utf8_validate(data, length, NULL))
    g_string_append_len(text, data, length);
  else
    g_string_append(text, "License text unavailable.");
}

void show_additional_licensing_dialog(GtkWindow *parent) {
  static const struct {
    const char *title, *path, *extra, *second_extra;
  } licences[] = {
      {"GTK", RESOURCE_ROOT "/licenses/GTK.txt", NULL, NULL},
      {"GtkSourceView", RESOURCE_ROOT "/licenses/GtkSourceView.txt", NULL,
       NULL},
      {"Mode 7 Font", RESOURCE_ROOT "/Mode7.txt",
       RESOURCE_ROOT "/licenses/GPL-2.txt",
       RESOURCE_ROOT "/licenses/GPL-3.txt"},
      {"Hunspell", RESOURCE_ROOT "/licenses/Hunspell.txt", NULL, NULL},
      {"libarchive", RESOURCE_ROOT "/licenses/libarchive.txt", NULL, NULL},
      {"English (UK)", RESOURCE_ROOT "/licenses/English-UK.txt", NULL, NULL},
      {"English (US)", RESOURCE_ROOT "/licenses/English-US.txt", NULL, NULL}};

  GtkWidget *dialog = gtk_dialog_new_with_buttons(
      "Additional Licensing", parent,
      GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_OK", GTK_RESPONSE_OK,
      NULL);
  g_object_ref_sink(dialog);
  style_information_dialog(dialog, "Additional Licensing");
  gtk_window_set_default_size(GTK_WINDOW(dialog), 850, 580);
  GtkWidget *tabs = gtk_notebook_new();
  gtk_notebook_set_scrollable(GTK_NOTEBOOK(tabs), TRUE);
  gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),
                     tabs, TRUE, TRUE, 0);

  for (guint i = 0; i < G_N_ELEMENTS(licences); ++i) {
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *view = gtk_text_view_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(view),
                                "tarbo-license");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 14);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 14);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 12);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(view), 12);
    g_autoptr(GString) text = g_string_new(NULL);
    append_licence_resource(text, licences[i].path);
    if (licences[i].extra) {
      g_string_append(text, "\n\n");
      append_licence_resource(text, licences[i].extra);
    }
    if (licences[i].second_extra) {
      g_string_append(text, "\n\n");
      append_licence_resource(text, licences[i].second_extra);
    }
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),
                             text->str, -1);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), scroll,
                             gtk_label_new(licences[i].title));
  }

  compact_ok_button(GTK_DIALOG(dialog));
  gtk_widget_show_all(dialog);
  gtk_dialog_run(GTK_DIALOG(dialog));
  gtk_widget_destroy(dialog);
  g_object_unref(dialog);
}

enum { ABOUT_DESCRIPTION = 3 };

static const char *const about_lines[] = {
    TARBOEDIT_NAME,
    "Version " TARBOEDIT_VERSION,
    "(c) mjd 2026,2027",
    [ABOUT_DESCRIPTION] = "A lightweight, tabbed text and code editor.",
};

typedef struct {
  GtkWidget *label;
  guint length, shown;
  double progress;
} AboutLine;

typedef struct {
  AboutLine lines[G_N_ELEMENTS(about_lines)];
  gint64 start;
} AboutAnimation;

/* Draw a partial line without changing the label's text or size request. */
static gboolean draw_about_line(GtkWidget *widget, cairo_t *cr, gpointer data) {
  AboutLine *line = data;
  if (line->shown >= line->length)
    return GDK_EVENT_PROPAGATE;
  if (!line->shown)
    return GDK_EVENT_STOP;

  GtkLabel *label = GTK_LABEL(widget);
  PangoLayout *full = gtk_label_get_layout(label);
  g_autoptr(PangoLayout) partial = pango_layout_copy(full);
  const char *text = gtk_label_get_text(label);
  const char *end = g_utf8_offset_to_pointer(text, line->shown);
  pango_layout_set_text(partial, text, end - text);
  int width, height;
  pango_layout_get_pixel_size(partial, &width, NULL);
  pango_layout_get_pixel_size(full, NULL, &height);
  double x = MAX(0, gtk_widget_get_allocated_width(widget) - width) * 0.5 *
             line->progress;
  double y = (gtk_widget_get_allocated_height(widget) - height) * 0.5;
  gtk_render_layout(gtk_widget_get_style_context(widget), cr, x, y, partial);
  return GDK_EVENT_STOP;
}

/* Keep the full label in the layout, even before its first letter is drawn. */
static GtkWidget *about_line(guint index, AboutAnimation *animation) {
  GtkWidget *label = gtk_label_new(about_lines[index]);
  if (index == 0) {
    gtk_label_set_markup(GTK_LABEL(label),
                         "<span size='x-large' weight='bold'>" TARBOEDIT_NAME
                         "</span>");
  }
  if (index == ABOUT_DESCRIPTION) {
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
  }
  if (animation) {
    AboutLine *line = &animation->lines[index];
    line->label = label;
    line->length = g_utf8_strlen(about_lines[index], -1);
    if (index == ABOUT_DESCRIPTION)
      gtk_widget_set_opacity(label, 0.0);
    else
      g_signal_connect(label, "draw", G_CALLBACK(draw_about_line), line);
  }
  return label;
}

/* Advance the reveal and redraw only the currently animating lines. */
static gboolean animate_about(GtkWidget *widget, GdkFrameClock *clock,
                              gpointer data) {
  (void)widget;
  AboutAnimation *animation = data;
  gint64 now = gdk_frame_clock_get_frame_time(clock);
  if (!animation->start)
    animation->start = now;
  gint64 elapsed = now - animation->start;

  for (guint i = 0; i < G_N_ELEMENTS(animation->lines); ++i) {
    AboutLine *line = &animation->lines[i];
    gint64 duration = i == ABOUT_DESCRIPTION ? 600000 : line->length * 35000;
    if (i == ABOUT_DESCRIPTION) {
      if (elapsed > 0 && line->progress < 1.0) {
        line->progress = MIN((double)elapsed / duration, 1.0);
        gtk_widget_set_opacity(line->label, line->progress);
      }
    } else if (elapsed > 0 && line->shown < line->length) {
      line->shown = MIN(elapsed / 35000, line->length);
      line->progress = MIN((double)elapsed / duration, 1.0);
      gtk_widget_queue_draw(line->label);
    }
    elapsed -= duration + 75000;
  }
  return elapsed < -75000 ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

/* Show the application information and cat image. */
void show_about_dialog(GtkWindow *parent, FestiveTheme theme) {
  GtkWidget *dialog = gtk_dialog_new_with_buttons(
      "About " TARBOEDIT_NAME, parent,
      GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_OK", GTK_RESPONSE_OK,
      NULL);
  style_information_dialog(dialog, "About " TARBOEDIT_NAME);
  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_column_spacing(GTK_GRID(grid), 20);
  gtk_widget_set_margin_top(grid, 16);
  gtk_widget_set_margin_start(grid, 16);
  gtk_widget_set_margin_end(grid, 16);
  gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),
                     grid, TRUE, TRUE, 0);

  gboolean animate = TRUE;
  g_object_get(gtk_widget_get_settings(dialog), "gtk-enable-animations",
               &animate, NULL);
  AboutAnimation *animation = animate ? g_new0(AboutAnimation, 1) : NULL;
  GtkWidget *details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_valign(details, GTK_ALIGN_START);
  for (guint i = 0; i < ABOUT_DESCRIPTION; ++i)
    gtk_box_pack_start(GTK_BOX(details), about_line(i, animation), FALSE, FALSE,
                       0);
  gtk_grid_attach(GTK_GRID(grid), details, 0, 0, 1, 1);

  GtkWidget *cat = gtk_image_new_from_resource(RESOURCE_ROOT "/cat.png");
  cat = festive_cat_overlay(cat, theme);
  gtk_widget_set_halign(cat, GTK_ALIGN_END);
  gtk_widget_set_valign(cat, GTK_ALIGN_START);
  gtk_grid_attach(GTK_GRID(grid), cat, 1, 0, 1, 1);

  GtkWidget *description = about_line(ABOUT_DESCRIPTION, animation);
  gtk_widget_set_margin_top(description, 18);
  gtk_grid_attach(GTK_GRID(grid), description, 0, 1, 2, 1);

  /* Use the dialog's footer so the content above can expand independently. */
  GtkWidget *ok =
      gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
  GtkWidget *footer = gtk_widget_get_parent(ok);
  gtk_button_box_set_layout(GTK_BUTTON_BOX(footer), GTK_BUTTONBOX_END);
  gtk_container_set_border_width(GTK_CONTAINER(footer), 0);
  gtk_widget_set_margin_start(footer, 16);
  gtk_widget_set_margin_end(footer, 16);
  gtk_widget_set_margin_top(footer, 5);
  gtk_widget_set_margin_bottom(footer, 8);
  compact_ok_button(GTK_DIALOG(dialog));

  if (animation) {
    g_object_set_data_full(G_OBJECT(dialog), "tarbo-about-animation", animation,
                           g_free);
    gtk_widget_add_tick_callback(dialog, animate_about, animation, NULL);
  }
  gtk_widget_show_all(dialog);
  gtk_dialog_run(GTK_DIALOG(dialog));
  gtk_widget_destroy(dialog);
}
