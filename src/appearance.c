/*
 * Editor appearance: themes, colour schemes, fonts, zoom, and View actions.
 * Private state is shared through editor-private.h; session services use session.h.
 */
#include "appearance.h"
#include "festive.h"
#include "session.h"
#include "dialog-chrome.h"
#include "profile.h"
#include <glib/gstdio.h>
#include <string.h>
#include <pango/pangocairo.h>

#ifdef G_OS_WIN32
#include <windows.h>
#else
#include <fontconfig/fontconfig.h>
#include <pango/pangofc-fontmap.h>
#endif

static const int zoom_levels[] = {50, 75, 100, 125, 150};
enum { ZOOM_DEFAULT = 2 };

/* Apply one supported zoom level to document views and synchronise the menu. */
static void set_editor_zoom(Editor *editor, int index)
{
    index = CLAMP(index, 0, (int)G_N_ELEMENTS(zoom_levels) - 1);
    if (index == editor->zoom_index)
        return;
    editor->zoom_index = index;
    int percent = zoom_levels[index];
    g_autofree char *css = index == ZOOM_DEFAULT ? g_strdup("") :
        g_strdup_printf("textview.tarbo-document { font-size: %d%%; }", percent);
    gtk_css_provider_load_from_data(editor->zoom_css, css, -1, NULL);
    GAction *action = g_action_map_lookup_action(G_ACTION_MAP(editor->window), "zoom-level");
    g_simple_action_set_state(G_SIMPLE_ACTION(action), g_variant_new_int32(percent));
}

/* Apply a requested preset if it is one of the supported percentages. */
static void change_editor_zoom(GSimpleAction *action, GVariant *value, gpointer data)
{
    (void)action;
    Editor *editor = data;
    int percent = g_variant_get_int32(value);
    for (guint i = 0; i < G_N_ELEMENTS(zoom_levels); ++i) {
        if (zoom_levels[i] == percent) {
            editor->zoom_scroll = 0;
            set_editor_zoom(editor, i);
            return;
        }
    }
}

/* Reset to the normal font size from the keyboard. */
static void reset_editor_zoom(Editor *editor)
{
    editor->zoom_scroll = 0;
    set_editor_zoom(editor, ZOOM_DEFAULT);
}

/* Change presets on Ctrl+wheel, accumulating fractional steps on touchpads. */
static gboolean editor_zoom_scrolled(GtkWidget *widget, GdkEventScroll *event, gpointer data)
{
    (void)widget;
    Editor *editor = data;
    if (!(event->state & GDK_CONTROL_MASK)) {
        editor->zoom_scroll = 0;
        return GDK_EVENT_PROPAGATE;
    }
    if (event->direction == GDK_SCROLL_UP || event->direction == GDK_SCROLL_DOWN) {
        editor->zoom_scroll = 0;
        set_editor_zoom(editor, editor->zoom_index + (event->direction == GDK_SCROLL_UP ? 1 : -1));
        return GDK_EVENT_STOP;
    }
    if (event->direction != GDK_SCROLL_SMOOTH)
        return GDK_EVENT_PROPAGATE;
    if (gdk_event_is_scroll_stop_event((GdkEvent *)event)) {
        editor->zoom_scroll = 0;
        return GDK_EVENT_STOP;
    }
    if (event->delta_y == 0)
        return GDK_EVENT_PROPAGATE;
    if ((editor->zoom_scroll < 0) != (event->delta_y < 0))
        editor->zoom_scroll = 0;
    editor->zoom_scroll += event->delta_y;
    int steps = (int)editor->zoom_scroll;
    editor->zoom_scroll -= steps;
    set_editor_zoom(editor, editor->zoom_index - steps);
    return GDK_EVENT_STOP;
}

/* Handle Ctrl+0 before the focused widget consumes the key event. */
static gboolean editor_zoom_key_pressed(GtkEventControllerKey *controller, guint keyval,
                                        guint keycode, GdkModifierType state, gpointer data)
{
    (void)controller;
    (void)keycode;
    const GdkModifierType shortcut_modifiers = GDK_CONTROL_MASK | GDK_SHIFT_MASK |
        GDK_MOD1_MASK | GDK_SUPER_MASK | GDK_HYPER_MASK | GDK_META_MASK;
    gboolean zero = keyval == GDK_KEY_0 || keyval == GDK_KEY_KP_0;
    gboolean reset = zero && (state & shortcut_modifiers) == GDK_CONTROL_MASK;
    /* Num Lock is a lock state, so it must not disqualify Ctrl+keypad zero. */
    if (!reset)
        return GDK_EVENT_PROPAGATE;
    reset_editor_zoom(data);
    return GDK_EVENT_STOP;
}

/* Check key events that GTK delivers directly to the editor text view. */
static gboolean editor_zoom_view_key(GtkWidget *view, GdkEventKey *event, gpointer data)
{
    (void)view;
    return editor_zoom_key_pressed(NULL, event->keyval, event->hardware_keycode, event->state, data);
}

/* Register the keyboard reset directly on the window's accelerator group. */
static gboolean editor_zoom_accelerator(GtkAccelGroup *group, GObject *object, guint keyval,
                                        GdkModifierType modifiers, gpointer data)
{
    (void)group;
    (void)object;
    (void)keyval;
    (void)modifiers;
    reset_editor_zoom(data);
    return TRUE;
}

/*
 * Extract the embedded face and register it with the current process's font
 * backend.
 */
gboolean load_mode7(Editor *editor)
{
    if (editor->mode7_available)
        return TRUE;
    /*
     * The platform font APIs take a file path, so the embedded font is
     * written to a private temporary directory first.
     */
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) font = g_resources_lookup_data(
        "/org/tarboedit/TarboEdit/mode7-smooth.ttf", G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
    if (font && !editor->font_dir)
        editor->font_dir = g_dir_make_tmp("tarboedit-font-XXXXXX", &error);
    if (font && editor->font_dir) {
        if (!editor->font_file)
            editor->font_file = g_build_filename(editor->font_dir, "mode7-smooth.ttf", NULL);
        gsize size;
        const char *bytes = g_bytes_get_data(font, &size);
        if (g_file_set_contents(editor->font_file, bytes, size, &error)) {
#ifdef G_OS_WIN32
            g_autofree gunichar2 *path = g_utf8_to_utf16(editor->font_file, -1, NULL, NULL, &error);
            if (path && AddFontResourceExW((LPCWSTR)path, FR_PRIVATE, NULL) > 0) {
                editor->mode7_available = TRUE;
                pango_font_map_changed(pango_cairo_font_map_get_default());
            }
#else
            PangoFcFontMap *map = PANGO_FC_FONT_MAP(pango_cairo_font_map_get_default());
            FcConfig *config = pango_fc_font_map_get_config(map);
            editor->mode7_available = FcConfigAppFontAddFile(config, (const FcChar8 *)editor->font_file);
            /* After startup, PangoFc may have cached a fallback for the family. */
            if (editor->mode7_available)
                pango_fc_font_map_config_changed(map);
#endif
        }
    }
    if (!editor->mode7_available)
        g_warning("Could not load the bundled Mode 7 font: %s",
                  error ? error->message : "font registration failed");
    return editor->mode7_available;
}

/*
 * Remove the temporary font files and release Windows' private font
 * registration.
 */
void remove_mode7(Editor *editor)
{
    if (editor->font_file) {
#ifdef G_OS_WIN32
        if (editor->mode7_available) {
            g_autofree gunichar2 *path = g_utf8_to_utf16(editor->font_file, -1, NULL, NULL, NULL);
            RemoveFontResourceExW((LPCWSTR)path, FR_PRIVATE, NULL);
        }
#endif
        g_unlink(editor->font_file);
        g_free(editor->font_file);
    }
    if (editor->font_dir) {
        g_rmdir(editor->font_dir);
        g_free(editor->font_dir);
    }
}

/*
 * Apply the Mode 7 style only when the face loaded and the user selected
 * it.
 */
void apply_editor_font(Document *doc)
{
    GtkStyleContext *style = gtk_widget_get_style_context(GTK_WIDGET(doc->view));
    if (doc->editor->mode7_available && preference_enabled(doc->editor, "Mode7Font", FALSE))
        gtk_style_context_add_class(style, "tarbo-mode7");
    else
        gtk_style_context_remove_class(style, "tarbo-mode7");
}

/* Read a resolved scheme colour, including colours inherited from a parent. */
static gboolean scheme_colour(GtkSourceStyleScheme *scheme, const char *style_name,
                              const char *property, GdkRGBA *colour)
{
    GtkSourceStyle *style = scheme ? gtk_source_style_scheme_get_style(scheme, style_name) : NULL;
    if (!style)
        return FALSE;

    g_autofree char *value = NULL;
    g_autofree char *flag = g_strconcat(property, "-set", NULL);
    gboolean is_set = FALSE;
    g_object_get(style, property, &value, flag, &is_set, NULL);
    GdkRGBA parsed;
    if (!is_set || !value || !gdk_rgba_parse(&parsed, value))
        return FALSE;
    *colour = parsed;
    return TRUE;
}

/* Generated profiles only customise syntax colours. Their editor chrome
 * follows the base palette, but GtkSourceView can cache a missing style
 * when it resolves a multi-level scheme hierarchy. Resolve these known
 * parents explicitly, instead of relying on the profile's cached lookup. */
static const char *generated_appearance_id(GtkSourceStyleScheme *scheme)
{
    if (!scheme)
        return NULL;
    const char *id = gtk_source_style_scheme_get_id(scheme);
    if (g_str_equal(id, APPEARANCE_DARK) ||
        (g_str_has_prefix(id, PROFILE_PREFIX) && g_str_has_suffix(id, "-dark")))
        return APPEARANCE_DARK;
    if (g_str_equal(id, APPEARANCE_LIGHT) ||
        (g_str_has_prefix(id, PROFILE_PREFIX) && g_str_has_suffix(id, "-light")))
        return APPEARANCE_LIGHT;
    return NULL;
}

/* Explicitly apply the effective gutter palette, including the base colours
 * of generated custom profiles. This also keeps GTK theme fallbacks from
 * supplying a light gutter for an otherwise dark editor. */
char *appearance_build_scheme_edges_css(GtkSourceStyleSchemeManager *manager,
                                       GtkSourceStyleScheme *scheme,
                                       const GdkRGBA *editor_background,
                                       const GdkRGBA *editor_foreground)
{
    const char *appearance_id = generated_appearance_id(scheme);
    if (appearance_id && manager) {
        GtkSourceStyleScheme *base = gtk_source_style_scheme_manager_get_scheme(
            manager, g_str_equal(appearance_id, APPEARANCE_DARK) ? "tarbo-dark-grey" : "classic");
        if (base)
            scheme = base;
    }
    GdkRGBA gutter_bg = *editor_background, gutter_fg = *editor_foreground;
    scheme_colour(scheme, "line-numbers", "background", &gutter_bg);
    scheme_colour(scheme, "line-numbers", "foreground", &gutter_fg);
    GdkRGBA current_bg = gutter_bg, current_fg = gutter_fg;
    scheme_colour(scheme, "current-line-number", "background", &current_bg);
    scheme_colour(scheme, "current-line-number", "foreground", &current_fg);

    g_autofree char *background = gdk_rgba_to_string(editor_background);
    g_autofree char *gutter_background = gdk_rgba_to_string(&gutter_bg);
    g_autofree char *gutter_foreground = gdk_rgba_to_string(&gutter_fg);
    g_autofree char *current_background = gdk_rgba_to_string(&current_bg);
    g_autofree char *current_foreground = gdk_rgba_to_string(&current_fg);
    return g_strdup_printf(
        "textview.tarbo-document border.right, scrolledwindow.tarbo-document-scroll,"
        "scrollbar, scrollbar trough {"
        "background-image: none; background-color: %s; border-color: %s; }"
        "textview.tarbo-document border.left, textview.tarbo-document .left {"
        "background-image: none; background-color: %s; color: %s; border-color: %s; }"
        "textview.tarbo-document border.left.current-line-number,"
        "textview.tarbo-document border.left .current-line-number,"
        "textview.tarbo-document .current-line-number {"
        "background-image: none; background-color: %s; color: %s; }",
        background, background, gutter_background, gutter_foreground, gutter_background,
        current_background, current_foreground);
}

/* Apply the active scheme to both gutters and the scroll area. */
static void apply_scheme_edges(Document *doc, GtkSourceStyleScheme *scheme)
{
    GtkStyleContext *context = gtk_widget_get_style_context(GTK_WIDGET(doc->view));
    GdkRGBA background, foreground;
    GtkSourceStyleScheme *text_scheme = scheme;
    const char *appearance_id = generated_appearance_id(scheme);
    if (appearance_id) {
        GtkSourceStyleScheme *parent = gtk_source_style_scheme_manager_get_scheme(
            doc->editor->schemes, appearance_id);
        if (parent)
            text_scheme = parent;
    }
    if (!scheme_colour(text_scheme, "text", "background", &background) &&
        !gtk_style_context_lookup_color(context, "theme_base_color", &background)) {
        gtk_css_provider_load_from_data(doc->scheme_css, "", -1, NULL);
        return;
    }

    if (!scheme_colour(text_scheme, "text", "foreground", &foreground))
        gtk_style_context_get_color(context, gtk_style_context_get_state(context), &foreground);

    g_autofree char *css = appearance_build_scheme_edges_css(doc->editor->schemes, scheme,
                                                                  &background, &foreground);
    gtk_css_provider_load_from_data(doc->scheme_css, css, -1, NULL);
}

/*
 * Resolve the explicit, language-specific, or appearance-default syntax
 * palette.
 */
void apply_scheme(Document *doc)
{
    Editor *editor = doc->editor;
    const char *id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(editor->scheme_picker));
    GtkSourceStyleScheme *scheme = NULL;
    if (id && *id)
        scheme = gtk_source_style_scheme_manager_get_scheme(editor->schemes, id);
    if (!scheme) {
        gboolean dark = preference_enabled(editor, "Dark", TRUE);
        GtkSourceLanguage *language = gtk_source_buffer_get_language(doc->buffer);
        const char *language_id = language ? gtk_source_language_get_id(language) : NULL;
        if (language_id && g_str_has_prefix(language_id, PROFILE_PREFIX)) {
            g_autofree char *profile_scheme = g_strconcat(language_id, dark ? "-dark" : "-light", NULL);
            scheme = gtk_source_style_scheme_manager_get_scheme(editor->schemes, profile_scheme);
        }
        if (!scheme)
            scheme = gtk_source_style_scheme_manager_get_scheme(editor->schemes,
                dark ? APPEARANCE_DARK : APPEARANCE_LIGHT);
        if (!scheme)
            scheme = gtk_source_style_scheme_manager_get_scheme(editor->schemes,
                dark ? "tarbo-dark-grey" : "classic");
    }
    if (!scheme)
        scheme = gtk_source_style_scheme_manager_get_scheme(editor->schemes, "oblivion");
    gtk_source_buffer_set_style_scheme(doc->buffer, scheme);
    apply_scheme_edges(doc, scheme);
}

/* Store the selected syntax palette and apply it across open documents. */
static void scheme_changed(GtkComboBox *box, gpointer data)
{
    Editor *editor = data;
    if (editor->updating_scheme)
        return;
    const char *id = gtk_combo_box_get_active_id(box);
    if (!id)
        return;
    g_key_file_set_string(preferences_key_file(editor->preferences), "Appearance", "Scheme", id);
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i)
        apply_scheme(document_at(editor, i));
    editor_save_preferences(editor);
}

/* Materialise the bundled style XML alongside generated profile schemes. */
static void write_bundled_schemes(const char *directory)
{
    const char *names[] = {"dark-grey.xml", "black-white.xml", "green-mono.xml", "amber-mono.xml"};
    for (guint i = 0; i < G_N_ELEMENTS(names); ++i) {
        g_autofree char *resource = g_strconcat("/org/tarboedit/TarboEdit/styles/", names[i], NULL);
        g_autoptr(GError) error = NULL;
        g_autoptr(GBytes) bytes = g_resources_lookup_data(resource, G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
        if (bytes) {
            g_autofree char *path = g_build_filename(directory, names[i], NULL);
            gsize size;
            const char *xml = g_bytes_get_data(bytes, &size);
            g_file_set_contents(path, xml, size, &error);
        }
        if (error)
            g_warning("Could not load bundled colour scheme %s: %s", names[i], error->message);
    }
}

/* Store the pair in dark-mode order so light mode can reverse it. */
static const struct {
    const char *name, *background, *text;
} editor_palettes[] = {
    {"Soft Grey", "#555555", "#f2f2f2"},
    {"Charcoal", "#262626", "#dedede"},
    {"Near Black", "#121212", "#cccccc"},
    {"Black & White", "#000000", "#ffffff"},
};

enum { EDITOR_PALETTE_DEFAULT = 1 };

static const char *const editor_colour_keys[2][2] = {
    {"EditorBackgroundLight", "EditorTextLight"},
    {"EditorBackgroundDark", "EditorTextDark"},
};

/* Resolve one preset into opaque background and text colours. */
static void palette_colours(int index, gboolean dark, GdkRGBA colours[2])
{
    gdk_rgba_parse(&colours[0], dark ? editor_palettes[index].background : editor_palettes[index].text);
    gdk_rgba_parse(&colours[1], dark ? editor_palettes[index].text : editor_palettes[index].background);
}

/* Read the saved overrides, falling back to the Charcoal preset. */
static void read_editor_colours(GKeyFile *preferences, gboolean dark, GdkRGBA colours[2])
{
    palette_colours(EDITOR_PALETTE_DEFAULT, dark, colours);
    for (guint i = 0; i < 2; ++i) {
        g_autofree char *value = g_key_file_get_string(preferences, "Appearance", editor_colour_keys[dark][i], NULL);
        GdkRGBA parsed;
        if (value && gdk_rgba_parse(&parsed, value)) {
            parsed.alpha = 1.0;
            colours[i] = parsed;
        }
    }
}

/* Format a colour for GtkSourceView scheme XML. */
static char *rgb_hex(const GdkRGBA *rgba)
{
    return g_strdup_printf("#%02x%02x%02x", (unsigned)(rgba->red * 255 + 0.5),
        (unsigned)(rgba->green * 255 + 0.5), (unsigned)(rgba->blue * 255 + 0.5));
}

/* Use the same selection colours in the generated scheme and its preview. */
static const char *selection_background(gboolean dark)
{
    return dark ? "#364c66" : "#25486d";
}

/* Write appearance variants inheriting the editor's syntax styles. */
static gboolean write_appearance_schemes(Editor *editor, GError **error)
{
    if (!editor->generated_profiles) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The temporary style directory is unavailable.");
        return FALSE;
    }
    for (gboolean dark = FALSE; dark <= TRUE; ++dark) {
        GdkRGBA colours[2];
        read_editor_colours(preferences_key_file(editor->preferences), dark, colours);
        const char *id = dark ? APPEARANCE_DARK : APPEARANCE_LIGHT;
        g_autofree char *filename = g_strconcat(id, ".xml", NULL);
        g_autofree char *path = g_build_filename(editor->generated_profiles, filename, NULL);
        g_autofree char *background = rgb_hex(&colours[0]);
        g_autofree char *text = rgb_hex(&colours[1]);
        GdkRGBA current = {
            .red = 0.94 * colours[0].red + 0.06 * colours[1].red,
            .green = 0.94 * colours[0].green + 0.06 * colours[1].green,
            .blue = 0.94 * colours[0].blue + 0.06 * colours[1].blue,
            .alpha = 1.0,
        };
        g_autofree char *line = rgb_hex(&current);
        g_autofree char *xml = g_strdup_printf(
            "<style-scheme id=\"%s\" name=\"Follow appearance\" version=\"1.0\" parent-scheme=\"%s\">"
            "<style name=\"text\" foreground=\"%s\" background=\"%s\"/>"
            "<style name=\"cursor\" foreground=\"%s\"/>"
            "<style name=\"current-line\" background=\"%s\"/>"
            "<style name=\"selection\" foreground=\"#ffffff\" background=\"%s\"/>"
            "<style name=\"selection-unfocused\" use-style=\"selection\"/>"
            "</style-scheme>", id, dark ? "tarbo-dark-grey" : "classic", text, background,
            text, line, selection_background(dark));
        if (!g_file_set_contents(path, xml, -1, error))
            return FALSE;
    }
    return TRUE;
}

/* Build theme CSS for the window, dialogs, and editor font. */
char *appearance_build_css(Preferences *preferences, gboolean dark)
{
    const char *surface = dark ? "#23272e" : "#f5f6f8";
    const char *panel = dark ? "#2c313a" : "#e7eaf0";
    const char *control = dark ? "#363c46" : "#ffffff";
    const char *hover = dark ? "#454d5a" : "#d8e2f2";
    const char *stroke = dark ? "#505967" : "#aeb8c7";
    g_autofree char *frame_value = g_key_file_get_string(preferences_key_file(preferences), "Appearance",
        dark ? "EditorOutlineDark" : "EditorOutlineLight", NULL);
    /* Accept only a six-digit RGB value before inserting it into GTK CSS. */
    g_autofree char *editor_frame = frame_value && strlen(frame_value) == 6 &&
        strspn(frame_value, "0123456789abcdefABCDEF") == 6
        ? g_strconcat("#", frame_value, NULL)
        : g_strdup(dark ? "#41464d" : "#aeb8c7");
    /* A single application-owned border replaces the theme's bright frame.
     * Alpha 0.45 reduces the outline's contrast by 55% against its surface. */
    const char *editor_border = preferences_appearance_enabled(preferences, "EditorOutline", TRUE) ?
        "1px solid alpha(@tarbo_editor_frame, 0.45)" : "0 none";
    const char *text = dark ? "#f1f3f6" : "#202733";
    GdkRGBA background, foreground;
    g_autofree char *background_value = g_key_file_get_string(
        preferences_key_file(preferences), "Appearance", "HeaderBackground", NULL);
    g_autofree char *foreground_value = g_key_file_get_string(
        preferences_key_file(preferences), "Appearance", "HeaderForeground", NULL);
    gboolean custom_header = preferences_appearance_enabled(preferences, "CustomHeader", FALSE);
    g_autofree char *header_bg = custom_header && background_value &&
        gdk_rgba_parse(&background, background_value) ? gdk_rgba_to_string(&background) : g_strdup(custom_header ? "#263445" : panel);
    g_autofree char *header_fg = custom_header && foreground_value &&
        gdk_rgba_parse(&foreground, foreground_value) ? gdk_rgba_to_string(&foreground) : g_strdup(custom_header ? "#ffffff" : text);

    /* GtkSourceView owns the document palette. */
    g_autofree char *css = g_strdup_printf(
        "@define-color tarbo_surface %s;"
        "@define-color tarbo_panel %s;"
        "@define-color tarbo_control %s;"
        "@define-color tarbo_hover %s;"
        "@define-color tarbo_stroke %s;"
        "@define-color tarbo_editor_frame %s;"
        "@define-color tarbo_text %s;"
        "@define-color tarbo_header_bg %s;"
        "@define-color tarbo_header_fg %s;"
        "window.background, dialog.background, menu, popover {"
        "  background-image: none; background-color: @tarbo_surface; color: @tarbo_text;"
        "}"
        "textview.tarbo-mode7 { font-family: \"TarboEdit Mode 7\", monospace; }"
        ".tarbo-toolbar, .tarbo-status { background-color: @tarbo_surface; color: @tarbo_text; }"
        "headerbar.tarbo-header, headerbar.tarbo-header:backdrop {"
        "  background-image: none; background-color: @tarbo_header_bg; color: @tarbo_header_fg;"
        "  border-color: @tarbo_stroke; box-shadow: none; text-shadow: none;"
        "}"
#ifdef G_OS_WIN32
        /* Match the taller Linux header proportions at Windows DPI settings. */
        "headerbar.tarbo-header { min-height: 34px; padding: 0 6px; }"
#else
        "headerbar.tarbo-header { min-height: 26px; padding: 0 6px; }"
#endif
        "headerbar.tarbo-header .title { font-weight: bold; margin: 0; padding: 0; }"
        "headerbar.tarbo-header button {"
        "  min-height: 18px; min-width: 18px; padding: 1px 3px; margin: 0;"
        "}"
        "headerbar.tarbo-header label, headerbar.tarbo-header button {"
        "  color: @tarbo_header_fg; text-shadow: none; -gtk-icon-shadow: none;"
        "}"
        "headerbar.tarbo-header button.titlebutton {"
        "  background-image: none; background-color: transparent; border-color: transparent;"
        "  box-shadow: none;"
        "}"
#ifdef G_OS_WIN32
        "headerbar.tarbo-header button.titlebutton { min-height: 22px; min-width: 22px; }"
        "headerbar.tarbo-header button.titlebutton image { -gtk-icon-transform: scale(1.2); }"
#endif
        ".tarbo-toolbar button, .tarbo-status button, dialog button, headerbar.tarbo-header button:not(.titlebutton),"
        "dialog entry, dialog check {"
        "  background-image: none; background-color: @tarbo_control; color: @tarbo_text;"
        "  border-color: @tarbo_stroke; box-shadow: none; text-shadow: none; -gtk-icon-shadow: none;"
        "}"
        "headerbar.tarbo-header button:not(.titlebutton) { color: @tarbo_header_fg; }"
        ".tarbo-toolbar button:hover, .tarbo-toolbar button:active, dialog button:hover,"
        "dialog button:active, headerbar.tarbo-header button:hover, dialog check:checked,"
        "menuitem:hover, popover modelbutton:hover, popover.tarbo-hover-menu button.tarbo-hover-row:hover {"
        "  background-image: none; background-color: @tarbo_hover; color: @tarbo_text;"
        "}"
        ".tarbo-toolbar button { min-height: 24px; min-width: 0; padding: 1px 8px; margin: 0; }"
        ".tarbo-status button { min-height: 16px; min-width: 0; padding: 0 5px; }"
        "menu menuitem, menu menuitem label, popover.tarbo-hover-menu button.tarbo-hover-row { color: @tarbo_text; }"
        "popover.tarbo-hover-menu button.tarbo-hover-row:disabled { opacity: 0.5; }"
        "popover.tarbo-hover-menu button.tarbo-hover-row { min-height: 0; padding: 3px 8px; margin: 0; }"
        ".tarbo-toolbar button:disabled, dialog button:disabled, menuitem:disabled { opacity: 0.6; }"
        "box.tarbo-editor-frame {"
        "  background-color: @tarbo_surface; background-image: none;"
        "  border: %s; border-radius: 0; padding: 0; box-shadow: none;"
        "}"
        "notebook.tarbo-tabs, notebook.tarbo-tabs > stack, scrolledwindow.tarbo-document-scroll {"
        "  border: 0 none; padding: 0; box-shadow: none;"
        "  outline-style: none; outline-width: 0;"
        "}"
        "textview.tarbo-document { outline-style: none; outline-width: 0; }"
        "flowbox.tarbo-tab-strip {"
        "  background-image: none; background-color: @tarbo_surface; border-color: @tarbo_stroke;"
        "}"
        "flowbox.tarbo-tab-strip > flowboxchild {"
        "  min-height: 20px; padding: 0 7px;"
        "  background-image: none; background-color: @tarbo_panel; color: @tarbo_text;"
        "  border-color: @tarbo_stroke; box-shadow: none; text-shadow: none;"
        "}"
        "flowbox.tarbo-tab-strip > flowboxchild:selected {"
        "  background-color: @tarbo_hover; box-shadow: inset 0 -2px #6489bb;"
        "}"
        "flowbox.tarbo-tab-strip > flowboxchild button {"
        "  min-height: 16px; min-width: 16px; padding: 0 2px; margin: 0;"
        "  background-image: none; background-color: transparent; color: @tarbo_text;"
        "  border-color: transparent; box-shadow: none; -gtk-icon-shadow: none;"
        "}"
        "flowbox.tarbo-tab-strip > flowboxchild button:hover { background-color: @tarbo_control; }"
        "button.tarbo-new-tab {"
        "  min-height: 18px; min-width: 22px; padding: 0 5px; margin: 0;"
        "  background-image: none; background-color: @tarbo_panel; color: @tarbo_text;"
        "  border: 1px solid @tarbo_stroke; border-radius: 3px;"
        "  box-shadow: none; text-shadow: none;"
        "}"
        "button.tarbo-new-tab:hover, button.tarbo-new-tab:active { background-color: @tarbo_hover; }",
        surface, panel, control, hover, stroke, editor_frame, text, header_bg, header_fg, editor_border);
    const char *profile_css =
        "window.tarbo-profile-dialog, window.tarbo-drop-dialog, .tarbo-profile-dialog .dialog-vbox,"
        ".tarbo-profile-dialog .dialog-action-area, .tarbo-profile-dialog notebook,"
        ".tarbo-profile-dialog notebook > stack, .tarbo-profile-dialog scrolledwindow,"
        ".tarbo-profile-dialog viewport, .tarbo-profile-dialog grid, .tarbo-profile-dialog frame {"
        "  background-image: none; background-color: @tarbo_surface; color: @tarbo_text;"
        "}"
        ".tarbo-profile-dialog notebook > header {"
        "  background-image: none; background-color: @tarbo_panel; color: @tarbo_text;"
        "  border-color: @tarbo_stroke; box-shadow: none;"
        "}"
        ".tarbo-profile-dialog label, .tarbo-drop-dialog label, .tarbo-profile-dialog checkbutton, .tarbo-profile-dialog combobox {"
        "  color: @tarbo_text; text-shadow: none;"
        "}"
        ".tarbo-profile-dialog notebook, .tarbo-profile-dialog frame > border,"
        ".tarbo-profile-dialog notebook > header tab { border-color: @tarbo_stroke; }"
        ".tarbo-profile-dialog notebook > header tab {"
        "  background-image: none; background-color: @tarbo_panel; color: @tarbo_text;"
        "  box-shadow: none;"
        "}"
        ".tarbo-profile-dialog notebook > header tab:checked {"
        "  background-color: @tarbo_surface; box-shadow: inset 0 -2px #6489bb;"
        "}"
        ".tarbo-profile-dialog button, .tarbo-drop-dialog button, .tarbo-profile-dialog entry, .tarbo-profile-dialog check {"
        "  background-image: none; background-color: @tarbo_control; color: @tarbo_text;"
        "  border-color: @tarbo_stroke; text-shadow: none; box-shadow: none; -gtk-icon-shadow: none;"
        "}"
        ".tarbo-profile-dialog button:hover, .tarbo-profile-dialog button:active,"
        ".tarbo-drop-dialog button:hover, .tarbo-drop-dialog button:active,"
        ".tarbo-profile-dialog check:checked { background-color: @tarbo_hover; }"
        ".tarbo-profile-dialog entry:focus, .tarbo-profile-dialog button:focus,"
        ".tarbo-profile-dialog checkbutton:focus check { border-color: #6489bb; }"
        ".tarbo-editor-colours button:not(.titlebutton) { min-height: 18px; padding: 2px 9px; }"
        ".tarbo-editor-colours colorbutton colorswatch { min-height: 12px; }"
        ".tarbo-profile-dialog button:disabled, .tarbo-profile-dialog label:disabled { opacity: 0.6; }"
        ".tarbo-profile-dialog entry placeholder { color: alpha(@tarbo_text, 0.72); }"
        "textview.tarbo-license, textview.tarbo-license text { background-color: @tarbo_surface; color: @tarbo_text; }"
        ".tarbo-profile-dialog treeview.view {"
        "  background-image: none; background-color: @tarbo_surface; color: @tarbo_text;"
        "}"
        ".tarbo-profile-dialog treeview.view:selected { background-color: @tarbo_hover; color: @tarbo_text; }"
        ".tarbo-profile-dialog scrollbar trough { background: @tarbo_surface; }"
        ".tarbo-profile-dialog scrollbar slider { background: @tarbo_stroke; border-color: @tarbo_surface; }";
    /* A text view paints through both its widget and its inner text node. */
    const char *command_css =
        ".tarbo-profile-dialog scrolledwindow.tarbo-command-pane,"
        ".tarbo-profile-dialog textview.tarbo-command-editor,"
        ".tarbo-profile-dialog textview.tarbo-command-editor > text {"
        "  background-image: none; background-color: @tarbo_command_bg;"
        "  color: @tarbo_text; caret-color: @tarbo_text;"
        "}"
        ".tarbo-profile-dialog textview.tarbo-command-editor > text > selection {"
        "  background-image: none; background-color: #355a8a; color: #ffffff;"
        "}";
    /* File chooser surfaces use their own CSS nodes, including Other Locations. */
    const char *chooser_css =
        ".tarbo-file-dialog filechooser, .tarbo-file-dialog filechooser > box,"
        ".tarbo-file-dialog filechooser box.dialog-vbox, .tarbo-file-dialog filechooser .background,"
        ".tarbo-file-dialog filechooser stack, .tarbo-file-dialog filechooser paned,"
        ".tarbo-file-dialog filechooser revealer,"
        ".tarbo-file-dialog filechooser actionbar, .tarbo-file-dialog filechooser searchbar,"
        ".tarbo-file-dialog filechooser .path-bar, .tarbo-file-dialog filechooser .pathbar,"
        ".tarbo-file-dialog filechooser .view, .tarbo-file-dialog placesview,"
        ".tarbo-file-dialog filechooser list, .tarbo-file-dialog placesview list {"
        "  background-image: none; background-color: @tarbo_surface; color: @tarbo_text;"
        "}"
        ".tarbo-file-dialog filechooser box { background-image: none; background-color: transparent; }"
        ".tarbo-file-dialog placessidebar, .tarbo-file-dialog placessidebar viewport,"
        ".tarbo-file-dialog placessidebar list {"
        "  background-image: none; background-color: @tarbo_panel; color: @tarbo_text;"
        "}"
        ".tarbo-file-dialog placessidebar row, .tarbo-file-dialog placesview row,"
        ".tarbo-file-dialog placesview row label {"
        "  background-image: none; background-color: transparent; color: @tarbo_text;"
        "}"
        ".tarbo-file-dialog placessidebar row:hover, .tarbo-file-dialog placesview row:hover,"
        ".tarbo-file-dialog placessidebar row:selected, .tarbo-file-dialog placesview row:selected,"
        ".tarbo-file-dialog filechooser treeview.view:selected {"
        "  background-image: none; background-color: @tarbo_hover; color: @tarbo_text;"
        "}"
        ".tarbo-file-dialog filechooser paned > separator,"
        ".tarbo-file-dialog placesview separator, .tarbo-file-dialog placessidebar separator {"
        "  background-image: none; background-color: @tarbo_stroke; border-color: @tarbo_stroke;"
        "}";
    const char *command_palette = dark ? "@define-color tarbo_command_bg #191c22;" :
                                        "@define-color tarbo_command_bg #ffffff;";
    const char *toast_css =
        ".tarbo-editor-toast {"
        "  background-image: none; background-color: @tarbo_control; color: @tarbo_text;"
        "  border: 1px solid @tarbo_stroke; border-radius: 5px; padding: 7px 14px;"
        "  text-shadow: none; box-shadow: none;"
        "}";
    return g_strconcat(css, profile_css, command_palette, command_css, chooser_css, toast_css, NULL);
}

/* Install the generated CSS on the existing screen-wide provider. */
static void apply_chrome(Editor *editor, gboolean dark)
{
    g_autofree char *all_css = appearance_build_css(editor->preferences, dark);
    g_autoptr(GError) error = NULL;
    if (!gtk_css_provider_load_from_data(editor->css, all_css, -1, &error))
        g_warning("Could not load TarboEdit window colours: %s", error->message);
}

/* Re-evaluate local dates on launch, preference changes and while open. */
static gboolean refresh_festive(gpointer data)
{
    Editor *editor = data;
    FestiveTheme theme = festive_current_theme(editor->festive_config,
        preferences_key_file(editor->preferences), editor->festive_test_mode);
    festive_header_set(GTK_WIDGET(editor->header), theme);
    return G_SOURCE_CONTINUE;
}

/* A test selection affects this window only and never writes preferences. */
static void festive_test_dialog(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    Editor *editor = data;
    if (!editor->festive_testing)
        return;
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Festive Test Mode", window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(dialog);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    gtk_box_set_spacing(GTK_BOX(content), 8);
    GtkWidget *label = gtk_label_new("Select a festive theme to preview:");
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_box_pack_start(GTK_BOX(content), label, FALSE, FALSE, 0);
    GtkWidget *picker = gtk_combo_box_text_new();
    for (int i = 0; i < FESTIVE_THEME_COUNT; ++i) {
        FestiveTheme theme = (FestiveTheme)i;
        if (!festive_theme_available(editor->festive_config, theme))
            continue;
        g_autofree char *name = festive_theme_name(editor->festive_config, theme);
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(picker), festive_theme_id(theme),
            theme == FESTIVE_AUTOMATIC ? "Automatic (end test mode)" : name);
    }
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(picker), festive_theme_id(editor->festive_test_mode));
    gtk_box_pack_start(GTK_BOX(content), picker, FALSE, FALSE, 0);
    GtkWidget *notice = gtk_label_new("Test mode applies to this session only.");
    gtk_label_set_xalign(GTK_LABEL(notice), 0);
    gtk_box_pack_start(GTK_BOX(content), notice, FALSE, FALSE, 0);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(dialog);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        editor->festive_test_mode = festive_theme_from_id(gtk_combo_box_get_active_id(GTK_COMBO_BOX(picker)));
        refresh_festive(editor);
    }
    gtk_widget_destroy(dialog);
}

/* Keep toolbar controls and their separators hidden even if show_all is used. */
static void set_toolbar_control_visible(GtkWidget *widget, gboolean visible)
{
    gtk_widget_set_no_show_all(widget, !visible);
    gtk_widget_set_visible(widget, visible);
}

static void apply_toolbar_visibility(Editor *editor)
{
    const struct {
        ToolbarMenu menu;
        const char *key;
    } menus[] = {
        {TOOLBAR_EDIT, "ShowEditMenu"},
        {TOOLBAR_LANGUAGES, "ShowLanguagesMenu"},
        {TOOLBAR_TOOLS, "ShowToolsMenu"},
        {TOOLBAR_SPELLING, "ShowSpellingMenu"},
    };
    for (guint i = 0; i < G_N_ELEMENTS(menus); ++i) {
        gboolean visible = preference_enabled(editor, menus[i].key, TRUE);
        set_toolbar_control_visible(editor->toolbar_buttons[menus[i].menu], visible);
        set_toolbar_control_visible(editor->toolbar_separators[menus[i].menu], visible);
    }

    gboolean languages = preference_enabled(editor, "ShowLanguagesMenu", TRUE);
    gboolean appearance = preference_enabled(editor, "ShowAppearancePicker", TRUE);
    set_toolbar_control_visible(GTK_WIDGET(editor->language_picker), languages);
    set_toolbar_control_visible(GTK_WIDGET(editor->scheme_picker), appearance);
    set_toolbar_control_visible(editor->toolbar_picker_separator, languages && appearance);
}

/*
 * Apply saved theme, window controls, and visibility settings to the live
 * window.
 */
void apply_appearance(Editor *editor)
{
    gboolean dark = preference_enabled(editor, "Dark", TRUE);
    g_object_set(gtk_settings_get_for_screen(gtk_widget_get_screen(editor->window)),
                 "gtk-application-prefer-dark-theme", dark, NULL);
    g_autofree char *layout = g_key_file_get_string(preferences_key_file(editor->preferences), "Appearance", "Buttons", NULL);
    gtk_header_bar_set_decoration_layout(editor->header, layout);
    apply_chrome(editor, dark);
    refresh_festive(editor);

    gboolean show_toolbar = preference_enabled(editor, "Toolbar", TRUE);
    const char *title = show_toolbar ? TARBOEDIT_WINDOW_TITLE :
        TARBOEDIT_WINDOW_TITLE " (Ctrl+Shift+F11 to show menu)";
    gtk_header_bar_set_title(editor->header, title);
    gtk_window_set_title(window(editor), title);
    apply_toolbar_visibility(editor);
    gtk_widget_set_visible(editor->toolbar, show_toolbar);
    gtk_widget_set_visible(editor->status, preference_enabled(editor, "Status", TRUE));
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
        Document *doc = document_at(editor, i);
        gtk_source_view_set_show_line_numbers(doc->view, preference_enabled(editor, "LineNumbers", TRUE));
        apply_editor_font(doc);
        apply_scheme(doc);
    }
}

static const struct {
    const char *name, *label, *key;
    gboolean fallback;
} view_toggles[] = {
    {"custom-header", "Use Custom Title Bar Colours", "CustomHeader", FALSE},
    {"show-editor-outline", "Show Editor Outline", "EditorOutline", TRUE},
    {"show-toolbar", "Show Toolbar", "Toolbar", TRUE},
    {"show-status", "Show Status Bar", "Status", TRUE},
    {"show-line-numbers", "Show Line Numbers", "LineNumbers", TRUE},
    {"show-edit-menu", "Show Edit", "ShowEditMenu", TRUE},
    {"show-languages-menu", "Show Languages", "ShowLanguagesMenu", TRUE},
    {"show-tools-menu", "Show Tools", "ShowToolsMenu", TRUE},
    {"show-spelling-menu", "Show Spelling", "ShowSpellingMenu", TRUE},
    {"show-appearance-picker", "Show Appearance", "ShowAppearancePicker", TRUE},
};

static const struct {
    const char *value, *label;
} button_layouts[] = {
    {"", "System Default"},
    {":minimize,maximize,close", "All Buttons on Right"},
    {"close,minimize,maximize:", "All Buttons on Left"},
    {":close", "Close Only on Right"},
    {"close:", "Close Only on Left"},
    {":", "Hidden"},
};

/* Persist a stateful View action and apply the resulting appearance. */
static void change_view_setting(GSimpleAction *action, GVariant *value, gpointer data)
{
    Editor *editor = data;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "show-whitespace")) {
        Document *doc = current_document(editor);
        if (doc) {
            gtk_source_space_drawer_set_enable_matrix(gtk_source_view_get_space_drawer(doc->view),
                                                      g_variant_get_boolean(value));
            g_simple_action_set_state(action, value);
            editor_schedule_session_checkpoint(editor);
        }
        return;
    }
    if (g_str_equal(name, "word-wrap")) {
        /* The text view owns this setting. Updating it must not save a global preference. */
        Document *doc = current_document(editor);
        if (doc) {
            gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(doc->view),
                g_variant_get_boolean(value) ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
            g_simple_action_set_state(action, value);
            editor_schedule_session_checkpoint(editor);
        }
        return;
    }
    if (g_str_equal(name, "appearance-mode")) {
        g_key_file_set_boolean(preferences_key_file(editor->preferences), "Appearance", "Dark",
                               g_str_equal(g_variant_get_string(value, NULL), "dark"));
    } else if (g_str_equal(name, "festive")) {
        editor->festive_test_mode = FESTIVE_AUTOMATIC;
        festive_set_enabled(preferences_key_file(editor->preferences), g_variant_get_boolean(value));
        g_simple_action_set_state(action, value);
        refresh_festive(editor);
        editor_save_preferences(editor);
        return;
    } else if (g_str_equal(name, "editor-font")) {
        gboolean use_mode7 = g_str_equal(g_variant_get_string(value, NULL), "mode7");
        if (use_mode7 && !load_mode7(editor)) {
            editor_show_error(editor, "Could not load the bundled Mode 7 font", "The editor font was not changed.");
            return;
        }
        g_key_file_set_boolean(preferences_key_file(editor->preferences), "Appearance", "Mode7Font", use_mode7);
    } else if (g_str_equal(name, "window-buttons")) {
        const char *layout = g_variant_get_string(value, NULL);
        if (*layout)
            g_key_file_set_string(preferences_key_file(editor->preferences), "Appearance", "Buttons", layout);
        else
            g_key_file_remove_key(preferences_key_file(editor->preferences), "Appearance", "Buttons", NULL);
    } else {
        for (guint i = 0; i < G_N_ELEMENTS(view_toggles); ++i) {
            if (g_str_equal(name, view_toggles[i].name))
                g_key_file_set_boolean(preferences_key_file(editor->preferences), "Appearance", view_toggles[i].key,
                                       g_variant_get_boolean(value));
        }
        if (g_str_equal(name, "custom-header")) {
            GAction *colour = g_action_map_lookup_action(G_ACTION_MAP(editor->window), "header-colour");
            g_simple_action_set_enabled(G_SIMPLE_ACTION(colour), g_variant_get_boolean(value));
        }
    }
    g_simple_action_set_state(action, value);
    apply_appearance(editor);
    editor_save_preferences(editor);
}

/* Open the selected header colour picker and persist an accepted colour. */
static void choose_header_colour(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    Editor *editor = data;
    const char *key = g_variant_get_string(parameter, NULL);
    gboolean background = g_str_equal(key, "HeaderBackground");
    const char *title = background ? "Title Bar Background" : "Title Bar Text and Icons";
    GtkWidget *dialog = gtk_color_chooser_dialog_new(title, window(editor));
    style_dialog(dialog);
    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog), TRUE);

    g_autofree char *saved = g_key_file_get_string(preferences_key_file(editor->preferences), "Appearance", key, NULL);
    GdkRGBA colour;
    if (!saved || !gdk_rgba_parse(&colour, saved))
        gdk_rgba_parse(&colour, background ? "#263445" : "#ffffff");
    gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(dialog), FALSE);
    gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(dialog), &colour);
    gboolean accepted = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK;
    if (accepted)
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(dialog), &colour);
    gtk_widget_destroy(dialog);
    if (accepted) {
        g_autofree char *text = gdk_rgba_to_string(&colour);
        g_key_file_set_string(preferences_key_file(editor->preferences), "Appearance", key, text);
        apply_appearance(editor);
        editor_save_preferences(editor);
    }
}

typedef struct {
    GtkComboBox *presets;
    GtkColorChooser *pickers[2];
    GtkCssProvider *preview_css;
    gboolean dark;
} EditorColourPage;

/* Refresh the sample using the page's current colour choices. */
static void update_colour_preview(EditorColourPage *page)
{
    GdkRGBA colours[2];
    for (guint i = 0; i < 2; ++i)
        gtk_color_chooser_get_rgba(page->pickers[i], &colours[i]);
    g_autofree char *background = rgb_hex(&colours[0]);
    g_autofree char *text = rgb_hex(&colours[1]);
    g_autofree char *css = g_strdup_printf(
        "textview.tarbo-colour-preview, textview.tarbo-colour-preview text {"
        "background-image: none; background-color: %s; color: %s; }", background, text);
    gtk_css_provider_load_from_data(page->preview_css, css, -1, NULL);
}

/* Apply the selected preset to both pickers. */
static void colour_preset_changed(GtkComboBox *box, gpointer data)
{
    EditorColourPage *page = data;
    int active = gtk_combo_box_get_active(box);
    if (active > 0) {
        GdkRGBA colours[2];
        palette_colours(active - 1, page->dark, colours);
        for (guint i = 0; i < 2; ++i)
            gtk_color_chooser_set_rgba(page->pickers[i], &colours[i]);
    }
    update_colour_preview(page);
}

/* Mark a hand-picked pair as custom. */
static void editor_colour_picked(GtkColorButton *button, gpointer data)
{
    (void)button;
    EditorColourPage *page = data;
    gtk_combo_box_set_active(page->presets, 0);
    update_colour_preview(page);
}

/* Restore the mode's default palette in the draft settings. */
static void reset_editor_colours(GtkButton *button, gpointer data)
{
    (void)button;
    EditorColourPage *page = data;
    gtk_combo_box_set_active(page->presets, EDITOR_PALETTE_DEFAULT + 1);
}

/* Add a sample fragment with optional syntax formatting. */
static void insert_colour_sample(GtkTextBuffer *buffer, const char *text, GtkTextTag *tag)
{
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buffer, &end);
    if (tag)
        gtk_text_buffer_insert_with_tags(buffer, &end, text, -1, tag, NULL);
    else
        gtk_text_buffer_insert(buffer, &end, text, -1);
}

/* Build the controls and formatted preview for one appearance mode. */
static GtkWidget *build_editor_colour_page(Editor *editor, EditorColourPage *page)
{
    GtkWidget *grid = gtk_grid_new();
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    const char *labels[] = {"_Preset", "_Background", "Default _Text"};
    GtkWidget *combo = gtk_combo_box_text_new();
    page->presets = GTK_COMBO_BOX(combo);
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), "Custom");
    for (guint i = 0; i < G_N_ELEMENTS(editor_palettes); ++i)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), editor_palettes[i].name);
    GdkRGBA colours[2];
    read_editor_colours(preferences_key_file(editor->preferences), page->dark, colours);
    GtkWidget *controls[] = {combo, gtk_color_button_new_with_rgba(&colours[0]),
                                   gtk_color_button_new_with_rgba(&colours[1])};
    for (guint i = 0; i < G_N_ELEMENTS(controls); ++i) {
        GtkWidget *label = gtk_label_new_with_mnemonic(labels[i]);
        gtk_widget_set_halign(label, GTK_ALIGN_START);
        gtk_label_set_mnemonic_widget(GTK_LABEL(label), controls[i]);
        gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), controls[i], 1, i, 1, 1);
    }
    for (guint i = 0; i < 2; ++i) {
        page->pickers[i] = GTK_COLOR_CHOOSER(controls[i + 1]);
        gtk_color_chooser_set_use_alpha(page->pickers[i], FALSE);
        g_signal_connect(controls[i + 1], "color-set", G_CALLBACK(editor_colour_picked), page);
    }
    GtkWidget *reset = gtk_button_new_with_mnemonic("_Reset to Default");
    gtk_grid_attach(GTK_GRID(grid), reset, 1, 3, 1, 1);
    g_signal_connect(reset, "clicked", G_CALLBACK(reset_editor_colours), page);

    GtkWidget *sample = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(sample), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(sample), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(sample), TRUE);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(sample), 8);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(sample), 8);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(sample), 8);
    gtk_widget_set_hexpand(sample, TRUE);
    gtk_grid_attach(GTK_GRID(grid), sample, 0, 4, 2, 1);
    GtkStyleContext *context = gtk_widget_get_style_context(sample);
    gtk_style_context_add_class(context, "tarbo-colour-preview");
    page->preview_css = gtk_css_provider_new();
    gtk_style_context_add_provider(context, GTK_STYLE_PROVIDER(page->preview_css),
                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(page->preview_css);

    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(sample));
    GtkTextTag *comment = gtk_text_buffer_create_tag(buffer, NULL, NULL);
    GtkTextTag *keyword = gtk_text_buffer_create_tag(buffer, NULL, "weight", PANGO_WEIGHT_BOLD, NULL);
    GtkTextTag *selected = gtk_text_buffer_create_tag(buffer, NULL,
        "foreground", "#ffffff", "background", selection_background(page->dark), NULL);
    GtkSourceStyleScheme *scheme = gtk_source_style_scheme_manager_get_scheme(editor->schemes,
        page->dark ? "tarbo-dark-grey" : "classic");
    if (scheme) {
        GtkSourceStyle *style = gtk_source_style_scheme_get_style(scheme, "def:comment");
        if (style)
            gtk_source_style_apply(style, comment);
        style = gtk_source_style_scheme_get_style(scheme, "def:keyword");
        if (style)
            gtk_source_style_apply(style, keyword);
    }
    insert_colour_sample(buffer, "/* Sample comment */\n", comment);
    insert_colour_sample(buffer, "return", keyword);
    insert_colour_sample(buffer, " value;\n", NULL);
    insert_colour_sample(buffer, "Selected text", selected);

    int preset = 0;
    for (guint i = 0; i < G_N_ELEMENTS(editor_palettes); ++i) {
        GdkRGBA pair[2];
        palette_colours(i, page->dark, pair);
        if (gdk_rgba_equal(&colours[0], &pair[0]) && gdk_rgba_equal(&colours[1], &pair[1]))
            preset = i + 1;
    }
    gtk_combo_box_set_active(page->presets, preset);
    g_signal_connect(combo, "changed", G_CALLBACK(colour_preset_changed), page);
    update_colour_preview(page);
    return grid;
}

/* Edit both mode palettes and apply them to tabs using Follow appearance. */
static void choose_editor_colours(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    Editor *editor = data;
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Editor Colours", window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL,
        "_Save", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(dialog);
    gtk_style_context_add_class(gtk_widget_get_style_context(dialog), "tarbo-editor-colours");
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *label = gtk_label_new("These colours apply to the Follow appearance scheme.");
    gtk_widget_set_margin_top(label, 8);
    gtk_box_pack_start(GTK_BOX(content), label, FALSE, FALSE, 0);
    GtkWidget *modes = gtk_notebook_new();
    gtk_box_pack_start(GTK_BOX(content), modes, TRUE, TRUE, 8);
    EditorColourPage pages[2] = {{.dark = FALSE}, {.dark = TRUE}};
    for (guint i = 0; i < G_N_ELEMENTS(pages); ++i)
        gtk_notebook_append_page(GTK_NOTEBOOK(modes), build_editor_colour_page(editor, &pages[i]),
                                 gtk_label_new(i ? "Dark" : "Light"));
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(dialog);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(modes), preference_enabled(editor, "Dark", TRUE));
    gboolean accepted = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
    if (accepted) {
        for (guint mode = 0; mode < G_N_ELEMENTS(pages); ++mode) {
            for (guint i = 0; i < 2; ++i) {
                GdkRGBA colour;
                gtk_color_chooser_get_rgba(pages[mode].pickers[i], &colour);
                g_autofree char *value = rgb_hex(&colour);
                g_key_file_set_string(preferences_key_file(editor->preferences), "Appearance", editor_colour_keys[mode][i], value);
            }
        }
    }
    gtk_widget_destroy(dialog);
    if (!accepted || !editor->window)
        return;

    editor_save_preferences(editor);
    g_autoptr(GError) error = NULL;
    if (!write_appearance_schemes(editor, &error)) {
        editor_show_error(editor, "Could not apply editor colours", error->message);
        return;
    }
    gtk_source_style_scheme_manager_force_rescan(editor->schemes);
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i)
        apply_scheme(document_at(editor, i));
}

/* Register a stateful window action handled by the View settings callback. */
static void add_view_action(Editor *editor, const char *name, const GVariantType *parameter, GVariant *state)
{
    g_autoptr(GSimpleAction) action = g_simple_action_new_stateful(name, parameter, state);
    g_signal_connect(action, "change-state", G_CALLBACK(change_view_setting), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(action));
}

/* Add a menu choice that passes a specific string value to a View action. */
static void add_view_choice(GMenu *menu, const char *label, const char *action, const char *value)
{
    g_autoptr(GMenuItem) item = g_menu_item_new(label, NULL);
    g_menu_item_set_action_and_target(item, action, "s", value);
    g_menu_append_item(menu, item);
}

/* Populate the appearance, window button, font, and visibility controls. */
GMenu *build_view_menu(Editor *editor)
{
    GMenu *menu = g_menu_new();
    g_autoptr(GSimpleAction) zoom_action = g_simple_action_new_stateful("zoom-level",
        G_VARIANT_TYPE_INT32, g_variant_new_int32(zoom_levels[editor->zoom_index]));
    g_signal_connect(zoom_action, "change-state", G_CALLBACK(change_editor_zoom), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(zoom_action));
    g_autoptr(GMenu) zoom = g_menu_new();
    for (guint i = 0; i < G_N_ELEMENTS(zoom_levels); ++i) {
        g_autofree char *label = g_strdup_printf("%d%%", zoom_levels[i]);
        g_autoptr(GMenuItem) item = g_menu_item_new(label, NULL);
        g_menu_item_set_action_and_target(item, "win.zoom-level", "i", zoom_levels[i]);
        g_menu_append_item(zoom, item);
    }
    g_menu_append_submenu(menu, "Zoom", G_MENU_MODEL(zoom));

    add_view_action(editor, "appearance-mode", G_VARIANT_TYPE_STRING,
                    g_variant_new_string(preference_enabled(editor, "Dark", TRUE) ? "dark" : "light"));
    g_autoptr(GMenu) mode = g_menu_new();
    add_view_choice(mode, "Light", "win.appearance-mode", "light");
    add_view_choice(mode, "Dark", "win.appearance-mode", "dark");
    g_menu_append_submenu(menu, "Appearance Mode", G_MENU_MODEL(mode));
    g_autoptr(GSimpleAction) editor_colours = g_simple_action_new("editor-colours", NULL);
    g_signal_connect(editor_colours, "activate", G_CALLBACK(choose_editor_colours), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(editor_colours));
    g_menu_append(menu, "Editor Colours…", "win.editor-colours");

    const char *font = editor->mode7_available &&
        preference_enabled(editor, "Mode7Font", FALSE) ? "mode7" : "default";
    add_view_action(editor, "editor-font", G_VARIANT_TYPE_STRING, g_variant_new_string(font));
    g_autoptr(GMenu) fonts = g_menu_new();
    add_view_choice(fonts, "Default Monospace", "win.editor-font", "default");
    add_view_choice(fonts, "Mode 7", "win.editor-font", "mode7");
    g_menu_append_submenu(menu, "Editor Font", G_MENU_MODEL(fonts));

    g_autofree char *layout = g_key_file_get_string(preferences_key_file(editor->preferences), "Appearance", "Buttons", NULL);
    const char *choice = "";
    g_autoptr(GMenu) buttons = g_menu_new();
    for (guint i = 0; i < G_N_ELEMENTS(button_layouts); ++i) {
        const char *value = button_layouts[i].value;
        if (g_strcmp0(layout, value) == 0)
            choice = value;
        add_view_choice(buttons, button_layouts[i].label, "win.window-buttons", value);
    }
    add_view_action(editor, "window-buttons", G_VARIANT_TYPE_STRING, g_variant_new_string(choice));
    g_menu_append_submenu(menu, "Window Buttons", G_MENU_MODEL(buttons));

    g_autoptr(GMenu) header = g_menu_new();
    g_autoptr(GMenu) visibility = g_menu_new();
    add_view_action(editor, "word-wrap", NULL, g_variant_new_boolean(FALSE));
    g_menu_append(visibility, "Word Wrap", "win.word-wrap");
    add_view_action(editor, "show-whitespace", NULL, g_variant_new_boolean(FALSE));
    g_menu_append(visibility, "Show Whitespace", "win.show-whitespace");
    for (guint i = 0; i < G_N_ELEMENTS(view_toggles); ++i) {
        gboolean enabled = preference_enabled(editor, view_toggles[i].key, view_toggles[i].fallback);
        add_view_action(editor, view_toggles[i].name, NULL, g_variant_new_boolean(enabled));
        g_autofree char *action = g_strconcat("win.", view_toggles[i].name, NULL);
        GMenu *target = g_str_equal(view_toggles[i].name, "show-editor-outline") ? menu :
            g_str_equal(view_toggles[i].name, "custom-header") ? header : visibility;
        g_menu_append(target, view_toggles[i].label, action);
    }
    g_autoptr(GSimpleAction) colour = g_simple_action_new("header-colour", G_VARIANT_TYPE_STRING);
    g_signal_connect(colour, "activate", G_CALLBACK(choose_header_colour), editor);
    g_simple_action_set_enabled(colour, preference_enabled(editor, "CustomHeader", FALSE));
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(colour));
    add_view_choice(header, "Title Bar Background…", "win.header-colour", "HeaderBackground");
    add_view_choice(header, "Title Bar Text and Icons…", "win.header-colour", "HeaderForeground");
    add_view_action(editor, "festive", NULL, g_variant_new_boolean(
        festive_preference_enabled(preferences_key_file(editor->preferences))));
    g_menu_append(header, "Festive", "win.festive");

    if (editor->festive_testing) {
        g_autoptr(GSimpleAction) festive_test = g_simple_action_new("festive-test", NULL);
        g_signal_connect(festive_test, "activate", G_CALLBACK(festive_test_dialog), editor);
        g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(festive_test));
    }
    g_menu_append_section(menu, NULL, G_MENU_MODEL(header));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(visibility));
    return menu;
}

/* Install the screen-wide providers before creating the View actions. */
void appearance_init_window(Editor *editor)
{
    editor->css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(gtk_widget_get_screen(editor->window),
        GTK_STYLE_PROVIDER(editor->css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    editor->festive_config = festive_config_load();
    editor->festive_test_mode = FESTIVE_AUTOMATIC;
    editor->festive_clock = g_timeout_add_seconds(60, refresh_festive, editor);
    editor->zoom_index = ZOOM_DEFAULT;
    editor->zoom_css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(gtk_widget_get_screen(editor->window),
        GTK_STYLE_PROVIDER(editor->zoom_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}

/* Attach Ctrl+0 handling to the window after registering its shortcuts. */
void appearance_attach_window_zoom(Editor *editor)
{
    g_autoptr(GtkAccelGroup) zoom_accels = gtk_accel_group_new();
    gtk_accel_group_connect(zoom_accels, GDK_KEY_0, GDK_CONTROL_MASK, 0,
        g_cclosure_new(G_CALLBACK(editor_zoom_accelerator), editor, NULL));
    gtk_accel_group_connect(zoom_accels, GDK_KEY_KP_0, GDK_CONTROL_MASK, 0,
        g_cclosure_new(G_CALLBACK(editor_zoom_accelerator), editor, NULL));
    gtk_window_add_accel_group(window(editor), zoom_accels);
    GtkEventController *zoom_key = gtk_event_controller_key_new(editor->window);
    gtk_event_controller_set_propagation_phase(zoom_key, GTK_PHASE_CAPTURE);
    g_signal_connect(zoom_key, "key-pressed", G_CALLBACK(editor_zoom_key_pressed), editor);
    g_object_set_data_full(G_OBJECT(editor->window), "tarbo-zoom-key", zoom_key, g_object_unref);
}

/* Attach the zoom handlers to a newly created document. */
void appearance_attach_document_zoom(Document *doc)
{
    GtkWidget *view = GTK_WIDGET(doc->view);
    Editor *editor = doc->editor;
    gtk_widget_add_events(view, GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(view, "scroll-event", G_CALLBACK(editor_zoom_scrolled), editor);
    g_signal_connect(view, "key-press-event", G_CALLBACK(editor_zoom_view_key), editor);
}

/* Detach and release only the two window appearance providers. */
void appearance_clear_window(Editor *editor, GtkWidget *widget)
{
    if (editor->festive_clock) {
        g_source_remove(editor->festive_clock);
        editor->festive_clock = 0;
    }
    g_clear_pointer(&editor->festive_config, g_key_file_unref);
    editor->festive_test_mode = FESTIVE_AUTOMATIC;
    gtk_style_context_remove_provider_for_screen(gtk_widget_get_screen(widget), GTK_STYLE_PROVIDER(editor->css));
    gtk_style_context_remove_provider_for_screen(gtk_widget_get_screen(widget), GTK_STYLE_PROVIDER(editor->zoom_css));
    g_clear_object(&editor->zoom_css);
    g_clear_object(&editor->css);
}

/* Materialise bundled and generated colour schemes after profile generation. */
void appearance_prepare_schemes(Editor *editor)
{
    write_bundled_schemes(editor->generated_profiles);
    g_autoptr(GError) error = NULL;
    if (!write_appearance_schemes(editor, &error))
        g_warning("Could not prepare editor colours: %s", error->message);
}

/* Refresh the available schemes without firing a preference save. */
void appearance_refresh_scheme_picker(Editor *editor)
{
    editor->updating_scheme = TRUE;
    gtk_combo_box_text_remove_all(editor->scheme_picker);
    gtk_combo_box_text_append(editor->scheme_picker, "", "Follow appearance");
    const char *const *ids = gtk_source_style_scheme_manager_get_scheme_ids(editor->schemes);
    for (guint i = 0; ids && ids[i]; ++i) {
        if (g_str_has_prefix(ids[i], PROFILE_PREFIX) ||
            g_str_equal(ids[i], APPEARANCE_LIGHT) || g_str_equal(ids[i], APPEARANCE_DARK))
            continue;
        GtkSourceStyleScheme *scheme = gtk_source_style_scheme_manager_get_scheme(editor->schemes, ids[i]);
        gtk_combo_box_text_append(editor->scheme_picker, ids[i], gtk_source_style_scheme_get_name(scheme));
    }
    g_autofree char *scheme = g_key_file_get_string(preferences_key_file(editor->preferences), "Appearance", "Scheme", NULL);
    if (!scheme || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(editor->scheme_picker), scheme))
        gtk_combo_box_set_active(GTK_COMBO_BOX(editor->scheme_picker), 0);
    editor->updating_scheme = FALSE;
}

/* Connect the scheme change action after the picker has been created. */
void appearance_connect_scheme_picker(Editor *editor)
{
    g_signal_connect(editor->scheme_picker, "changed", G_CALLBACK(scheme_changed), editor);
}

