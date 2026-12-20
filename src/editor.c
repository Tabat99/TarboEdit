/*
 * TarboEdit application, tab lifecycle, file I/O, menus, and appearance. Each
 * notebook page owns one Document. The Editor coordinates the shared window
 * controls and delegates syntax generation, folding, search, and text
 * conversion to their own modules.
 */

#include <gtksourceview/gtksource.h>
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <errno.h>

#ifdef G_OS_WIN32
#include <windows.h>
#else
#include <signal.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <fontconfig/fontconfig.h>
#include <pango/pangofc-fontmap.h>
#endif

#include "dialog-chrome.h"
#ifdef TARBOEDIT_LINUX_DEFAULTS
#include "file-defaults.h"
#endif
#include "about.h"
#include "folding.h"
#include "hover-menu.h"
#include "line-ops.h"
#include "language-picker.h"
#include "search.h"
#include "profile.h"
#include "shell-commands.h"
#include "textfile.h"

#define TARBOEDIT_WINDOW_TITLE TARBOEDIT_NAME " " TARBOEDIT_VERSION

typedef struct {
    GtkApplication *application;
    GtkWidget *window;
    GtkHeaderBar *header;
    GtkNotebook *notebook;
    GtkFlowBox *tab_strip;
    GtkScrolledWindow *tab_scroll;
    guint tab_layout_idle;
    gboolean tab_fullscreen_requested;
    GtkMenuButton *language_picker;
    GtkLabel *language_label;
    GtkComboBoxText *scheme_picker;
    GtkWidget *toolbar;
    GtkWidget *status;
    GtkLabel *document_status;
    GtkLabel *language_status;
    GtkWidget *line_ending_button;
    GtkCssProvider *css;
    GtkCssProvider *zoom_css;
    int zoom_index;
    double zoom_scroll;
    GtkSourceLanguageManager *languages;
    GtkSourceStyleSchemeManager *schemes;
    GKeyFile *preferences;
    GKeyFile *saved_preferences;
    char *recovery_name;
    char *recovered_name;
    GMenu *recent_files;
    GQueue closed_tabs;
    guint session_checkpoint;
    GCancellable *session_write;
    gboolean session_ready;
    gboolean restoring_session;
    char *config_dir;
    char *language_dir;
    char *scheme_dir;
    char *generated_profiles;
    char *font_dir;
    char *font_file;
    gboolean mode7_available;
    gboolean updating_scheme;
    SearchPreferences search;
} Editor;

typedef struct {
    Editor *editor;
    GtkWidget *page;
    GtkWidget *label;
    GtkFlowBoxChild *tab;
    GtkInfoBar *file_notice;
    GtkLabel *file_notice_text;
    GtkSourceView *view;
    GtkCssProvider *scheme_css;
    GtkSourceBuffer *buffer;
    GFile *file;
    GFileMonitor *monitor;
    GCancellable *file_check;
    guint file_check_timeout;
    gboolean external_change;
    char *etag;
    char *language;
    TextEncoding encoding;
    TextEncoding disk_encoding;
    guint line_ending_update;
    const char *line_ending;
} Document;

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

static void schedule_session_checkpoint(Editor *editor);
static void watch_document_file(Document *doc);
static void remember_closed_tab(Document *doc);
static void reload_file_notice(GtkInfoBar *bar, int response, gpointer data);
static void schedule_tab_layout(Editor *editor);
static gboolean tab_context_menu(GtkWidget *tab, GdkEventButton *event, gpointer data);

/*
 * Extract the embedded face and register it with the current process's font
 * backend.
 */
static gboolean load_mode7(Editor *editor)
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
static void remove_mode7(Editor *editor)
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

/* Return the document associated with a notebook page index. */
static Document *document_at(Editor *editor, int index)
{
    GtkWidget *page = index >= 0 ? gtk_notebook_get_nth_page(editor->notebook, index) : NULL;
    return page ? g_object_get_data(G_OBJECT(page), "document") : NULL;
}

/* Return the selected document, or NULL when no page is selected. */
static Document *current_document(Editor *editor)
{
    return document_at(editor, gtk_notebook_get_current_page(editor->notebook));
}

/* Get the application window as a GtkWindow for dialog and window APIs. */
static GtkWindow *window(Editor *editor)
{
    return GTK_WINDOW(editor->window);
}

/* Show an error and its detail in a modal message dialog. */
static void show_error(Editor *editor, const char *title, const char *detail)
{
    GtkWidget *dialog = gtk_message_dialog_new(window(editor), GTK_DIALOG_MODAL |
        GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", title);
    style_dialog(dialog);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", detail);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

/* Read an appearance flag, using the supplied default when the key is absent. */
static gboolean preference_enabled(Editor *editor, const char *key, gboolean fallback)
{
    if (!g_key_file_has_key(editor->preferences, "Appearance", key, NULL))
        return fallback;
    return g_key_file_get_boolean(editor->preferences, "Appearance", key, NULL);
}

/*
 * Apply the Mode 7 style only when the face loaded and the user selected
 * it.
 */
static void apply_editor_font(Document *doc)
{
    GtkStyleContext *style = gtk_widget_get_style_context(GTK_WIDGET(doc->view));
    if (doc->editor->mode7_available && preference_enabled(doc->editor, "Mode7Font", FALSE))
        gtk_style_context_add_class(style, "tarbo-mode7");
    else
        gtk_style_context_remove_class(style, "tarbo-mode7");
}

/* Apply only this instance's changed keys to the latest shared settings. */
static void merge_preferences(GKeyFile *latest, GKeyFile *current, GKeyFile *saved)
{
    g_auto(GStrv) groups = g_key_file_get_groups(current, NULL);
    for (guint i = 0; groups[i]; ++i) {
        g_auto(GStrv) keys = g_key_file_get_keys(current, groups[i], NULL, NULL);
        for (guint j = 0; keys && keys[j]; ++j) {
            g_autofree char *now = g_key_file_get_value(current, groups[i], keys[j], NULL);
            g_autofree char *before = g_key_file_get_value(saved, groups[i], keys[j], NULL);
            if (g_strcmp0(now, before) != 0)
                g_key_file_set_value(latest, groups[i], keys[j], now);
        }
    }
    g_auto(GStrv) old_groups = g_key_file_get_groups(saved, NULL);
    for (guint i = 0; old_groups[i]; ++i) {
        g_auto(GStrv) keys = g_key_file_get_keys(saved, old_groups[i], NULL, NULL);
        for (guint j = 0; keys && keys[j]; ++j) {
            if (!g_key_file_has_key(current, old_groups[i], keys[j], NULL))
                g_key_file_remove_key(latest, old_groups[i], keys[j], NULL);
        }
    }
}

/* Lock the shared preferences across processes for a read/merge/write transaction. */
#ifdef G_OS_WIN32
typedef HANDLE PreferencesLock;
#define INVALID_PREFERENCES_LOCK INVALID_HANDLE_VALUE
#else
typedef int PreferencesLock;
#define INVALID_PREFERENCES_LOCK (-1)
#endif

static PreferencesLock lock_preferences(const char *path)
{
#ifdef G_OS_WIN32
    g_autofree gunichar2 *name = g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
    if (!name)
        return INVALID_PREFERENCES_LOCK;
    HANDLE lock = CreateFileW((LPCWSTR)name, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    OVERLAPPED region = {0};
    if (lock != INVALID_HANDLE_VALUE && !LockFileEx(lock, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &region)) {
        CloseHandle(lock);
        return INVALID_PREFERENCES_LOCK;
    }
#else
    int lock = g_open(path, O_CREAT | O_RDWR, 0600);
    int result;
    if (lock < 0)
        return INVALID_PREFERENCES_LOCK;
    do {
        result = flock(lock, LOCK_EX);
    } while (result < 0 && errno == EINTR);
    if (result < 0) {
        g_close(lock, NULL);
        return INVALID_PREFERENCES_LOCK;
    }
#endif
    return lock;
}

/* Closing the handle releases the operating system lock, including after a crash. */
static void unlock_preferences(PreferencesLock lock)
{
#ifdef G_OS_WIN32
    CloseHandle(lock);
#else
    g_close(lock, NULL);
#endif
}

/* Merge preferences with the latest disk revision and retry on a concurrent save. */
static gboolean save_preferences(Editor *editor)
{
    g_autofree char *path = g_build_filename(editor->config_dir, "preferences.ini", NULL);
    g_autofree char *lock_path = g_build_filename(editor->config_dir, "preferences.lock", NULL);
    PreferencesLock lock = lock_preferences(lock_path);
    if (lock == INVALID_PREFERENCES_LOCK) {
        show_error(editor, "Could not save preferences", "Could not lock the preference file.");
        return FALSE;
    }
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GError) error = NULL;
    for (guint attempt = 0; attempt < 3; ++attempt) {
        g_clear_error(&error);
        g_autoptr(GKeyFile) latest = g_key_file_new();
        g_autofree char *contents = NULL;
        g_autofree char *etag = NULL;
        gsize length;
        if (g_file_load_contents(file, NULL, &contents, &length, &etag, &error)) {
            if (!g_key_file_load_from_data(latest, contents, length, G_KEY_FILE_KEEP_COMMENTS, &error))
                break;
        } else if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
            break;
        } else {
            g_clear_error(&error);
        }
        merge_preferences(latest, editor->preferences, editor->saved_preferences);
        g_autofree char *data = g_key_file_to_data(latest, &length, NULL);
        if (g_file_replace_contents(file, data, length, etag, FALSE, G_FILE_CREATE_PRIVATE,
                                    NULL, NULL, &error)) {
            g_autofree char *snapshot = g_key_file_to_data(editor->preferences, &length, NULL);
            g_key_file_unref(editor->saved_preferences);
            editor->saved_preferences = g_key_file_new();
            g_key_file_load_from_data(editor->saved_preferences, snapshot, length, G_KEY_FILE_NONE, NULL);
            unlock_preferences(lock);
            return TRUE;
        }
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG))
            break;
    }
    unlock_preferences(lock);
    show_error(editor, "Could not save preferences", error->message);
    return FALSE;
}

/* Use the document background in the right gutter and scroll area. */
static void apply_scheme_edges(Document *doc, GtkSourceStyleScheme *scheme)
{
    GtkSourceStyle *style = scheme ? gtk_source_style_scheme_get_style(scheme, "text") : NULL;
    g_autofree char *background = NULL;
    gboolean background_set = FALSE;
    if (style)
        g_object_get(style, "background", &background, "background-set", &background_set, NULL);
    GdkRGBA colour;
    if ((!background_set || !background || !gdk_rgba_parse(&colour, background)) &&
        !gtk_style_context_lookup_color(gtk_widget_get_style_context(GTK_WIDGET(doc->view)),
                                        "theme_base_color", &colour)) {
        gtk_css_provider_load_from_data(doc->scheme_css, "", -1, NULL);
        return;
    }

    g_autofree char *value = gdk_rgba_to_string(&colour);
    g_autofree char *css = g_strdup_printf(
        "textview.tarbo-document border.right, scrolledwindow.tarbo-document-scroll,"
        "scrollbar, scrollbar trough {"
        "background-image: none; background-color: %s; border-color: %s; }", value, value);
    gtk_css_provider_load_from_data(doc->scheme_css, css, -1, NULL);
}

/*
 * Resolve the explicit, language-specific, or appearance-default syntax
 * palette.
 */
static void apply_scheme(Document *doc)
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

/*
 * Resolve the document language from its override or filename, then update
 * its colours.
 */
static void apply_language(Document *doc)
{
    GtkSourceLanguage *language = NULL;
    if (doc->language && !g_str_equal(doc->language, "plain-text")) {
        language = gtk_source_language_manager_get_language(doc->editor->languages, doc->language);
        if (!language)
            g_clear_pointer(&doc->language, g_free);
    }
    if (!doc->language && doc->file) {
        g_autofree char *name = g_file_get_basename(doc->file);
        language = gtk_source_language_manager_guess_language(doc->editor->languages, name, NULL);
    }
    gtk_source_buffer_set_language(doc->buffer, language);
    const char *width = language ? gtk_source_language_get_metadata(language, "tarbo-tab-width") : NULL;
    guint64 tabs = width ? g_ascii_strtoull(width, NULL, 10) : 0;
    gtk_source_view_set_tab_width(doc->view, tabs >= 1 && tabs <= 32 ? tabs : 4);
    gtk_source_view_set_insert_spaces_instead_of_tabs(doc->view, language &&
        g_strcmp0(gtk_source_language_get_metadata(language, "tarbo-indent-style"), "spaces") == 0);
    apply_scheme(doc);
}

/*
 * Refresh the Caps Lock, Num Lock, and Scroll Lock labels from the current
 * keymap.
 */
static void refresh_lock_status(GdkKeymap *keymap, GtkLabel *label)
{
    g_autofree char *text = g_strdup_printf("Caps Lock %s   ·   Num Lock %s   ·   Scroll Lock %s",
        gdk_keymap_get_caps_lock_state(keymap) ? "On" : "Off",
        gdk_keymap_get_num_lock_state(keymap) ? "On" : "Off",
        gdk_keymap_get_scroll_lock_state(keymap) ? "On" : "Off");
    gtk_label_set_text(label, text);
}

#ifdef G_OS_WIN32
/* Refresh lock status on Windows when focus changes or a lock key is pressed. */
static gboolean refresh_win32_lock_status(GtkWidget *widget, GdkEvent *event, GtkLabel *label)
{
    guint key;
    if (gdk_event_get_event_type(event) == GDK_FOCUS_CHANGE ||
        (gdk_event_get_keyval(event, &key) &&
         (key == GDK_KEY_Caps_Lock || key == GDK_KEY_Num_Lock || key == GDK_KEY_Scroll_Lock))) {
        GdkKeymap *keymap = gdk_keymap_get_for_display(gtk_widget_get_display(widget));
        refresh_lock_status(keymap, label);
    }
    return GDK_EVENT_PROPAGATE;
}
#endif

/* Update the active tab's cursor position, encoding, and language indicators. */
static void refresh_status(Document *doc)
{
    Editor *editor = doc->editor;
    if (doc != current_document(editor))
        return;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
    GtkSourceLanguage *language = gtk_source_buffer_get_language(doc->buffer);
    g_autofree char *status = g_strdup_printf("Ln %d, Col %d   ·   %s",
        gtk_text_iter_get_line(&cursor) + 1, gtk_text_iter_get_line_offset(&cursor) + 1,
        textfile_encoding_name(doc->encoding));
    gtk_label_set_text(editor->document_status, status);
    gtk_label_set_text(editor->language_status, language ? gtk_source_language_get_name(language) : "Plain text");
}

/* Display the cached line-ending classification, computing it if needed. */
static void refresh_line_ending(Document *doc)
{
    if (!doc->line_ending)
        doc->line_ending = line_ending_name(GTK_TEXT_BUFFER(doc->buffer));
    gtk_button_set_label(GTK_BUTTON(doc->editor->line_ending_button), doc->line_ending);
}

/*
 * Refresh a pending line-ending classification if its document is still
 * active.
 */
static gboolean update_line_ending(gpointer data)
{
    Document *doc = data;
    doc->line_ending_update = 0;
    if (doc == current_document(doc->editor) && !doc->line_ending)
        refresh_line_ending(doc);
    return G_SOURCE_REMOVE;
}

/* Invalidate the classification and defer scanning until typing pauses. */
static void document_text_changed(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer;
    Document *doc = data;
    if (doc->line_ending_update)
        g_source_remove(doc->line_ending_update);
    doc->line_ending = NULL;
    doc->line_ending_update = g_timeout_add(180, update_line_ending, doc);
    schedule_session_checkpoint(doc->editor);
}

/* Include pending output encoding changes when checking for unsaved work. */
static gboolean document_modified(Document *doc)
{
    return doc->encoding != doc->disk_encoding ||
           gtk_text_buffer_get_modified(GTK_TEXT_BUFFER(doc->buffer));
}

/* Reserve enough space for the first four characters and an ellipsis. */
static void set_tab_title(GtkWidget *label, const char *title)
{
    if (g_str_equal(gtk_label_get_text(GTK_LABEL(label)), title) &&
        gtk_widget_get_allocated_width(label) > 1)
        return;
    gtk_label_set_text(GTK_LABEL(label), title);
    g_autofree char *prefix = g_utf8_substring(title, 0, MIN(4, g_utf8_strlen(title, -1)));
    g_autofree char *sample = g_strconcat(prefix, "…", NULL);
    g_autoptr(PangoLayout) layout = gtk_widget_create_pango_layout(label, sample);
    int width;
    pango_layout_get_pixel_size(layout, &width, NULL);
    gtk_widget_set_size_request(label, width, -1);
}

/*
 * Synchronise the tab title, modified marker, tooltip, and active document
 * controls.
 */
static void refresh_document(Document *doc)
{
    Editor *editor = doc->editor;
    g_autofree char *name = doc->file ? g_file_get_basename(doc->file) : g_strdup("Untitled");
    g_autofree char *display = g_filename_display_name(name);
    GtkSourceLanguage *language = gtk_source_buffer_get_language(doc->buffer);
    const char *language_name = language ? gtk_source_language_get_name(language) : NULL;
    const char *modified = document_modified(doc) ? " •" : "";
    g_autofree char *title = language_name ? g_strdup_printf("%s (%s)%s", display, language_name, modified)
                                          : g_strdup_printf("%s%s", display, modified);
    set_tab_title(doc->label, title);
    g_autofree char *path = doc->file ? g_file_get_parse_name(doc->file) : NULL;
    gtk_widget_set_tooltip_text(GTK_WIDGET(doc->tab), path ? path : title);
    schedule_tab_layout(editor);

    if (doc != current_document(editor))
        return;

    GActionMap *actions = G_ACTION_MAP(editor->window);
    GAction *whitespace = g_action_map_lookup_action(actions, "show-whitespace");
    GtkSourceSpaceDrawer *drawer = gtk_source_view_get_space_drawer(doc->view);
    g_simple_action_set_state(G_SIMPLE_ACTION(whitespace),
        g_variant_new_boolean(gtk_source_space_drawer_get_enable_matrix(drawer)));
    GAction *wrap = g_action_map_lookup_action(actions, "word-wrap");
    g_simple_action_set_state(G_SIMPLE_ACTION(wrap),
        g_variant_new_boolean(gtk_text_view_get_wrap_mode(GTK_TEXT_VIEW(doc->view)) != GTK_WRAP_NONE));

    refresh_status(doc);
    if (doc->line_ending || !doc->line_ending_update)
        refresh_line_ending(doc);
    else
        gtk_button_set_label(GTK_BUTTON(editor->line_ending_button), "Checking EOL…");
    /* The action tracks the tab's mode. Automatic still shows its inferred language. */
    const char *mode = doc->language ? doc->language : "";
    GAction *action = g_action_map_lookup_action(actions, "set-language");
    g_simple_action_set_state(G_SIMPLE_ACTION(action), g_variant_new_string(mode));
    const char *label = language_picker_name(editor->languages, mode);
    g_autofree char *automatic = !*mode && language_name ?
        g_strdup_printf("Automatic (%s)", language_name) : NULL;
    gtk_label_set_text(editor->language_label, automatic ? automatic : label);
}

/* Refresh the tab display when the document's modified state changes. */
static void buffer_updated(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer;
    refresh_document(data);
}

/* Update cursor-dependent status after the insert mark moves. */
static void cursor_updated(GObject *buffer, GParamSpec *property, gpointer data)
{
    (void)buffer;
    (void)property;
    refresh_status(data);
}

/* Find the open tab for a GFile so repeated opens reuse the same document. */
static Document *find_document(Editor *editor, GFile *file)
{
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
        Document *doc = document_at(editor, i);
        if (doc && doc->file && g_file_equal(doc->file, file))
            return doc;
    }
    return NULL;
}

/* Make the document current and give its editor keyboard focus. */
static void select_document(Document *doc)
{
    Editor *editor = doc->editor;
    gtk_notebook_set_current_page(editor->notebook, gtk_notebook_page_num(editor->notebook, doc->page));
    if (doc->tab && gtk_widget_get_parent(GTK_WIDGET(doc->tab)))
        gtk_flow_box_select_child(editor->tab_strip, doc->tab);
    gtk_widget_grab_focus(GTK_WIDGET(doc->view));
}

/* Capture the destination revision before asking permission to overwrite it. */
static gboolean confirm_save_target(Editor *editor, GFile *file, char **etag, gboolean *create)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GFileInfo) info = g_file_query_info(file,
        G_FILE_ATTRIBUTE_STANDARD_TYPE "," G_FILE_ATTRIBUTE_ETAG_VALUE,
        G_FILE_QUERY_INFO_NONE, NULL, &error);
    if (!info) {
        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
            *create = TRUE;
            return TRUE;
        }
        show_error(editor, "Could not check destination", error->message);
        return FALSE;
    }

    const char *revision = g_file_info_get_etag(info);
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR || !revision || !*revision) {
        show_error(editor, "Could not verify destination",
                   "Choose a new filename or an existing regular file with a verifiable revision.");
        return FALSE;
    }
    *etag = g_strdup(revision);
    g_autofree char *name = g_file_get_parse_name(file);
    GtkWidget *dialog = gtk_message_dialog_new(window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_WARNING,
        GTK_BUTTONS_NONE, "Replace “%s”?", name);
    style_dialog(dialog);
    gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL,
                           "_Replace", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
    int response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    return response == GTK_RESPONSE_ACCEPT && editor->window;
}

/* Create a new destination exclusively, or replace only the approved revision. */
static gboolean write_save_target(GFile *target, const char *data, gsize length,
                                  const char *expected_etag, gboolean create,
                                  char **new_etag, GError **error)
{
    if (!create)
        return g_file_replace_contents(target, data ? data : "", length, expected_etag,
                                       FALSE, G_FILE_CREATE_NONE, new_etag, NULL, error);

    g_autoptr(GFileOutputStream) stream = g_file_create(target, G_FILE_CREATE_NONE, NULL, error);
    if (!stream)
        return FALSE;
    GOutputStream *output = G_OUTPUT_STREAM(stream);
    if (!g_output_stream_write_all(output, data ? data : "", length, NULL, NULL, error) ||
        !g_output_stream_close(output, NULL, error))
        return FALSE;
    *new_etag = g_file_output_stream_get_etag(stream);
    return TRUE;
}

/*
 * Write the buffer in its original encoding, using a chooser when a new path
 * is needed.
 */
static gboolean save_document_to(Document *doc, gboolean save_as, gboolean copy)
{
    Editor *editor = doc->editor;
    g_autoptr(GFile) target = doc->file ? g_object_ref(doc->file) : NULL;
    gboolean chose_target = save_as || !target;
    if (chose_target) {
        GtkWidget *dialog = gtk_file_chooser_dialog_new(copy ? "Save a copy" : "Save document", window(editor),
            GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
        style_dialog(dialog);
        GtkFileChooser *chooser = GTK_FILE_CHOOSER(dialog);
        if (target)
            gtk_file_chooser_set_file(chooser, target, NULL);
        else
            gtk_file_chooser_set_current_name(chooser, "Untitled.txt");
        gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
        gboolean accepted = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
        if (accepted) {
            g_clear_object(&target);
            target = gtk_file_chooser_get_file(chooser);
        }
        gtk_widget_destroy(dialog);
        if (!accepted || !target)
            return FALSE;
    }

    if ((doc->external_change || copy) && doc->file && g_file_equal(doc->file, target)) {
        show_error(editor, "Choose a different path",
                   "The original file cannot be overwritten from this operation.");
        return FALSE;
    }
    Document *existing = find_document(editor, target);
    if (existing && existing != doc) {
        show_error(editor, "Could not save document", "That file is already open in another tab.");
        return FALSE;
    }

    g_autofree char *expected_etag = NULL;
    gboolean create = FALSE;
    if (chose_target) {
        g_autoptr(GtkWidget) page = g_object_ref(doc->page);
        if (!confirm_save_target(editor, target, &expected_etag, &create) ||
            gtk_notebook_page_num(editor->notebook, page) < 0)
            return FALSE;
        if (existing == doc && doc->etag && g_strcmp0(expected_etag, doc->etag) != 0) {
            show_error(editor, "The file changed on disk",
                       "Use Save As to save your edits to a different file.");
            return FALSE;
        }
        existing = find_document(editor, target);
        if (existing && existing != doc) {
            show_error(editor, "Could not save document", "That file is already open in another tab.");
            return FALSE;
        }
    }

    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) bytes = textfile_encode(text, doc->encoding, &error);
    char *etag = NULL;
    if (bytes) {
        gsize length;
        const char *data = g_bytes_get_data(bytes, &length);
        if (write_save_target(target, data, length, chose_target ? expected_etag : doc->etag,
                              create, &etag, &error)) {
            if (copy) {
                g_free(etag);
                return TRUE;
            }
            g_set_object(&doc->file, target);
            g_free(doc->etag);
            doc->etag = etag;
            doc->disk_encoding = doc->encoding;
            watch_document_file(doc);
            apply_language(doc);
            gtk_text_buffer_set_modified(buffer, FALSE);
            refresh_document(doc);
            schedule_session_checkpoint(editor);
            return TRUE;
        }
    }

    const char *detail = error->message;
    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_EXISTS) && create)
        detail = "A file appeared at that location. Choose another filename or run Save As again.";
    else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG))
        detail = "The file changed on disk. Use Save As to save your edits to a different file.";
    show_error(editor, "Could not save document", detail);
    return FALSE;
}

/* Save the active document and update its file association if necessary. */
static gboolean save_document(Document *doc, gboolean save_as)
{
    return save_document_to(doc, save_as, FALSE);
}

/*
 * Ask whether to save or discard unsaved changes before allowing a tab to
 * close.
 */
static gboolean confirm_close(Document *doc)
{
    if (!document_modified(doc))
        return TRUE;
    select_document(doc);
    g_autofree char *name = doc->file ? g_file_get_parse_name(doc->file) : g_strdup("Untitled");
    GtkWidget *dialog = gtk_message_dialog_new(window(doc->editor), GTK_DIALOG_MODAL |
        GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
        "Save changes to “%s”?", name);
    style_dialog(dialog);
    gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Discard", GTK_RESPONSE_REJECT,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    int answer = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    return answer == GTK_RESPONSE_REJECT ||
        (answer == GTK_RESPONSE_ACCEPT && save_document(doc, FALSE));
}

static void drag_received(GtkWidget *widget, GdkDragContext *context, gint x, gint y,
                          GtkSelectionData *selection, guint info, guint time, gpointer data);

/* Accept the copy action when the drag source offers a URI list. */
static gboolean file_drag_motion(GtkWidget *widget, GdkDragContext *context, gint x, gint y,
                                 guint time, gpointer data)
{
    (void)widget;
    (void)x;
    (void)y;
    (void)data;
    GdkAtom uri = gdk_atom_intern_static_string("text/uri-list");
    if (!g_list_find(gdk_drag_context_list_targets(context), uri))
        return FALSE;
    gdk_drag_status(context, GDK_ACTION_COPY, time);
    return TRUE;
}

/* Request the URI data from an accepted file drop. */
static gboolean file_drag_drop(GtkWidget *widget, GdkDragContext *context, gint x, gint y,
                               guint time, gpointer data)
{
    (void)x;
    (void)y;
    (void)data;
    GdkAtom uri = gdk_atom_intern_static_string("text/uri-list");
    if (!g_list_find(gdk_drag_context_list_targets(context), uri))
        return FALSE;
    gtk_drag_get_data(widget, context, uri, time);
    return TRUE;
}

static Document *new_document(Editor *editor);

/* Remove a tab after its close has been approved. */
static void remove_document(Document *doc)
{
    Editor *editor = doc->editor;
    remember_closed_tab(doc);
    gtk_widget_destroy(doc->page);
    schedule_session_checkpoint(editor);
    if (!gtk_notebook_get_n_pages(editor->notebook))
        new_document(editor);
}

/* Ask about unsaved edits before removing one tab. */
static void close_document(Document *doc)
{
    if (confirm_close(doc))
        remove_document(doc);
}

/* Confirm the selected tabs before removing any of them. */
static void close_tab_group(Editor *editor, const char *command)
{
    int current = gtk_notebook_get_current_page(editor->notebook);
    int count = gtk_notebook_get_n_pages(editor->notebook);
    if (current < 0)
        return;

    g_autoptr(GtkWidget) active = g_object_ref(gtk_notebook_get_nth_page(editor->notebook, current));
    g_autoptr(GPtrArray) pages = g_ptr_array_new_with_free_func(g_object_unref);
    gboolean left = g_str_equal(command, "close-left");
    gboolean right = g_str_equal(command, "close-right");
    gboolean others = g_str_equal(command, "close-others");
    for (int i = 0; i < count; ++i) {
        if ((left && i >= current) || (right && i <= current) || (others && i == current))
            continue;
        g_ptr_array_add(pages, g_object_ref(gtk_notebook_get_nth_page(editor->notebook, i)));
    }

    for (guint i = 0; i < pages->len; ++i) {
        GtkWidget *page = g_ptr_array_index(pages, i);
        int index = gtk_notebook_page_num(editor->notebook, page);
        if (index >= 0 && !confirm_close(document_at(editor, index)))
            return;
        if (!editor->window)
            return;
    }

    /* Close the original active tab last so Reopen Closed Tab can restore it. */
    for (guint i = 0; i < pages->len; ++i) {
        GtkWidget *page = g_ptr_array_index(pages, i);
        int index = gtk_notebook_page_num(editor->notebook, page);
        if (index >= 0 && page != active)
            remove_document(document_at(editor, index));
    }
    int index = gtk_notebook_page_num(editor->notebook, active);
    if (index >= 0) {
        if (!left && !right && !others)
            remove_document(document_at(editor, index));
        else
            gtk_notebook_set_current_page(editor->notebook, index);
    }
}

/* Route the tab's close button to the normal close workflow. */
static void tab_closed(GtkButton *button, gpointer data)
{
    (void)button;
    close_document(data);
}

/* Activate a document from the tab strip with the mouse or keyboard. */
static void tab_activated(GtkFlowBox *strip, GtkFlowBoxChild *tab, gpointer data)
{
    (void)strip;
    (void)data;
    Document *doc = g_object_get_data(G_OBJECT(tab), "document");
    if (doc)
        select_document(doc);
}

static const GtkTargetEntry tab_drag_target[] = {
    {"application/x-tarboedit-tab", GTK_TARGET_SAME_APP, 0}
};

/* Supply a marker for the in-process tab drag. */
static void tab_drag_data(GtkWidget *widget, GdkDragContext *context, GtkSelectionData *selection,
                          guint info, guint time, gpointer data)
{
    (void)widget;
    (void)context;
    (void)info;
    (void)time;
    (void)data;
    const guchar marker = 1;
    gtk_selection_data_set(selection, gtk_selection_data_get_target(selection), 8, &marker, 1);
}

/* Reorder the notebook after a tab is dropped on another tab in this window. */
static void tab_drag_received(GtkWidget *widget, GdkDragContext *context, gint x, gint y,
                              GtkSelectionData *selection, guint info, guint time, gpointer data)
{
    (void)widget;
    (void)x;
    (void)y;
    (void)info;
    Document *target = data;
    GtkWidget *source = gtk_drag_get_source_widget(context);
    GtkWidget *page = source ? g_object_get_data(G_OBJECT(source), "tarbo-tab-page") : NULL;
    GtkNotebook *notebook = target->editor->notebook;
    gboolean accepted = page && gtk_selection_data_get_length(selection) > 0 &&
        gtk_notebook_page_num(notebook, page) >= 0;
    if (accepted)
        gtk_notebook_reorder_child(notebook, page, gtk_notebook_page_num(notebook, target->page));
    gtk_drag_finish(context, accepted, FALSE, time);
}

/* Stop file callbacks before the page releases its child widgets. */
static void document_page_destroyed(GtkWidget *page, gpointer data)
{
    (void)page;
    Document *doc = data;
    if (doc->tab) {
        GtkWidget *events = gtk_bin_get_child(GTK_BIN(doc->tab));
        if (events)
            g_object_set_data(G_OBJECT(events), "tarbo-tab-page", NULL);
        g_object_set_data(G_OBJECT(doc->tab), "document", NULL);
        gtk_widget_destroy(GTK_WIDGET(doc->tab));
        g_clear_object(&doc->tab);
    }
    if (doc->line_ending_update) {
        g_source_remove(doc->line_ending_update);
        doc->line_ending_update = 0;
    }
    if (doc->file_check_timeout) {
        g_source_remove(doc->file_check_timeout);
        doc->file_check_timeout = 0;
    }
    if (doc->file_check)
        g_cancellable_cancel(doc->file_check);
    g_clear_object(&doc->file_check);
    if (doc->monitor) {
        g_signal_handlers_disconnect_by_data(doc->monitor, doc);
        g_clear_object(&doc->monitor);
    }
}

/* Release per-document allocations and cancel any delayed line-ending scan. */
static void document_free(gpointer data)
{
    Document *doc = data;
    document_page_destroyed(NULL, doc);
    g_clear_object(&doc->scheme_css);
    g_clear_object(&doc->file);
    g_free(doc->etag);
    g_free(doc->language);
    g_free(doc);
}

/* Build and register a blank source view and its tab controls. */
static Document *new_document(Editor *editor)
{
    Document *doc = g_new0(Document, 1);
    doc->editor = editor;
    doc->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    doc->file_notice = GTK_INFO_BAR(gtk_info_bar_new_with_buttons(
        "Reload", GTK_RESPONSE_ACCEPT, "Save a Copy…", GTK_RESPONSE_APPLY,
        "Keep Editing", GTK_RESPONSE_CLOSE, NULL));
    gtk_info_bar_set_message_type(doc->file_notice, GTK_MESSAGE_WARNING);
    doc->file_notice_text = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_line_wrap(doc->file_notice_text, TRUE);
    gtk_container_add(GTK_CONTAINER(gtk_info_bar_get_content_area(doc->file_notice)),
                      GTK_WIDGET(doc->file_notice_text));
    gtk_widget_show_all(GTK_WIDGET(doc->file_notice));
    gtk_widget_set_no_show_all(GTK_WIDGET(doc->file_notice), TRUE);
    gtk_widget_hide(GTK_WIDGET(doc->file_notice));
    g_signal_connect(doc->file_notice, "response", G_CALLBACK(reload_file_notice), doc);
    gtk_box_pack_start(GTK_BOX(doc->page), GTK_WIDGET(doc->file_notice), FALSE, FALSE, 0);
    g_object_set_data_full(G_OBJECT(doc->page), "document", doc, document_free);
    g_signal_connect(doc->page, "destroy", G_CALLBACK(document_page_destroyed), doc);
    doc->view = GTK_SOURCE_VIEW(gtk_source_view_new());
    doc->buffer = GTK_SOURCE_BUFFER(gtk_text_view_get_buffer(GTK_TEXT_VIEW(doc->view)));
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(doc->view), TRUE);
    apply_editor_font(doc);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(doc->view), 8);
    gtk_source_view_set_show_line_numbers(doc->view, preference_enabled(editor, "LineNumbers", TRUE));
    gtk_source_view_set_highlight_current_line(doc->view, TRUE);
    gtk_source_view_set_auto_indent(doc->view, TRUE);
    gtk_source_view_set_tab_width(doc->view, 4);
    gtk_source_view_set_indent_on_tab(doc->view, TRUE);
    gtk_source_space_drawer_set_types_for_locations(gtk_source_view_get_space_drawer(doc->view),
        GTK_SOURCE_SPACE_LOCATION_ALL, GTK_SOURCE_SPACE_TYPE_ALL);
    gtk_source_buffer_set_highlight_matching_brackets(doc->buffer, TRUE);
    folding_attach(doc->view);
    GtkWidget *view = GTK_WIDGET(doc->view);
    gtk_style_context_add_class(gtk_widget_get_style_context(view), "tarbo-document");
    gtk_widget_add_events(view, GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(view, "scroll-event", G_CALLBACK(editor_zoom_scrolled), editor);
    g_signal_connect(view, "key-press-event", G_CALLBACK(editor_zoom_view_key), editor);
    gtk_drag_dest_add_uri_targets(view);
    g_signal_connect(view, "drag-motion", G_CALLBACK(file_drag_motion), editor);
    g_signal_connect(view, "drag-drop", G_CALLBACK(file_drag_drop), editor);
    g_signal_connect(view, "drag-data-received", G_CALLBACK(drag_received), editor);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(scroll), "tarbo-document-scroll");
    doc->scheme_css = gtk_css_provider_new();
    GtkWidget *edge_widgets[] = {view, scroll,
        gtk_scrolled_window_get_vscrollbar(GTK_SCROLLED_WINDOW(scroll)),
        gtk_scrolled_window_get_hscrollbar(GTK_SCROLLED_WINDOW(scroll))};
    for (guint i = 0; i < G_N_ELEMENTS(edge_widgets); ++i)
        gtk_style_context_add_provider(gtk_widget_get_style_context(edge_widgets[i]),
            GTK_STYLE_PROVIDER(doc->scheme_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_box_pack_start(GTK_BOX(doc->page), scroll, TRUE, TRUE, 0);

    GtkWidget *tab = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    doc->label = gtk_label_new("Untitled");
    gtk_label_set_ellipsize(GTK_LABEL(doc->label), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(doc->label), 4);
    gtk_label_set_max_width_chars(GTK_LABEL(doc->label), 48);
    GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(close), GTK_RELIEF_NONE);
    gtk_widget_set_focus_on_click(close, FALSE);
    atk_object_set_name(gtk_widget_get_accessible(close), "Close tab");
    gtk_box_pack_start(GTK_BOX(tab), doc->label, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(tab), close, FALSE, FALSE, 0);
    g_signal_connect(close, "clicked", G_CALLBACK(tab_closed), doc);
    g_signal_connect(doc->buffer, "changed", G_CALLBACK(document_text_changed), doc);
    g_signal_connect(doc->buffer, "modified-changed", G_CALLBACK(buffer_updated), doc);
    g_signal_connect(doc->buffer, "notify::cursor-position", G_CALLBACK(cursor_updated), doc);

    GtkWidget *tab_events = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(tab_events), FALSE);
    gtk_container_add(GTK_CONTAINER(tab_events), tab);
    g_signal_connect(tab_events, "button-press-event", G_CALLBACK(tab_context_menu), doc);
    g_object_set_data(G_OBJECT(tab_events), "tarbo-tab-page", doc->page);
    gtk_drag_source_set(tab_events, GDK_BUTTON1_MASK, tab_drag_target,
                        G_N_ELEMENTS(tab_drag_target), GDK_ACTION_MOVE);
    gtk_drag_dest_set(tab_events, GTK_DEST_DEFAULT_ALL, tab_drag_target,
                      G_N_ELEMENTS(tab_drag_target), GDK_ACTION_MOVE);
    g_signal_connect(tab_events, "drag-data-get", G_CALLBACK(tab_drag_data), NULL);
    g_signal_connect(tab_events, "drag-data-received", G_CALLBACK(tab_drag_received), doc);

    doc->tab = GTK_FLOW_BOX_CHILD(g_object_ref_sink(gtk_flow_box_child_new()));
    g_object_set_data(G_OBJECT(doc->tab), "document", doc);
    gtk_container_add(GTK_CONTAINER(doc->tab), tab_events);
    gtk_widget_show_all(doc->page);
    gtk_notebook_append_page(editor->notebook, doc->page, NULL);
    gtk_flow_box_insert(editor->tab_strip, GTK_WIDGET(doc->tab), -1);
    gtk_widget_show_all(GTK_WIDGET(doc->tab));
    apply_scheme(doc);
    select_document(doc);
    refresh_document(doc);
    schedule_session_checkpoint(editor);
    return doc;
}

/*
 * Check whether a blank untitled tab can be reused without discarding undo
 * history.
 */
static gboolean is_pristine_blank(Document *doc)
{
    if (!doc || doc->file)
        return FALSE;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    return !document_modified(doc) && gtk_text_buffer_get_char_count(buffer) == 0 &&
        !gtk_source_buffer_can_redo(doc->buffer) && !gtk_source_buffer_can_undo(doc->buffer);
}

#define DOCUMENT_LIMIT (32u * 1024 * 1024)

/*
 * Read a regular file under the byte budget, decode its text, and return its
 * optional ETag.
 */
static char *read_file_text(GFile *file, gsize limit, TextEncoding requested, TextEncoding *encoding,
                            char **etag, GCancellable *cancel, GError **error)
{
    const char *attributes = G_FILE_ATTRIBUTE_STANDARD_TYPE "," G_FILE_ATTRIBUTE_STANDARD_SIZE;
    g_autoptr(GFileInfo) info = g_file_query_info(file, attributes, G_FILE_QUERY_INFO_NONE, cancel, error);
    if (!info)
        return NULL;
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Only regular files can be opened.");
        return NULL;
    }
    g_autoptr(GFileInputStream) stream = NULL;
    g_autoptr(GFileInfo) opened = NULL;
    g_autoptr(GByteArray) bytes = NULL;
    g_autofree char *text = NULL;
    if (g_file_info_get_size(info) > (goffset)limit)
        goto too_large;

    stream = g_file_read(file, cancel, error);
    if (!stream)
        return NULL;

    opened = g_file_input_stream_query_info(
        stream, G_FILE_ATTRIBUTE_ETAG_VALUE, cancel, error);
    if (!opened)
        return NULL;

    bytes = g_byte_array_new();
    guint8 chunk[16384];
    gssize count;
    /*
     * Metadata can change or underreport the size. Check the actual bytes
     * from the stream before appending each chunk.
     */
    while ((count = g_input_stream_read(G_INPUT_STREAM(stream), chunk, sizeof chunk, cancel, error)) > 0) {
        if ((gsize)count > limit - bytes->len)
            goto too_large;
        g_byte_array_append(bytes, chunk, count);
    }
    if (count < 0)
        return NULL;
    text = textfile_decode(bytes->len ? (const char *)bytes->data : "",
                                            bytes->len, requested, encoding, error);
    if (!text)
        return NULL;
    if (strlen(text) > limit)
        goto too_large;
    if (etag)
        *etag = g_strdup(g_file_info_get_etag(opened));
    return g_steal_pointer(&text);

too_large:
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                        "The file exceeds the document or combined drop size limit (32 MiB).");
    return NULL;
}

typedef struct {
    gsize limit;
    TextEncoding requested;
    TextEncoding encoding;
    char *text;
    char *etag;
} FileRead;

/* Release worker-owned text and ETag data after completion or cancellation. */
static void free_file_read(gpointer data)
{
    FileRead *read = data;
    g_free(read->text);
    g_free(read->etag);
    g_free(read);
}

/* Perform file I/O and decoding outside the GTK main thread. */
static void read_file_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    FileRead *read = data;
    g_autoptr(GError) error = NULL;
    read->text = read_file_text(G_FILE(source), read->limit, read->requested, &read->encoding,
                                &read->etag, cancel, &error);
    if (read->text)
        g_task_return_boolean(task, TRUE);
    else
        g_task_return_error(task, g_steal_pointer(&error));
}

/* Notify the read dialog when the task completes, if the dialog still exists. */
static void file_read_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    (void)result;
    /*
     * Cancellation can close the dialog before the worker finishes. The
     * completion callback only signals a surviving dialog.
     */
    GWeakRef *dialog_ref = data;
    g_autoptr(GtkDialog) dialog = g_weak_ref_get(dialog_ref);
    if (dialog)
        gtk_dialog_response(dialog, GTK_RESPONSE_ACCEPT);
    g_weak_ref_clear(dialog_ref);
    g_free(dialog_ref);
}

/* Run a file read in a worker while a modal dialog offers cancellation. */
static char *read_file_with_cancel(Editor *editor, GFile *file, gsize limit,
                                   TextEncoding requested, TextEncoding *encoding, char **etag, GError **error)
{
    GtkWidget *dialog = gtk_message_dialog_new(window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_INFO, GTK_BUTTONS_CANCEL, "Reading file…");
    style_dialog(dialog);
    g_autoptr(GtkWidget) dialog_ref_owner = g_object_ref_sink(dialog);
    g_autofree char *name = g_file_get_parse_name(file);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", name);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    GWeakRef *dialog_ref = g_new0(GWeakRef, 1);
    g_weak_ref_init(dialog_ref, dialog);
    g_autoptr(GTask) task = g_task_new(file, cancel, file_read_finished, dialog_ref);
    FileRead *read = g_new0(FileRead, 1);
    read->limit = limit;
    read->requested = requested;
    g_task_set_task_data(task, read, free_file_read);
    g_task_run_in_thread(task, read_file_worker);
    /*
     * GTK continues dispatching events while the worker reads. The task owns
     * its buffers until GTK consumes the result or the task is discarded.
     */
    int response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    if (response != GTK_RESPONSE_ACCEPT) {
        g_cancellable_cancel(cancel);
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_CANCELLED, "File read cancelled.");
        return NULL;
    }
    if (!g_task_propagate_boolean(task, error))
        return NULL;
    *encoding = read->encoding;
    if (etag)
        *etag = g_steal_pointer(&read->etag);
    return g_steal_pointer(&read->text);
}

typedef struct {
    GWeakRef page;
    GCancellable *cancel;
} FileCheck;

/* Compare disk metadata with the opened revision without blocking GTK. */
static void file_checked(GObject *source, GAsyncResult *result, gpointer data)
{
    FileCheck *check = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(GFileInfo) info = g_file_query_info_finish(G_FILE(source), result, &error);
    g_autoptr(GtkWidget) page = g_weak_ref_get(&check->page);
    Document *doc = page ? g_object_get_data(G_OBJECT(page), "document") : NULL;
    if (doc && doc->file_check == check->cancel) {
        g_clear_object(&doc->file_check);
        gboolean missing = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
        const char *etag = info ? g_file_info_get_etag(info) : NULL;
        if (missing || (info && g_strcmp0(etag, doc->etag) != 0)) {
            doc->external_change = TRUE;
            gtk_label_set_text(doc->file_notice_text, missing ?
                "This file is no longer at its original path." : "This file changed on disk.");
            gtk_info_bar_set_response_sensitive(doc->file_notice, GTK_RESPONSE_ACCEPT, !missing);
            gtk_widget_show(GTK_WIDGET(doc->file_notice));
        }
    }
    g_object_unref(check->cancel);
    g_weak_ref_clear(&check->page);
    g_free(check);
}

/* Query the current file once a burst of monitor events has settled. */
static gboolean check_document_file(gpointer data)
{
    Document *doc = data;
    doc->file_check_timeout = 0;
    if (doc->file_check)
        g_cancellable_cancel(doc->file_check);
    g_clear_object(&doc->file_check);
    doc->file_check = g_cancellable_new();
    FileCheck *check = g_new0(FileCheck, 1);
    g_weak_ref_init(&check->page, doc->page);
    check->cancel = g_object_ref(doc->file_check);
    g_file_query_info_async(doc->file, G_FILE_ATTRIBUTE_ETAG_VALUE, G_FILE_QUERY_INFO_NONE,
                            G_PRIORITY_DEFAULT, check->cancel, file_checked, check);
    return G_SOURCE_REMOVE;
}

/* Coalesce replacement and write events before checking the file's revision. */
static void document_file_changed(GFileMonitor *monitor, GFile *file, GFile *other,
                                  GFileMonitorEvent event, gpointer data)
{
    (void)monitor;
    (void)file;
    (void)other;
    (void)event;
    Document *doc = data;
    if (doc->file_check_timeout)
        g_source_remove(doc->file_check_timeout);
    doc->file_check_timeout = g_timeout_add(250, check_document_file, doc);
}

/* Follow the path of the saved revision, including after Save As or Reload. */
static void watch_document_file(Document *doc)
{
    if (doc->file_check_timeout) {
        g_source_remove(doc->file_check_timeout);
        doc->file_check_timeout = 0;
    }
    if (doc->file_check)
        g_cancellable_cancel(doc->file_check);
    g_clear_object(&doc->file_check);
    if (doc->monitor) {
        g_signal_handlers_disconnect_by_data(doc->monitor, doc);
        g_clear_object(&doc->monitor);
    }
    doc->external_change = FALSE;
    gtk_widget_hide(GTK_WIDGET(doc->file_notice));
    if (!doc->file)
        return;
    doc->monitor = g_file_monitor_file(doc->file, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    if (doc->monitor)
        g_signal_connect(doc->monitor, "changed", G_CALLBACK(document_file_changed), doc);
    check_document_file(doc);
}

/* Reload the disk revision, preserving the current tab and cursor on success. */
static void reload_document(Document *doc, TextEncoding requested)
{
    Editor *editor = doc->editor;
    if (!doc->file)
        return;
    g_autoptr(GtkWidget) page = g_object_ref(doc->page);
    g_autoptr(GFile) file = g_object_ref(doc->file);
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    if (document_modified(doc)) {
        GtkWidget *dialog = gtk_message_dialog_new(window(editor), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Reload and discard unsaved edits?");
        style_dialog(dialog);
        gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL, "_Reload", GTK_RESPONSE_ACCEPT, NULL);
        gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
        int answer = gtk_dialog_run(GTK_DIALOG(dialog));
        gtk_widget_destroy(dialog);
        if (answer != GTK_RESPONSE_ACCEPT || !editor->window ||
            gtk_notebook_page_num(editor->notebook, page) < 0)
            return;
    }
    g_autoptr(GError) error = NULL;
    g_autofree char *etag = NULL;
    TextEncoding encoding;
    g_autofree char *text = read_file_with_cancel(editor, file, DOCUMENT_LIMIT, requested, &encoding, &etag, &error);
    if (!editor->window || gtk_notebook_page_num(editor->notebook, page) < 0 ||
        (!doc->file || !g_file_equal(file, doc->file)) || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;
    if (!text) {
        show_error(editor, "Could not reload file", error->message);
        return;
    }

    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
    int offset = gtk_text_iter_get_offset(&cursor);
    gtk_source_buffer_begin_not_undoable_action(doc->buffer);
    gtk_text_buffer_set_text(buffer, text, -1);
    gtk_source_buffer_end_not_undoable_action(doc->buffer);
    gtk_text_buffer_get_iter_at_offset(buffer, &cursor, MIN(offset, gtk_text_buffer_get_char_count(buffer)));
    gtk_text_buffer_place_cursor(buffer, &cursor);
    gtk_text_buffer_set_modified(buffer, FALSE);
    g_free(doc->etag);
    doc->etag = g_steal_pointer(&etag);
    doc->encoding = encoding;
    doc->disk_encoding = encoding;
    watch_document_file(doc);
    refresh_document(doc);
    schedule_session_checkpoint(editor);
}

/* Handle the file-change banner without replacing edits unless Reload is confirmed. */
static void reload_file_notice(GtkInfoBar *bar, int response, gpointer data)
{
    Document *doc = data;
    if (response == GTK_RESPONSE_CLOSE) {
        gtk_widget_hide(GTK_WIDGET(bar));
        return;
    }
    if (response == GTK_RESPONSE_APPLY) {
        save_document_to(doc, TRUE, TRUE);
        return;
    }
    if (response != GTK_RESPONSE_ACCEPT || !doc->file)
        return;

    reload_document(doc, doc->disk_encoding);
}

/* Choose an input or output encoding without changing the document. */
static gboolean choose_encoding(Editor *editor, const char *title, const char *detail,
                                TextEncoding initial, TextEncoding *chosen)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons(title, window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Cancel", GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(dialog);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    GtkWidget *label = gtk_label_new(detail);
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_box_pack_start(GTK_BOX(content), label, FALSE, FALSE, 6);
    GtkWidget *picker = gtk_combo_box_text_new();
    for (int i = TEXT_UTF8; i < TEXT_ENCODING_COUNT; ++i)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(picker), textfile_encoding_name(i));
    gtk_combo_box_set_active(GTK_COMBO_BOX(picker), initial);
    gtk_box_pack_start(GTK_BOX(content), picker, FALSE, FALSE, 6);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(dialog);
    int response = gtk_dialog_run(GTK_DIALOG(dialog));
    *chosen = gtk_combo_box_get_active(GTK_COMBO_BOX(picker));
    gtk_widget_destroy(dialog);
    return response == GTK_RESPONSE_ACCEPT && *chosen >= TEXT_UTF8 && *chosen < TEXT_ENCODING_COUNT;
}

/* Reinterpret disk bytes or validate a new output encoding for the next save. */
static void change_document_encoding(Document *doc, gboolean reopen)
{
    Editor *editor = doc->editor;
    if (reopen && !doc->file) {
        show_error(editor, "No file to reopen", "Save the tab before reopening it with an encoding.");
        return;
    }
    g_autoptr(GtkWidget) page = g_object_ref(doc->page);
    TextEncoding chosen;
    if (!choose_encoding(editor, reopen ? "Reopen with Encoding" : "Convert Encoding",
            reopen ? "Read the file again using the selected encoding." :
                     "Write the document in the selected encoding the next time it is saved.",
            reopen ? doc->disk_encoding : doc->encoding, &chosen) ||
        !editor->window || gtk_notebook_page_num(editor->notebook, page) < 0)
        return;
    if (reopen) {
        reload_document(doc, chosen);
        return;
    }
    if (chosen == doc->encoding)
        return;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) encoded = textfile_encode(text, chosen, &error);
    if (!encoded) {
        show_error(editor, "Could not convert encoding", error->message);
        return;
    }
    doc->encoding = chosen;
    refresh_document(doc);
    schedule_session_checkpoint(editor);
}

/* Open the tab's parent location with the desktop file manager. */
static void open_tab_folder(GtkMenuItem *item, GtkWidget *page)
{
    (void)item;
    Document *doc = g_object_get_data(G_OBJECT(page), "document");
    if (!doc || !doc->file || !doc->editor->window)
        return;
    g_autoptr(GFile) parent = g_file_get_parent(doc->file);
    if (!parent)
        return;
    g_autofree char *uri = g_file_get_uri(parent);
    g_autoptr(GError) error = NULL;
    if (!gtk_show_uri_on_window(window(doc->editor), uri, GDK_CURRENT_TIME, &error))
        show_error(doc->editor, "Could not open the containing folder", error->message);
}

/* Show file operations for the tab under the pointer, including inactive tabs. */
static gboolean tab_context_menu(GtkWidget *tab, GdkEventButton *event, gpointer data)
{
    Document *doc = data;
    if (!gdk_event_triggers_context_menu((GdkEvent *)event))
        return FALSE;
    GtkWidget *menu = gtk_menu_new();
    GtkWidget *folder = gtk_menu_item_new_with_label("Open Containing Folder");
    gtk_widget_set_sensitive(folder, doc->file != NULL);
    g_signal_connect_object(folder, "activate", G_CALLBACK(open_tab_folder), doc->page, 0);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), folder);
    gtk_menu_attach_to_widget(GTK_MENU(menu), tab, NULL);
    g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
    return TRUE;
}

#define RECENT_FILE_LIMIT 10

/* Build a bounded, newest-first list of unique recent file URIs. */
static GPtrArray *recent_file_list(GKeyFile *preferences, const char *new_uri)
{
    g_auto(GStrv) saved = g_key_file_get_string_list(preferences, "Files", "Recent", NULL, NULL);
    GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
    if (new_uri)
        g_ptr_array_add(files, g_strdup(new_uri));
    for (guint i = 0; saved && saved[i] && files->len < RECENT_FILE_LIMIT; ++i) {
        if (*saved[i] && !g_ptr_array_find_with_equal_func(files, saved[i], g_str_equal, NULL))
            g_ptr_array_add(files, g_strdup(saved[i]));
    }
    return files;
}

/* Rebuild the Recent submenu from file URIs and displayable names. */
static void refresh_recent_file_menu(GMenu *menu, GPtrArray *files)
{
    g_menu_remove_all(menu);
    for (guint i = 0; i < files->len; ++i) {
        const char *uri = files->pdata[i];
        g_autoptr(GFile) file = g_file_new_for_uri(uri);
        g_autofree char *name = g_file_get_parse_name(file);
        g_auto(GStrv) parts = g_strsplit(name, "_", -1);
        g_autofree char *label = g_strjoinv("__", parts);
        g_autoptr(GMenuItem) item = g_menu_item_new(label, NULL);
        g_menu_item_set_action_and_target(item, "win.open-recent", "s", uri);
        g_menu_append_item(menu, item);
    }
    if (!files->len)
        g_menu_append(menu, "No recent files", NULL);
}

/*
 * Put a successfully opened file at the top of the recent history and save
 * it.
 */
static void remember_recent_file(Editor *editor, GFile *file)
{
    g_autofree char *uri = g_file_get_uri(file);
    g_autoptr(GPtrArray) files = recent_file_list(editor->preferences, uri);
    g_key_file_set_string_list(editor->preferences, "Files", "Recent",
                               (const char *const *)files->pdata, files->len);
    refresh_recent_file_menu(editor->recent_files, files);
    save_preferences(editor);
}

/*
 * Reuse an existing tab or load the file into a clean or newly created
 * document.
 */
static void open_file(Editor *editor, GFile *file, gboolean new_tab, TextEncoding requested)
{
    Document *doc = find_document(editor, file);
    if (doc) {
        select_document(doc);
        remember_recent_file(editor, file);
        return;
    }

    g_autoptr(GError) error = NULL;
    g_autofree char *etag = NULL;
    TextEncoding encoding;
    g_autofree char *text = read_file_with_cancel(editor, file, DOCUMENT_LIMIT, requested, &encoding, &etag, &error);
    if (!editor->window || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;
    if (!text && requested == TEXT_AUTO &&
        (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA) || error->domain == G_CONVERT_ERROR)) {
        TextEncoding chosen;
        g_autofree char *name = g_file_get_parse_name(file);
        g_autofree char *detail = g_strdup_printf("%s could not be decoded automatically. Choose its encoding.", name);
        if (choose_encoding(editor, "Open with Encoding", detail, TEXT_WINDOWS_1252, &chosen) && editor->window)
            open_file(editor, file, new_tab, chosen);
        return;
    }
    if (!text) {
        g_autofree char *name = g_file_get_parse_name(file);
        g_autofree char *title = g_strdup_printf("Could not open %s", name);
        show_error(editor, title, error->message);
        return;
    }

    /*
     * The read dialog runs a nested GTK loop, so the file may have acquired a
     * tab while the worker was reading.
     */
    doc = find_document(editor, file);
    if (doc) {
        select_document(doc);
        remember_recent_file(editor, file);
        return;
    }
    doc = current_document(editor);
    if (new_tab || !is_pristine_blank(doc))
        doc = new_document(editor);

    doc->file = g_object_ref(file);
    doc->etag = g_steal_pointer(&etag);
    doc->encoding = encoding;
    doc->disk_encoding = encoding;
    watch_document_file(doc);
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    gtk_source_buffer_begin_not_undoable_action(doc->buffer);
    gtk_text_buffer_set_text(buffer, text, -1);
    gtk_source_buffer_end_not_undoable_action(doc->buffer);
    gtk_text_buffer_set_modified(buffer, FALSE);
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(buffer, &start);
    gtk_text_buffer_place_cursor(buffer, &start);
    apply_language(doc);
    refresh_document(doc);
    remember_recent_file(editor, file);
}

#define SESSION_TAB_LIMIT 256
#define RECOVERY_TEXT_LIMIT ((gsize)64 * 1024 * 1024)
#define PREVIOUS_SESSION "previous-session.ini"
#define RECOVERY_SESSION "recovery-session.ini"
#define RECOVERY_PREFIX "recovery-session-"

/* Give each process its own checkpoint filename, including single-instance launches. */
static char *instance_recovery_name(void)
{
#ifdef G_OS_WIN32
    guint32 pid = GetCurrentProcessId();
#else
    guint32 pid = (guint32)getpid();
#endif
    return g_strdup_printf(RECOVERY_PREFIX "%u.ini", pid);
}

/* Skip checkpoints still owned by a live process. */
static gboolean recovery_owner_alive(guint32 pid)
{
#ifdef G_OS_WIN32
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process)
        return GetLastError() != ERROR_INVALID_PARAMETER;
    DWORD result = WaitForSingleObject(process, 0);
    CloseHandle(process);
    return result != WAIT_OBJECT_0;
#else
    return pid <= G_MAXINT && (kill((pid_t)pid, 0) == 0 || errno != ESRCH);
#endif
}

/* Choose the newest abandoned checkpoint or the legacy single-window file. */
static char *find_abandoned_recovery(Editor *editor)
{
    g_autoptr(GDir) dir = g_dir_open(editor->config_dir, 0, NULL);
    const char *name;
    char *best = NULL;
    GStatBuf newest = {0};
    while (dir && (name = g_dir_read_name(dir))) {
        if (g_str_has_prefix(name, RECOVERY_PREFIX)) {
            const char *digits = name + strlen(RECOVERY_PREFIX);
            char *end;
            guint64 pid = g_ascii_strtoull(digits, &end, 10);
            if (!g_ascii_isdigit(*digits) || !pid || pid > G_MAXUINT32 ||
                !g_str_equal(end, ".ini") ||
                (!g_str_equal(name, editor->recovery_name) && recovery_owner_alive(pid)))
                continue;
        } else if (!g_str_equal(name, RECOVERY_SESSION)) {
            continue;
        }
        g_autofree char *path = g_build_filename(editor->config_dir, name, NULL);
        GStatBuf metadata;
        if (g_stat(path, &metadata) == 0 && S_ISREG(metadata.st_mode) &&
            (!best || metadata.st_mtime > newest.st_mtime)) {
            g_free(best);
            best = g_strdup(name);
            newest = metadata;
        }
    }
    return best;
}

/* Remove a recovered file only after a replacement checkpoint is published. */
static void remove_recovered_checkpoint(Editor *editor)
{
    if (!editor->recovered_name)
        return;
    if (!g_str_equal(editor->recovered_name, editor->recovery_name)) {
        g_autofree char *path = g_build_filename(editor->config_dir, editor->recovered_name, NULL);
        g_unlink(path);
    }
    g_clear_pointer(&editor->recovered_name, g_free);
}

/* Capture the tab settings and, for crash recovery, an optional dirty snapshot. */
static char *capture_tab(GKeyFile *session, const char *group, Document *doc, gsize *remaining)
{
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
    g_key_file_set_integer(session, group, "Cursor", gtk_text_iter_get_offset(&cursor));
    if (doc->file)
        g_key_file_set_integer(session, group, "DiskEncoding", doc->disk_encoding);
    if (doc->file) {
        g_autofree char *uri = g_file_get_uri(doc->file);
        g_key_file_set_string(session, group, "File", uri);
    }
    if (doc->language)
        g_key_file_set_string(session, group, "Language", doc->language);
    g_key_file_set_boolean(session, group, "Wrap",
        gtk_text_view_get_wrap_mode(GTK_TEXT_VIEW(doc->view)) != GTK_WRAP_NONE);
    g_key_file_set_boolean(session, group, "Whitespace", gtk_source_space_drawer_get_enable_matrix(
        gtk_source_view_get_space_drawer(doc->view)));
    if (!remaining || !document_modified(doc))
        return NULL;
    if ((gsize)gtk_text_buffer_get_char_count(buffer) > MIN(DOCUMENT_LIMIT, *remaining)) {
        g_key_file_set_boolean(session, "Session", "OmittedEdits", TRUE);
        return NULL;
    }

    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    gsize size = strlen(text);
    if (size > DOCUMENT_LIMIT || size > *remaining) {
        g_key_file_set_boolean(session, "Session", "OmittedEdits", TRUE);
        return NULL;
    }
    *remaining -= size;
    if (doc->etag)
        g_key_file_set_string(session, group, "ETag", doc->etag);
    g_key_file_set_integer(session, group, "Encoding", doc->encoding);
    return g_steal_pointer(&text);
}

/* Collect session metadata and snapshot the recovery text on the GTK thread. */
static GKeyFile *snapshot_session(Editor *editor, GPtrArray *edits)
{
    g_autoptr(GKeyFile) session = g_key_file_new();
    gsize remaining = RECOVERY_TEXT_LIMIT;
    int count = 0;
    int active = -1;
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook) && count < SESSION_TAB_LIMIT; ++i) {
        Document *doc = document_at(editor, i);
        if (!doc || (!doc->file && (!edits || is_pristine_blank(doc))))
            continue;
        if (doc == current_document(editor))
            active = count;
        g_autofree char *group = g_strdup_printf("Tab %d", count++);
        char *text = capture_tab(session, group, doc, edits ? &remaining : NULL);
        if (edits)
            g_ptr_array_add(edits, text);
    }
    g_key_file_set_integer(session, "Session", "Count", count);
    g_key_file_set_integer(session, "Session", "Active", active);
    return g_steal_pointer(&session);
}

/* Serialize and atomically write a private session file. */
static gboolean save_session_data(GKeyFile *session, GFile *file, GCancellable *cancel, GError **error)
{
    gsize size;
    g_autofree char *data = g_key_file_to_data(session, &size, NULL);
    return g_file_replace_contents(file, data, size, NULL, FALSE,
        G_FILE_CREATE_PRIVATE | G_FILE_CREATE_REPLACE_DESTINATION, NULL, cancel, error);
}

/* Save the tab metadata for Restore Previous Session on normal exit. */
static gboolean write_session(Editor *editor, const char *name)
{
    g_autoptr(GKeyFile) session = snapshot_session(editor, NULL);
    g_autofree char *path = g_build_filename(editor->config_dir, name, NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GError) error = NULL;
    if (save_session_data(session, file, NULL, &error))
        return TRUE;
    g_warning("Could not save %s: %s", name, error->message);
    return FALSE;
}

typedef struct {
    GKeyFile *session;
    GPtrArray *edits;
    char *stage;
    gboolean staged;
} RecoveryWrite;

/* Release a snapshot and remove any unpublished staging file. */
static void recovery_write_free(gpointer data)
{
    RecoveryWrite *write = data;
    g_key_file_unref(write->session);
    g_ptr_array_unref(write->edits);
    if (write->staged)
        g_unlink(write->stage);
    g_free(write->stage);
    g_free(write);
}

/* Serialize modified text and stage the recovery file off the GTK thread. */
static void recovery_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)source;
    RecoveryWrite *write = data;
    g_autoptr(GError) error = NULL;
    for (guint i = 0; i < write->edits->len; ++i) {
        if (g_task_return_error_if_cancelled(task))
            return;
        const char *text = g_ptr_array_index(write->edits, i);
        if (text) {
            g_autofree char *group = g_strdup_printf("Tab %u", i);
            g_key_file_set_string(write->session, group, "Edits", text);
        }
    }
    int fd = g_mkstemp(write->stage);
    if (fd < 0) {
        g_task_return_new_error(task, G_IO_ERROR, g_io_error_from_errno(errno),
                                "Could not stage recovery data: %s", g_strerror(errno));
        return;
    }
    write->staged = TRUE;
    if (!g_close(fd, &error)) {
        g_task_return_error(task, g_steal_pointer(&error));
        return;
    }
    g_autoptr(GFile) file = g_file_new_for_path(write->stage);
    if (!save_session_data(write->session, file, cancel, &error))
        g_task_return_error(task, g_steal_pointer(&error));
    else
        g_task_return_boolean(task, TRUE);
}

/* Publish only to this instance's checkpoint and only while it is running. */
static void recovery_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    GTask *task = G_TASK(result);
    if (g_cancellable_is_cancelled(g_task_get_cancellable(task)))
        return;

    Editor *editor = data;
    g_clear_object(&editor->session_write);
    g_autoptr(GError) error = NULL;
    if (!g_task_propagate_boolean(task, &error)) {
        g_warning("Could not save recovery checkpoint: %s", error->message);
        return;
    }
    RecoveryWrite *write = g_task_get_task_data(task);
    g_autofree char *path = g_build_filename(editor->config_dir, editor->recovery_name, NULL);
    if (g_rename(write->stage, path) == 0)
        remove_recovered_checkpoint(editor);
    else
        g_warning("Could not publish recovery checkpoint: %s", g_strerror(errno));
}

/* Coalesce edits and keep at most one recovery writer active per process. */
static gboolean checkpoint_session(gpointer data)
{
    Editor *editor = data;
    if (editor->session_write)
        return G_SOURCE_CONTINUE;
    editor->session_checkpoint = 0;
    if (!editor->window || editor->restoring_session)
        return G_SOURCE_REMOVE;
    RecoveryWrite *write = g_new0(RecoveryWrite, 1);
    write->edits = g_ptr_array_new_with_free_func(g_free);
    write->session = snapshot_session(editor, write->edits);
    write->stage = g_build_filename(editor->config_dir, ".recovery-XXXXXX", NULL);
    editor->session_write = g_cancellable_new();
    g_autoptr(GTask) task = g_task_new(NULL, editor->session_write, recovery_finished, editor);
    g_task_set_task_data(task, write, recovery_write_free);
    g_task_run_in_thread(task, recovery_worker);
    return G_SOURCE_REMOVE;
}

/* Schedule one checkpoint for the current burst of edits and changes. */
static void schedule_session_checkpoint(Editor *editor)
{
    if (editor->session_ready && !editor->restoring_session && !editor->session_checkpoint)
        editor->session_checkpoint = g_timeout_add_seconds(3, checkpoint_session, editor);
}

/* Read session metadata and reject files larger than the checkpoint format can produce. */
static GKeyFile *read_session(Editor *editor, const char *name)
{
    g_autofree char *path = g_build_filename(editor->config_dir, name, NULL);
    GStatBuf metadata;
    if (g_stat(path, &metadata) != 0 || !S_ISREG(metadata.st_mode) ||
        metadata.st_size > (goffset)(2 * RECOVERY_TEXT_LIMIT + DOCUMENT_LIMIT))
        return NULL;
    g_autoptr(GKeyFile) session = g_key_file_new();
    if (!g_key_file_load_from_file(session, path, G_KEY_FILE_NONE, NULL))
        return NULL;
    return g_steal_pointer(&session);
}

/* Recreate one closed or saved tab and restore its cursor and display settings. */
static Document *restore_tab(Editor *editor, GKeyFile *session, const char *group, gboolean recovery)
{
    g_autofree char *uri = g_key_file_get_string(session, group, "File", NULL);
    g_autoptr(GFile) file = uri && *uri ? g_file_new_for_uri(uri) : NULL;
    g_autofree char *edits = recovery ? g_key_file_get_string(session, group, "Edits", NULL) : NULL;
    int disk_encoding = g_key_file_get_integer(session, group, "DiskEncoding", NULL);
    if (!g_key_file_has_key(session, group, "DiskEncoding", NULL) ||
        disk_encoding < TEXT_UTF8 || disk_encoding >= TEXT_ENCODING_COUNT)
        disk_encoding = TEXT_AUTO;
    Document *doc = file ? find_document(editor, file) : NULL;
    if (edits && strlen(edits) <= DOCUMENT_LIMIT && g_utf8_validate(edits, -1, NULL)) {
        /* A conflicting live tab keeps its edits. Recover the snapshot as untitled. */
        gboolean conflict = doc != NULL;
        doc = current_document(editor);
        if (!is_pristine_blank(doc))
            doc = new_document(editor);
        if (file && !conflict) {
            doc->file = g_object_ref(file);
            doc->etag = g_key_file_get_string(session, group, "ETag", NULL);
            watch_document_file(doc);
            if (!doc->etag) {
                doc->external_change = TRUE;
                gtk_label_set_text(doc->file_notice_text, "The original file revision could not be verified.");
                gtk_widget_show(GTK_WIDGET(doc->file_notice));
            }
        }
        int encoding = g_key_file_get_integer(session, group, "Encoding", NULL);
        doc->encoding = encoding >= TEXT_UTF8 && encoding < TEXT_ENCODING_COUNT ? encoding : TEXT_UTF8;
        doc->disk_encoding = disk_encoding == TEXT_AUTO ? TEXT_UTF8 : disk_encoding;
        gtk_source_buffer_begin_not_undoable_action(doc->buffer);
        gtk_text_buffer_set_text(GTK_TEXT_BUFFER(doc->buffer), edits, -1);
        gtk_source_buffer_end_not_undoable_action(doc->buffer);
        gtk_text_buffer_set_modified(GTK_TEXT_BUFFER(doc->buffer), TRUE);
    } else if (file && !doc) {
        open_file(editor, file, FALSE, disk_encoding);
        if (!editor->window)
            return NULL;
        doc = find_document(editor, file);
    }
    if (!doc)
        return NULL;

    apply_language(doc);
    g_autofree char *language = g_key_file_get_string(session, group, "Language", NULL);
    if (language && language_picker_name(editor->languages, language)) {
        g_free(doc->language);
        doc->language = g_steal_pointer(&language);
        apply_language(doc);
    }
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(doc->view),
        g_key_file_get_boolean(session, group, "Wrap", NULL) ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
    gtk_source_space_drawer_set_enable_matrix(gtk_source_view_get_space_drawer(doc->view),
        g_key_file_get_boolean(session, group, "Whitespace", NULL));
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    GtkTextIter cursor;
    int offset = CLAMP(g_key_file_get_integer(session, group, "Cursor", NULL),
                       0, gtk_text_buffer_get_char_count(buffer));
    gtk_text_buffer_get_iter_at_offset(buffer, &cursor, offset);
    gtk_text_buffer_place_cursor(buffer, &cursor);
    select_document(doc);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(doc->view),
        gtk_text_buffer_get_insert(buffer), 0.1, FALSE, 0, 0);
    refresh_document(doc);
    return doc;
}

/* Restore all recorded tabs and return keyboard focus to the saved active tab. */
static void restore_session(Editor *editor, GKeyFile *session, gboolean recovery)
{
    editor->restoring_session = TRUE;
    int count = CLAMP(g_key_file_get_integer(session, "Session", "Count", NULL), 0, SESSION_TAB_LIMIT);
    int active = g_key_file_get_integer(session, "Session", "Active", NULL);
    g_autoptr(GtkWidget) selected = NULL;
    for (int i = 0; editor->window && i < count; ++i) {
        g_autofree char *group = g_strdup_printf("Tab %d", i);
        Document *doc = restore_tab(editor, session, group, recovery);
        if (doc && i == active)
            selected = g_object_ref(doc->page);
    }
    if (editor->window && selected && gtk_notebook_page_num(editor->notebook, selected) >= 0)
        select_document(g_object_get_data(G_OBJECT(selected), "document"));
    editor->restoring_session = FALSE;
    schedule_session_checkpoint(editor);
}

/* Present a crash checkpoint before any new edits can replace it. */
static void offer_crash_recovery(Editor *editor)
{
    g_autofree char *name = find_abandoned_recovery(editor);
    g_autoptr(GKeyFile) session = name ? read_session(editor, name) : NULL;
    if (session && g_key_file_get_integer(session, "Session", "Count", NULL) > 0) {
        GtkWidget *dialog = gtk_message_dialog_new(window(editor), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "Restore the previous working session?");
        style_dialog(dialog);
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s",
            g_key_file_get_boolean(session, "Session", "OmittedEdits", NULL) ?
              "The last checkpoint exceeded the recovery budget. Some unsaved text could not be kept." :
              "TarboEdit found a recovery checkpoint from its previous run.");
        gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Discard", GTK_RESPONSE_REJECT,
                               "_Restore", GTK_RESPONSE_ACCEPT, NULL);
        gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
        int response = gtk_dialog_run(GTK_DIALOG(dialog));
        gtk_widget_destroy(dialog);
        if (!editor->window)
            return;
        if (response == GTK_RESPONSE_ACCEPT) {
            editor->recovered_name = g_strdup(name);
            restore_session(editor, session, TRUE);
        } else if (response == GTK_RESPONSE_REJECT) {
            g_autofree char *path = g_build_filename(editor->config_dir, name, NULL);
            g_unlink(path);
        } else {
            /* A closed prompt leaves the checkpoint available for the next launch. */
            return;
        }
    }
    editor->session_ready = TRUE;
    if (editor->window)
        schedule_session_checkpoint(editor);
}

/* Remember saved tabs in a bounded stack for the current run. */
static void remember_closed_tab(Document *doc)
{
    if (!doc->file)
        return;
    GKeyFile *tab = g_key_file_new();
    capture_tab(tab, "Tab", doc, NULL);
    g_queue_push_head(&doc->editor->closed_tabs, tab);
    if (doc->editor->closed_tabs.length > 16)
        g_key_file_unref(g_queue_pop_tail(&doc->editor->closed_tabs));
}

/* Restore the most recently closed saved tab, keeping the record if opening fails. */
static void reopen_closed_tab(Editor *editor)
{
    g_autoptr(GKeyFile) tab = g_queue_pop_head(&editor->closed_tabs);
    if (!tab) {
        show_error(editor, "No closed tab to reopen", "Only tabs backed by a file can be reopened.");
        return;
    }
    if (!restore_tab(editor, tab, "Tab", FALSE))
        g_queue_push_head(&editor->closed_tabs, g_steal_pointer(&tab));
}

/* Open the file URI carried by the selected Recent menu entry. */
static void open_recent_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    g_autoptr(GFile) file = g_file_new_for_uri(g_variant_get_string(parameter, NULL));
    open_file(data, file, FALSE, TEXT_AUTO);
}

/* Let the user select one or more files and open each selected item. */
static void choose_files(Editor *editor)
{
    GtkWidget *dialog = gtk_file_chooser_dialog_new("Open documents", window(editor),
        GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(dialog);
    GtkFileChooser *chooser = GTK_FILE_CHOOSER(dialog);
    gtk_file_chooser_set_select_multiple(chooser, TRUE);
    GSList *files = NULL;
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT)
        files = gtk_file_chooser_get_files(chooser);
    gtk_widget_destroy(dialog);
    for (GSList *item = files; item; item = item->next)
        open_file(editor, item->data, FALSE, TEXT_AUTO);
    g_slist_free_full(files, g_object_unref);
}

typedef enum {
    DROP_REPLACE = 1,
    DROP_AT_CURSOR,
    DROP_AT_TOP,
    DROP_AT_BOTTOM
} DropAction;

enum { DROP_OPEN_NEW_TAB = 5 };

/* Return the button's encoded drop action to the modal dialog. */
static void respond_to_drop(GtkButton *button, gpointer response)
{
    GtkWidget *dialog = gtk_widget_get_toplevel(GTK_WIDGET(button));
    gtk_dialog_response(GTK_DIALOG(dialog), GPOINTER_TO_INT(response));
}

/* Ask how dropped files should be applied to a non-pristine document. */
static int ask_drop_action(Editor *editor, Document *doc, guint file_count)
{
    static const struct {
        int action;
        const char *label;
    } options[] = {
        {DROP_OPEN_NEW_TAB, "Open in new tab"},
        {DROP_REPLACE, "Replace contents completely"},
        {DROP_AT_CURSOR, "Insert at text cursor"},
        {DROP_AT_TOP, "Insert at the top of existing document"},
        {DROP_AT_BOTTOM, "Insert at the bottom of existing document"},
    };

    GtkWidget *dialog = gtk_dialog_new_with_buttons("Dropped Files", window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Cancel", GTK_RESPONSE_CANCEL, NULL);
    style_dialog(dialog);
    gtk_style_context_add_class(gtk_widget_get_style_context(dialog), "tarbo-drop-dialog");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 16);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), box, TRUE, TRUE, 0);
    g_autofree char *title = g_strdup_printf(file_count == 1 ?
        "What should " TARBOEDIT_NAME " do with the file dropped on “%s”?" :
        "What should " TARBOEDIT_NAME " do with the files dropped on “%s”?",
        gtk_label_get_text(GTK_LABEL(doc->label)));
    GtkWidget *notice = gtk_label_new(title);
    gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE);
    gtk_widget_set_halign(notice, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), notice, FALSE, FALSE, 0);
    for (guint i = 0; i < G_N_ELEMENTS(options); ++i) {
        GtkWidget *choice = gtk_button_new_with_label(options[i].label);
        g_signal_connect(choice, "clicked", G_CALLBACK(respond_to_drop), GINT_TO_POINTER(options[i].action));
        gtk_box_pack_start(GTK_BOX(box), choice, FALSE, FALSE, 0);
    }
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
    gtk_widget_show_all(dialog);
    int action = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    return action;
}

/* Decode the dropped files in order under a shared size budget. */
static GString *read_dropped_text(Editor *editor, GStrv uris)
{
    g_autoptr(GString) combined = g_string_new(NULL);
    for (guint i = 0; uris[i]; ++i) {
        g_autoptr(GFile) file = g_file_new_for_uri(uris[i]);
        g_autoptr(GError) error = NULL;
        TextEncoding encoding;
        g_autofree char *text = read_file_with_cancel(editor, file, DOCUMENT_LIMIT - combined->len, TEXT_AUTO, &encoding, NULL, &error);
        if (!editor->window || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            return NULL;
        if (!text) {
            g_autofree char *name = g_file_get_parse_name(file);
            g_autofree char *title = g_strdup_printf("Could not read %s", name);
            show_error(editor, title, error->message);
            return NULL;
        }

        g_string_append(combined, text);
    }
    return g_steal_pointer(&combined);
}

/* Apply the requested insertion or replacement as a single undoable edit. */
static void apply_dropped_text(GtkTextBuffer *buffer, DropAction action, const GString *text)
{
    GtkTextIter position;
    gtk_text_buffer_begin_user_action(buffer);
    switch (action) {
    case DROP_REPLACE: {
        GtkTextIter end;
        gtk_text_buffer_get_bounds(buffer, &position, &end);
        gtk_text_buffer_delete(buffer, &position, &end);
        break;
    }
    case DROP_AT_CURSOR:
        gtk_text_buffer_get_iter_at_mark(buffer, &position, gtk_text_buffer_get_insert(buffer));
        break;
    case DROP_AT_TOP:
        gtk_text_buffer_get_start_iter(buffer, &position);
        break;
    case DROP_AT_BOTTOM:
        gtk_text_buffer_get_end_iter(buffer, &position);
        break;
    }
    if (text->len)
        gtk_text_buffer_insert(buffer, &position, text->str, text->len);
    if (action == DROP_AT_CURSOR || action == DROP_REPLACE)
        gtk_text_buffer_place_cursor(buffer, &position);
    gtk_text_buffer_end_user_action(buffer);
}

/* Open the supplied URIs as documents, optionally forcing new tabs. */
static void open_dropped_files(Editor *editor, GStrv uris, gboolean new_tab)
{
    for (guint i = 0; editor->window && uris[i]; ++i) {
        g_autoptr(GFile) file = g_file_new_for_uri(uris[i]);
        open_file(editor, file, new_tab, TEXT_AUTO);
    }
}

/*
 * Handle URI drops and route them to document opening or the chosen editing
 * action.
 */
static void drag_received(GtkWidget *widget, GdkDragContext *context, gint x, gint y,
                          GtkSelectionData *selection, guint info, guint time, gpointer data)
{
    (void)x;
    (void)y;
    (void)info;
    if (gtk_selection_data_get_target(selection) != gdk_atom_intern_static_string("text/uri-list"))
        return;
    g_signal_stop_emission_by_name(widget, "drag-data-received");
    g_auto(GStrv) uris = gtk_selection_data_get_uris(selection);
    gtk_drag_finish(context, uris && uris[0], FALSE, time);
    if (!uris || !uris[0])
        return;

    Editor *editor = data;
    Document *doc = current_document(editor);
    if (!doc || is_pristine_blank(doc)) {
        open_dropped_files(editor, uris, FALSE);
        return;
    }

    /*
     * Keep the original page alive across the modal dialogs, then check that
     * it still belongs to the notebook before editing it.
     */
    g_autoptr(GtkWidget) page = g_object_ref(doc->page);
    int action = ask_drop_action(editor, doc, g_strv_length(uris));
    if (!editor->window || gtk_notebook_page_num(editor->notebook, page) < 0)
        return;
    if (action == DROP_OPEN_NEW_TAB) {
        open_dropped_files(editor, uris, TRUE);
        return;
    }
    if (action < DROP_REPLACE || action > DROP_AT_BOTTOM)
        return;

    g_autoptr(GString) text = read_dropped_text(editor, uris);
    if (!text || !editor->window || gtk_notebook_page_num(editor->notebook, page) < 0)
        return;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    if (action != DROP_REPLACE && g_utf8_strlen(text->str, text->len) >
        G_MAXINT - gtk_text_buffer_get_char_count(buffer)) {
        show_error(editor, "Could not insert dropped files", "The result is too large for one document.");
        return;
    }
    apply_dropped_text(buffer, action, text);
}

/* Keep wrapped tabs in notebook order after a drag or a tab close. */
static gint compare_tabs(GtkFlowBoxChild *left, GtkFlowBoxChild *right, gpointer data)
{
    GtkNotebook *notebook = data;
    Document *a = g_object_get_data(G_OBJECT(left), "document");
    Document *b = g_object_get_data(G_OBJECT(right), "document");
    if (!a || !b)
        return (a != NULL) - (b != NULL);
    return gtk_notebook_page_num(notebook, a->page) - gtk_notebook_page_num(notebook, b->page);
}

/* Distribute the tabs across the fewest rows their minimum width allows. */
static guint tabs_per_row(guint count, int width, int minimum, int spacing)
{
    return MIN(count, (guint)MAX(1, (width + spacing) / (minimum + spacing)));
}

/* Size the wrapped tab strip without letting it consume the editor viewport. */
static gboolean layout_tabs(gpointer data)
{
    Editor *editor = data;
    editor->tab_layout_idle = 0;
    if (!editor->window || gtk_widget_in_destruction(editor->window))
        return G_SOURCE_REMOVE;
    int count = gtk_notebook_get_n_pages(editor->notebook);
    int width = gtk_widget_get_allocated_width(GTK_WIDGET(editor->tab_scroll));
    int height = gtk_widget_get_allocated_height(editor->window);
    if (!count || width <= 1 || height <= 1)
        return G_SOURCE_REMOVE;

    int minimum = 1, row_height = 1;
    for (int i = 0; i < count; ++i) {
        Document *doc = document_at(editor, i);
        if (!doc || !doc->tab)
            continue;
        int tab_width, tab_height;
        gtk_widget_get_preferred_width(GTK_WIDGET(doc->tab), &tab_width, NULL);
        gtk_widget_get_preferred_height(GTK_WIDGET(doc->tab), &tab_height, NULL);
        minimum = MAX(minimum, tab_width);
        row_height = MAX(row_height, tab_height);
    }
    int column_gap = gtk_flow_box_get_column_spacing(editor->tab_strip);
    int row_gap = gtk_flow_box_get_row_spacing(editor->tab_strip);
    guint columns = tabs_per_row(count, width, minimum, column_gap);
    guint previous_columns = gtk_flow_box_get_min_children_per_line(editor->tab_strip);
    if (columns > previous_columns)
        gtk_flow_box_set_max_children_per_line(editor->tab_strip, columns);
    if (columns != previous_columns)
        gtk_flow_box_set_min_children_per_line(editor->tab_strip, columns);
    if (columns < previous_columns)
        gtk_flow_box_set_max_children_per_line(editor->tab_strip, columns);

    guint rows = ((guint)count - 1) / columns + 1;
    /* Leave at least two thirds of the window for editing when tabs overflow. */
    guint fit = MAX(1, (height / 3 + row_gap) / (row_height + row_gap));
    /* A vertical scrollbar's theme minimum can make a single tab row taller. */
    GtkPolicyType vertical = rows > fit ? GTK_POLICY_AUTOMATIC : GTK_POLICY_EXTERNAL;
    GtkPolicyType current_vertical;
    gtk_scrolled_window_get_policy(editor->tab_scroll, NULL, &current_vertical);
    if (vertical != current_vertical)
        gtk_scrolled_window_set_policy(editor->tab_scroll, GTK_POLICY_EXTERNAL, vertical);
    int shown_height = MIN(rows, fit) * (row_height + row_gap) - row_gap;
    if (gtk_scrolled_window_get_min_content_height(editor->tab_scroll) != shown_height) {
        gtk_scrolled_window_set_min_content_height(editor->tab_scroll, -1);
        gtk_scrolled_window_set_max_content_height(editor->tab_scroll, shown_height);
        gtk_scrolled_window_set_min_content_height(editor->tab_scroll, shown_height);
    }

    GdkWindow *surface = gtk_widget_get_window(editor->window);
    gboolean fullscreen = surface && (gdk_window_get_state(surface) & GDK_WINDOW_STATE_FULLSCREEN);
    if (rows > fit && !fullscreen && !editor->tab_fullscreen_requested) {
        editor->tab_fullscreen_requested = TRUE;
        gtk_window_fullscreen(window(editor));
    } else if (rows <= fit && !fullscreen) {
        editor->tab_fullscreen_requested = FALSE;
    }

    Document *active = current_document(editor);
    int y;
    if (active && active->tab && gtk_widget_translate_coordinates(GTK_WIDGET(active->tab),
            GTK_WIDGET(editor->tab_strip), 0, 0, NULL, &y)) {
        GtkAdjustment *scroll = gtk_scrolled_window_get_vadjustment(editor->tab_scroll);
        gtk_adjustment_clamp_page(scroll, y, y + gtk_widget_get_allocated_height(GTK_WIDGET(active->tab)));
    }
    return G_SOURCE_REMOVE;
}

/* Coalesce size and tab updates until GTK has finished allocating widgets. */
static void schedule_tab_layout(Editor *editor)
{
    if (editor->tab_scroll && editor->window && !gtk_widget_in_destruction(editor->window) &&
        !editor->tab_layout_idle)
        editor->tab_layout_idle = g_idle_add(layout_tabs, editor);
}

/* Recalculate the rows on resize, maximization, and fullscreen changes. */
static void tab_area_resized(GtkWidget *widget, GtkAllocation *allocation, gpointer data)
{
    (void)widget;
    (void)allocation;
    schedule_tab_layout(data);
}

/* Update the close commands after the tab count or active position changes. */
static void update_tab_actions(GtkNotebook *notebook, GtkWidget *page, guint index, gpointer data)
{
    (void)page;
    (void)index;
    Editor *editor = data;
    if (!editor->window || gtk_widget_in_destruction(editor->window))
        return;

    schedule_tab_layout(editor);
    int current = gtk_notebook_get_current_page(notebook);
    int count = gtk_notebook_get_n_pages(notebook);
    const struct {
        const char *name;
        gboolean enabled;
    } states[] = {
        {"close", current >= 0},
        {"close-left", current > 0},
        {"close-right", current >= 0 && current < count - 1},
        {"close-others", current >= 0 && count > 1},
        {"close-all", count > 0},
    };
    for (guint i = 0; i < G_N_ELEMENTS(states); ++i) {
        GAction *action = g_action_map_lookup_action(G_ACTION_MAP(editor->window), states[i].name);
        g_simple_action_set_enabled(G_SIMPLE_ACTION(action), states[i].enabled);
    }
}

/* Refresh document-dependent controls when the active notebook page changes. */
static void page_switched(GtkNotebook *notebook, GtkWidget *page, guint index, gpointer data)
{
    (void)notebook;
    (void)index;
    Editor *editor = data;
    if (!editor->window || gtk_widget_in_destruction(editor->window))
        return;
    Document *doc = current_document(editor);
    if (doc && doc->tab && gtk_widget_get_parent(GTK_WIDGET(doc->tab)))
        gtk_flow_box_select_child(editor->tab_strip, doc->tab);
    doc = g_object_get_data(G_OBJECT(page), "document");
    if (doc)
        refresh_document(doc);
    schedule_session_checkpoint(editor);
}

/* Synchronize the strip order after the notebook moves a page. */
static void page_reordered(GtkNotebook *notebook, GtkWidget *page, guint index, gpointer data)
{
    Editor *editor = data;
    if (editor->window && !gtk_widget_in_destruction(editor->window))
        gtk_flow_box_invalidate_sort(editor->tab_strip);
    page_switched(notebook, page, index, editor);
}

/* Bind an accelerator string to a detailed GTK action name. */
static void register_shortcut(Editor *editor, const char *action, const char *shortcut)
{
    const char *accels[] = {shortcut, NULL};
    gtk_application_set_accels_for_action(editor->application, action, accels);
}

/*
 * Rebuild the language picker and assign accelerators to its recent
 * selections.
 */
static void update_language_menu(Editor *editor)
{
    g_autoptr(GMenu) menu = language_picker_menu(editor->languages, editor->preferences);
    g_autoptr(GMenuModel) recent = g_menu_model_get_n_items(G_MENU_MODEL(menu)) == 3 ?
        g_menu_model_get_item_link(G_MENU_MODEL(menu), 1, G_MENU_LINK_SECTION) : NULL;
    for (int i = 0; i < 5; ++i) {
        g_autofree char *shortcut = g_strdup_printf("<Primary>F%d", i + 1);
        g_auto(GStrv) previous = gtk_application_get_actions_for_accel(editor->application, shortcut);
        for (guint j = 0; previous && previous[j]; ++j) {
            if (g_str_has_prefix(previous[j], "win.set-language"))
                register_shortcut(editor, previous[j], NULL);
        }
        if (recent && i < g_menu_model_get_n_items(recent)) {
            g_autoptr(GVariant) target = g_menu_model_get_item_attribute_value(
                recent, i, G_MENU_ATTRIBUTE_TARGET, G_VARIANT_TYPE_STRING);
            g_autofree char *action = g_action_print_detailed_name("win.set-language", target);
            register_shortcut(editor, action, shortcut);
        }
    }
    gtk_menu_button_set_menu_model(editor->language_picker, G_MENU_MODEL(menu));
}

/* Apply a per-document language choice and update recent-language history. */
static void select_language(Document *doc, const char *id)
{
    Editor *editor = doc->editor;
    if (!language_picker_name(editor->languages, id))
        return;

    g_free(doc->language);
    doc->language = *id ? g_strdup(id) : NULL;
    apply_language(doc);
    refresh_document(doc);
    schedule_session_checkpoint(editor);
    if (language_picker_remember(editor->languages, editor->preferences, id)) {
        update_language_menu(editor);
        save_preferences(editor);
    }
}

/* Apply the language ID supplied by the picker or its accelerator. */
static void set_language_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    Editor *editor = data;
    Document *doc = current_document(editor);
    if (doc)
        select_language(doc, g_variant_get_string(parameter, NULL));
}

/*
 * Open the full chooser and apply its result if the original tab still
 * exists.
 */
static void choose_language_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    Editor *editor = data;
    Document *doc = current_document(editor);
    if (!doc)
        return;
    g_autoptr(GtkWidget) page = g_object_ref(doc->page);
    g_autofree char *id = language_picker_choose(window(editor), editor->languages, doc->language);
    if (id && gtk_notebook_page_num(editor->notebook, page) >= 0)
        select_language(doc, id);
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
    g_key_file_set_string(editor->preferences, "Appearance", "Scheme", id);
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i)
        apply_scheme(document_at(editor, i));
    save_preferences(editor);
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
        read_editor_colours(editor->preferences, dark, colours);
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

/*
 * Regenerate custom profiles, rebuild the language manager, and refresh open
 * tabs.
 */
static void reload_profiles(Editor *editor)
{
    if (editor->generated_profiles) {
        profile_generate_all(editor->config_dir, editor->generated_profiles);
        write_bundled_schemes(editor->generated_profiles);
        g_autoptr(GError) error = NULL;
        if (!write_appearance_schemes(editor, &error))
            g_warning("Could not prepare editor colours: %s", error->message);
    }
    g_clear_object(&editor->languages);
    editor->languages = gtk_source_language_manager_new();
    const char *const *default_paths = gtk_source_language_manager_get_search_path(editor->languages);
    g_autoptr(GPtrArray) paths = g_ptr_array_new();
    if (editor->generated_profiles)
        g_ptr_array_add(paths, editor->generated_profiles);
    g_ptr_array_add(paths, editor->language_dir);
    for (guint i = 0; default_paths[i]; ++i)
        g_ptr_array_add(paths, (gpointer)default_paths[i]);
    g_ptr_array_add(paths, NULL);
    gtk_source_language_manager_set_search_path(editor->languages, (char **)paths->pdata);
    gtk_source_style_scheme_manager_force_rescan(editor->schemes);

    update_language_menu(editor);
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
    g_autofree char *scheme = g_key_file_get_string(editor->preferences, "Appearance", "Scheme", NULL);
    if (!scheme || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(editor->scheme_picker), scheme))
        gtk_combo_box_set_active(GTK_COMBO_BOX(editor->scheme_picker), 0);
    editor->updating_scheme = FALSE;

    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
        Document *doc = document_at(editor, i);
        apply_language(doc);
        refresh_document(doc);
    }
}

/* Build and install theme CSS for the window, dialogs, and editor font. */
static void apply_chrome(Editor *editor, gboolean dark)
{
    const char *surface = dark ? "#23272e" : "#f5f6f8";
    const char *panel = dark ? "#2c313a" : "#e7eaf0";
    const char *control = dark ? "#363c46" : "#ffffff";
    const char *hover = dark ? "#454d5a" : "#d8e2f2";
    const char *stroke = dark ? "#505967" : "#aeb8c7";
    g_autofree char *frame_value = g_key_file_get_string(editor->preferences, "Appearance",
        dark ? "EditorOutlineDark" : "EditorOutlineLight", NULL);
    /* Accept only a six-digit RGB value before inserting it into GTK CSS. */
    g_autofree char *editor_frame = frame_value && strlen(frame_value) == 6 &&
        strspn(frame_value, "0123456789abcdefABCDEF") == 6
        ? g_strconcat("#", frame_value, NULL)
        : g_strdup(dark ? "#41464d" : "#aeb8c7");
    const char *text = dark ? "#f1f3f6" : "#202733";
    GdkRGBA background, foreground;
    g_autofree char *background_value = g_key_file_get_string(
        editor->preferences, "Appearance", "HeaderBackground", NULL);
    g_autofree char *foreground_value = g_key_file_get_string(
        editor->preferences, "Appearance", "HeaderForeground", NULL);
    gboolean custom_header = preference_enabled(editor, "CustomHeader", FALSE);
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
        "headerbar.tarbo-header { min-height: 26px; padding: 0 6px; }"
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
        "notebook.tarbo-tabs > stack {"
        "  border: 1px solid @tarbo_editor_frame; box-shadow: none;"
        "}"
        "scrolledwindow.tarbo-document-scroll, textview.tarbo-document {"
        "  outline-color: @tarbo_editor_frame;"
        "}"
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
        "flowbox.tarbo-tab-strip > flowboxchild button:hover { background-color: @tarbo_control; }",
        surface, panel, control, hover, stroke, editor_frame, text, header_bg, header_fg);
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
    g_autofree char *all_css = g_strconcat(css, profile_css, command_palette, command_css, chooser_css, NULL);
    g_autoptr(GError) error = NULL;
    if (!gtk_css_provider_load_from_data(editor->css, all_css, -1, &error))
        g_warning("Could not load TarboEdit window colours: %s", error->message);
}

/*
 * Apply saved theme, window controls, and visibility settings to the live
 * window.
 */
static void apply_appearance(Editor *editor)
{
    gboolean dark = preference_enabled(editor, "Dark", TRUE);
    g_object_set(gtk_settings_get_for_screen(gtk_widget_get_screen(editor->window)),
                 "gtk-application-prefer-dark-theme", dark, NULL);
    g_autofree char *layout = g_key_file_get_string(editor->preferences, "Appearance", "Buttons", NULL);
    gtk_header_bar_set_decoration_layout(editor->header, layout);
    apply_chrome(editor, dark);

    gboolean show_toolbar = preference_enabled(editor, "Toolbar", TRUE);
    const char *title = show_toolbar ? TARBOEDIT_WINDOW_TITLE :
        TARBOEDIT_WINDOW_TITLE " (Ctrl+Shift+F11 to show menu)";
    gtk_header_bar_set_title(editor->header, title);
    gtk_window_set_title(window(editor), title);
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
    {"custom-header", "Use Custom Header Colours", "CustomHeader", FALSE},
    {"show-toolbar", "Show Toolbar", "Toolbar", TRUE},
    {"show-status", "Show Status Bar", "Status", TRUE},
    {"show-line-numbers", "Show Line Numbers", "LineNumbers", TRUE},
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
            schedule_session_checkpoint(editor);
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
            schedule_session_checkpoint(editor);
        }
        return;
    }
    if (g_str_equal(name, "appearance-mode")) {
        g_key_file_set_boolean(editor->preferences, "Appearance", "Dark",
                               g_str_equal(g_variant_get_string(value, NULL), "dark"));
    } else if (g_str_equal(name, "editor-font")) {
        gboolean use_mode7 = g_str_equal(g_variant_get_string(value, NULL), "mode7");
        if (use_mode7 && !load_mode7(editor)) {
            show_error(editor, "Could not load the bundled Mode 7 font", "The editor font was not changed.");
            return;
        }
        g_key_file_set_boolean(editor->preferences, "Appearance", "Mode7Font", use_mode7);
    } else if (g_str_equal(name, "window-buttons")) {
        const char *layout = g_variant_get_string(value, NULL);
        if (*layout)
            g_key_file_set_string(editor->preferences, "Appearance", "Buttons", layout);
        else
            g_key_file_remove_key(editor->preferences, "Appearance", "Buttons", NULL);
    } else {
        for (guint i = 0; i < G_N_ELEMENTS(view_toggles); ++i) {
            if (g_str_equal(name, view_toggles[i].name))
                g_key_file_set_boolean(editor->preferences, "Appearance", view_toggles[i].key,
                                       g_variant_get_boolean(value));
        }
        if (g_str_equal(name, "custom-header")) {
            GAction *colour = g_action_map_lookup_action(G_ACTION_MAP(editor->window), "header-colour");
            g_simple_action_set_enabled(G_SIMPLE_ACTION(colour), g_variant_get_boolean(value));
        }
    }
    g_simple_action_set_state(action, value);
    apply_appearance(editor);
    save_preferences(editor);
}

/* Open the selected header colour picker and persist an accepted colour. */
static void choose_header_colour(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    Editor *editor = data;
    const char *key = g_variant_get_string(parameter, NULL);
    gboolean background = g_str_equal(key, "HeaderBackground");
    const char *title = background ? "Header Background" : "Header Text and Icons";
    GtkWidget *dialog = gtk_color_chooser_dialog_new(title, window(editor));
    style_dialog(dialog);
    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(dialog), TRUE);

    g_autofree char *saved = g_key_file_get_string(editor->preferences, "Appearance", key, NULL);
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
        g_key_file_set_string(editor->preferences, "Appearance", key, text);
        apply_appearance(editor);
        save_preferences(editor);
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
    read_editor_colours(editor->preferences, page->dark, colours);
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
                g_key_file_set_string(editor->preferences, "Appearance", editor_colour_keys[mode][i], value);
            }
        }
    }
    gtk_widget_destroy(dialog);
    if (!accepted || !editor->window)
        return;

    save_preferences(editor);
    g_autoptr(GError) error = NULL;
    if (!write_appearance_schemes(editor, &error)) {
        show_error(editor, "Could not apply editor colours", error->message);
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
static GMenu *build_view_menu(Editor *editor)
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

    g_autofree char *layout = g_key_file_get_string(editor->preferences, "Appearance", "Buttons", NULL);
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
        g_menu_append(i == 0 ? header : visibility, view_toggles[i].label, action);
    }
    g_autoptr(GSimpleAction) colour = g_simple_action_new("header-colour", G_VARIANT_TYPE_STRING);
    g_signal_connect(colour, "activate", G_CALLBACK(choose_header_colour), editor);
    g_simple_action_set_enabled(colour, preference_enabled(editor, "CustomHeader", FALSE));
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(colour));
    add_view_choice(header, "Header Background…", "win.header-colour", "HeaderBackground");
    add_view_choice(header, "Header Text and Icons…", "win.header-colour", "HeaderForeground");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(header));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(visibility));
    return menu;
}

/*
 * Prompt for unsaved documents and veto closing if the user cancels or saving
 * fails.
 */
static gboolean window_closing(GtkWidget *widget, GdkEvent *event, gpointer data)
{
    (void)widget;
    (void)event;
    Editor *editor = data;
    GtkWidget *active_page = gtk_notebook_get_nth_page(editor->notebook,
        gtk_notebook_get_current_page(editor->notebook));
    g_autoptr(GtkWidget) active = active_page ? g_object_ref(active_page) : NULL;
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
        if (!confirm_close(document_at(editor, i)))
            return TRUE;
    }
    if (editor->session_checkpoint) {
        g_source_remove(editor->session_checkpoint);
        editor->session_checkpoint = 0;
    }
    if (active && gtk_notebook_page_num(editor->notebook, active) >= 0)
        gtk_notebook_set_current_page(editor->notebook, gtk_notebook_page_num(editor->notebook, active));
    if (editor->session_write)
        g_cancellable_cancel(editor->session_write);
    g_clear_object(&editor->session_write);
    if (write_session(editor, PREVIOUS_SESSION) && editor->session_ready) {
        g_autofree char *path = g_build_filename(editor->config_dir, editor->recovery_name, NULL);
        g_unlink(path);
        remove_recovered_checkpoint(editor);
    }
    editor->session_ready = FALSE;
    return FALSE;
}

/* Release window-owned models and detach the screen-wide CSS provider. */
static void window_destroyed(GtkWidget *widget, gpointer data)
{
    Editor *editor = data;
    gtk_style_context_remove_provider_for_screen(gtk_widget_get_screen(widget), GTK_STYLE_PROVIDER(editor->css));
    gtk_style_context_remove_provider_for_screen(gtk_widget_get_screen(widget), GTK_STYLE_PROVIDER(editor->zoom_css));
    g_clear_object(&editor->zoom_css);
    g_clear_object(&editor->css);
    g_clear_object(&editor->recent_files);
    if (editor->session_write)
        g_cancellable_cancel(editor->session_write);
    g_clear_object(&editor->session_write);
    if (editor->tab_layout_idle) {
        g_source_remove(editor->tab_layout_idle);
        editor->tab_layout_idle = 0;
    }
    editor->tab_scroll = NULL;
    editor->tab_strip = NULL;
    editor->tab_fullscreen_requested = FALSE;
    editor->window = NULL;
}

/* Select the tab that contains the chosen search result. */
static void show_search_document(GtkTextView *view, gpointer data)
{
    Editor *editor = data;
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
        Document *doc = document_at(editor, i);
        if (GTK_TEXT_VIEW(doc->view) == view) {
            gtk_notebook_set_current_page(editor->notebook, i);
            return;
        }
    }
}

/* Collect the open source views and launch the Find or Replace dialog. */
static void open_search_dialog(Editor *editor, gboolean replace)
{
    int count = gtk_notebook_get_n_pages(editor->notebook);
    int active = gtk_notebook_get_current_page(editor->notebook);
    if (active < 0)
        return;
    g_autofree SearchDocument *documents = g_new0(SearchDocument, count);
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    for (int i = 0; i < count; ++i) {
        Document *doc = document_at(editor, i);
        documents[i].view = GTK_TEXT_VIEW(doc->view);
        char *name = doc->file ? g_file_get_parse_name(doc->file) : g_strdup("Untitled");
        documents[i].name = name;
        g_ptr_array_add(names, name);
    }
    search_dialog(window(editor), documents, count, active, replace, &editor->search,
                  show_search_document, editor);
}

/* Ask for a one-based line number, then reveal and scroll to that line. */
static void go_to_line(Document *doc)
{
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Go to Line", window(doc->editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_USE_HEADER_BAR,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Go", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(dialog);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), box);
    GtkWidget *label = gtk_label_new_with_mnemonic("_Line number");
    GtkWidget *number = gtk_spin_button_new_with_range(1, gtk_text_buffer_get_line_count(buffer), 1);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), number);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(number), gtk_text_iter_get_line(&cursor) + 1);
    gtk_entry_set_activates_default(GTK_ENTRY(number), TRUE);
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), number, TRUE, TRUE, 0);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(number);
    gtk_editable_select_region(GTK_EDITABLE(number), 0, -1);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        gtk_spin_button_update(GTK_SPIN_BUTTON(number));
        int line = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(number)) - 1;
        gtk_text_buffer_get_iter_at_line(buffer, &cursor, line);
        folding_reveal(doc->view, &cursor);
        gtk_text_buffer_place_cursor(buffer, &cursor);
        gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(doc->view), &cursor, 0.08, FALSE, 0, 0);
    }
    gtk_widget_destroy(dialog);
}

static const struct {
    const char *label, *shortcut;
} line_operations[] = {
    [REMOVE_EMPTY] = {"Remove Empty Lines", "<Primary><Shift>F1"},
    [REMOVE_BLANK] = {"Remove Empty or Whitespace-Only Lines", "<Primary><Shift>F2"},
    [REMOVE_DUPLICATES] = {"Remove Duplicate Lines", "<Primary><Shift>F3"},
    [TRIM_TRAILING] = {"Trim Trailing Spaces and Tabs", "<Primary><Shift>F4"},
    [SORT_ASCENDING] = {"Sort A–Z", "<Primary><Shift>F5"},
    [SORT_DESCENDING] = {"Sort Z–A", "<Primary><Shift>F6"},
};

/* Apply the line operation encoded in the action target to the current tab. */
static void activate_line_operation(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    Document *doc = current_document(data);
    int operation = g_variant_get_int32(parameter);
    if (doc && operation >= 0 && (guint)operation < G_N_ELEMENTS(line_operations))
        line_operation(GTK_TEXT_BUFFER(doc->buffer), operation);
}

/* Use the source view's indentation rules over the selection or current line. */
static void indent_document(Document *doc, gboolean unindent)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_selection_bounds(GTK_TEXT_BUFFER(doc->buffer), &start, &end);
    if (unindent)
        gtk_source_view_unindent_lines(doc->view, &start, &end);
    else
        gtk_source_view_indent_lines(doc->view, &start, &end);
}

/* Dispatch a window action to its editor-level or document-level handler. */
static void activate_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    Editor *editor = data;
    const char *name = g_action_get_name(G_ACTION(action));
    Document *doc = current_document(editor);

    if (g_str_equal(name, "new")) {
        new_document(editor);
    } else if (g_str_equal(name, "open")) {
        choose_files(editor);
    } else if (g_str_equal(name, "reopen-tab")) {
        reopen_closed_tab(editor);
    } else if (g_str_equal(name, "restore-session")) {
        if (!editor->restoring_session) {
            g_autoptr(GKeyFile) session = read_session(editor, PREVIOUS_SESSION);
            if (session)
                restore_session(editor, session, FALSE);
            else
                show_error(editor, "No previous session", "TarboEdit saves a session when the window closes normally.");
        }
    } else if (g_str_equal(name, "find") || g_str_equal(name, "replace")) {
        open_search_dialog(editor, g_str_equal(name, "replace"));
    } else if (doc && g_str_equal(name, "go-to-line")) {
        go_to_line(doc);
    } else if (doc && (g_str_equal(name, "indent") || g_str_equal(name, "unindent"))) {
        indent_document(doc, g_str_equal(name, "unindent"));
    } else if (doc && g_str_equal(name, "line-comment")) {
        GtkSourceLanguage *language = gtk_source_buffer_get_language(doc->buffer);
        const char *marker = language ? gtk_source_language_get_metadata(language, "line-comment-start") : NULL;
        if (marker && *marker)
            toggle_line_comments(GTK_TEXT_BUFFER(doc->buffer), marker);
        else
            show_error(editor, "Line comments unavailable", "The current language has no line comment marker.");
    } else if (doc && (g_str_equal(name, "convert-lf") || g_str_equal(name, "convert-crlf"))) {
        convert_line_endings(GTK_TEXT_BUFFER(doc->buffer), g_str_equal(name, "convert-crlf"));
        refresh_line_ending(doc);
    } else if (doc && (g_str_equal(name, "fold-all") || g_str_equal(name, "unfold-all"))) {
        folding_set_all(doc->view, g_str_equal(name, "fold-all"));
    } else if (g_str_equal(name, "fullscreen")) {
        /* Use the window manager's actual state so external changes are respected. */
        GdkWindow *surface = gtk_widget_get_window(editor->window);
        if (surface && (gdk_window_get_state(surface) & GDK_WINDOW_STATE_FULLSCREEN))
            gtk_window_unfullscreen(window(editor));
        else
            gtk_window_fullscreen(window(editor));
    } else if (g_str_equal(name, "license")) {
        show_license_dialog(window(editor));
    } else if (g_str_equal(name, "about")) {
        show_about_dialog(window(editor));
    } else if (g_str_equal(name, "edit-profiles")) {
        if (!editor->generated_profiles)
            show_error(editor, "Could not start the profile editor", TARBOEDIT_NAME " needs a writable temporary directory to load profiles.");
        else if (profile_edit(window(editor), editor->config_dir))
            reload_profiles(editor);
    } else if (g_str_equal(name, "profiles")) {
        g_autofree char *uri = g_filename_to_uri(editor->config_dir, NULL, NULL);
        g_autoptr(GError) error = NULL;
        if (!gtk_show_uri_on_window(window(editor), uri, GDK_CURRENT_TIME, &error))
            show_error(editor, "Could not open the profiles folder", error->message);
    } else if (g_str_equal(name, "reload")) {
        reload_profiles(editor);
    } else if (g_str_equal(name, "quit")) {
        gtk_window_close(window(editor));
    } else if (doc && g_str_equal(name, "save")) {
        save_document(doc, FALSE);
    } else if (doc && g_str_equal(name, "save-as")) {
        save_document(doc, TRUE);
    } else if (doc && g_str_equal(name, "reopen-encoding")) {
        change_document_encoding(doc, TRUE);
    } else if (doc && g_str_equal(name, "convert-encoding")) {
        change_document_encoding(doc, FALSE);
    } else if (doc && g_str_equal(name, "close")) {
        close_document(doc);
    } else if (g_str_has_prefix(name, "close-")) {
        close_tab_group(editor, name);
    } else if (doc && g_str_equal(name, "undo")) {
        if (gtk_source_buffer_can_undo(doc->buffer))
            gtk_source_buffer_undo(doc->buffer);
    } else if (doc && g_str_equal(name, "redo")) {
        if (gtk_source_buffer_can_redo(doc->buffer))
            gtk_source_buffer_redo(doc->buffer);
    }
}

static const struct {
    const char *name, *label, *accelerator;
} actions[] = {
    {"new", "New", "<Primary>n"},
    {"open", "Open…", "<Primary>o"},
    {"save", "Save", "<Primary>s"},
    {"save-as", "Save As…", "<Primary><Shift>s"},
    {"reopen-encoding", "Reopen with Encoding…", NULL},
    {"convert-encoding", "Convert Encoding…", NULL},
    {"close", "Close Current", "<Primary>w"},
    {"close-left", "Close All to the Left", NULL},
    {"close-right", "Close All to the Right", NULL},
    {"close-others", "Close All but Current", NULL},
    {"close-all", "Close All", NULL},
    {"reopen-tab", "Reopen Closed Tab", "<Primary><Shift>t"},
    {"restore-session", "Restore Previous Session", NULL},
    {"undo", "Undo", "<Primary>z"},
    {"redo", "Redo", "<Primary><Shift>z"},
    {"find", "Find…", "<Primary>f"},
    {"replace", "Replace…", "<Primary>h"},
    {"go-to-line", "Go to Line…", "<Primary>g"},
    {"indent", "Indent Lines", NULL},
    {"unindent", "Unindent Lines", NULL},
    {"line-comment", "Toggle Line Comment", "<Primary>slash"},
    {"convert-lf", "Convert to LF", "<Primary><Shift>F7"},
    {"convert-crlf", "Convert to CRLF", "<Primary><Shift>F8"},
    {"fold-all", "Fold All", "<Primary><Shift>F9"},
    {"unfold-all", "Unfold All", "<Primary><Shift>F10"},
    {"edit-profiles", "Language Profile Editor…", "<Primary><Shift>p"},
    {"profiles", "Open Profiles Folder", "<Primary><Shift>o"},
    {"reload", "Reload Language and Colour Profiles", "<Primary><Shift>r"},
    {"fullscreen", "Toggle Full Screen", "F11"},
    {"license", "License", NULL},
    {"about", "About", "F1"},
    {"quit", "Exit", "<Primary>q"}
};

/* Append a registered command to a menu using its canonical label. */
static void append_command(GMenu *menu, const char *name)
{
    for (guint i = 0; i < G_N_ELEMENTS(actions); ++i) {
        if (g_str_equal(actions[i].name, name)) {
            g_autofree char *action = g_strconcat("win.", name, NULL);
            g_menu_append(menu, actions[i].label, action);
            return;
        }
    }
}

/*
 * Insert clipboard text without formatting if the destination view still
 * exists.
 */
static void paste_plain_received(GtkClipboard *clipboard, const char *text, gpointer data)
{
    (void)clipboard;
    g_autoptr(GtkTextView) view = data;
    if (!text || !*text || !gtk_widget_get_parent(GTK_WIDGET(view)) || !gtk_text_view_get_editable(view))
        return;

    GtkTextBuffer *buffer = gtk_text_view_get_buffer(view);
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete_selection(buffer, TRUE, TRUE);
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
    gtk_text_buffer_insert_interactive(buffer, &cursor, text, -1, TRUE);
    gtk_text_buffer_end_user_action(buffer);
}

/*
 * Dispatch clipboard commands, requesting text asynchronously for Paste
 * Plain.
 */
static void activate_clipboard_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter;
    Editor *editor = data;
    Document *doc = current_document(editor);
    if (!doc)
        return;

    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "paste-plain")) {
        GtkWidget *view = GTK_WIDGET(doc->view);
        GtkClipboard *clipboard = gtk_widget_get_clipboard(view, GDK_SELECTION_CLIPBOARD);
        gtk_clipboard_request_text(clipboard, paste_plain_received, g_object_ref(view));
    } else {
        g_signal_emit_by_name(doc->view, name);
    }
}

/*
 * Copy menu items into another menu while preserving their attributes and
 * targets.
 */
static void append_menu_items(GMenu *menu, GMenuModel *items)
{
    for (int i = 0; i < g_menu_model_get_n_items(items); ++i) {
        g_autoptr(GMenuItem) item = g_menu_item_new_from_model(items, i);
        g_menu_append_item(menu, item);
    }
}

/* Create a compact toolbar dropdown backed by a GTK menu model. */
static GtkWidget *toolbar_menu_button(const char *label, GMenuModel *menu)
{
    GtkWidget *button = gtk_button_new();
    gtk_button_set_label(GTK_BUTTON(button), label);
    gtk_button_set_image(GTK_BUTTON(button), gtk_image_new_from_icon_name("pan-down-symbolic", GTK_ICON_SIZE_MENU));
    gtk_button_set_image_position(GTK_BUTTON(button), GTK_POS_RIGHT);
    gtk_button_set_always_show_image(GTK_BUTTON(button), TRUE);
    hover_menu_attach(button, menu);
    return button;
}

/*
 * Assemble the clipboard, history, search, line operations, and folding
 * sections.
 */
static GtkWidget *build_edit_button(Editor *editor, GMenuModel *operations, GMenuModel *endings,
                                    GMenuModel *sorting, GMenuModel *folding)
{
    const struct {
        const char *label;
        const char *action;
        const char *shortcut;
    } commands[] = {
        {"Copy", "copy-clipboard", "<Primary>c"},
        {"Cut", "cut-clipboard", "<Primary>x"},
        {"Paste", "paste-clipboard", "<Primary>v"},
        {"Paste Plain", "paste-plain", "<Primary><Shift>v"},
    };
    g_autoptr(GMenu) clipboard = g_menu_new();
    for (guint i = 0; i < G_N_ELEMENTS(commands); ++i) {
        g_autoptr(GSimpleAction) action = g_simple_action_new(commands[i].action, NULL);
        g_signal_connect(action, "activate", G_CALLBACK(activate_clipboard_action), editor);
        g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(action));
        g_autofree char *name = g_strconcat("win.", commands[i].action, NULL);
        g_menu_append(clipboard, commands[i].label, name);
        register_shortcut(editor, name, commands[i].shortcut);
    }

    g_autoptr(GMenu) search = g_menu_new();
    append_command(search, "find");
    append_command(search, "replace");
    append_command(search, "go-to-line");
    g_autoptr(GMenu) history = g_menu_new();
    append_command(history, "undo");
    append_command(history, "redo");
    g_autoptr(GMenu) menu = g_menu_new();
    g_menu_append_section(menu, NULL, G_MENU_MODEL(history));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(clipboard));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(search));
    g_autoptr(GMenu) lines = g_menu_new();
    append_command(lines, "indent");
    append_command(lines, "unindent");
    append_command(lines, "line-comment");
    append_menu_items(lines, operations);
    append_menu_items(lines, endings);
    g_autoptr(GMenu) line_operations_menu = g_menu_new();
    g_menu_append_section(line_operations_menu, NULL, G_MENU_MODEL(lines));
    g_menu_append_section(line_operations_menu, NULL, sorting);
    g_menu_append_submenu(menu, "Line Operations", G_MENU_MODEL(line_operations_menu));
    g_menu_append_section(menu, NULL, folding);

    return toolbar_menu_button("Edit", G_MENU_MODEL(menu));
}

/* Assemble file commands and initialise the recent files submenu. */
static GtkWidget *build_file_button(Editor *editor)
{
    editor->recent_files = g_menu_new();
    g_autoptr(GPtrArray) saved = recent_file_list(editor->preferences, NULL);
    refresh_recent_file_menu(editor->recent_files, saved);
    g_autoptr(GSimpleAction) recent_action = g_simple_action_new("open-recent", G_VARIANT_TYPE_STRING);
    g_signal_connect(recent_action, "activate", G_CALLBACK(open_recent_action), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(recent_action));

    g_autoptr(GMenu) commands = g_menu_new();
    append_command(commands, "new");
    append_command(commands, "open");
    g_menu_append_submenu(commands, "Recent", G_MENU_MODEL(editor->recent_files));
    append_command(commands, "save");
    append_command(commands, "save-as");
    append_command(commands, "reopen-encoding");
    append_command(commands, "convert-encoding");
    g_autoptr(GMenu) tabs = g_menu_new();
    append_command(tabs, "close");
    append_command(tabs, "close-left");
    append_command(tabs, "close-right");
    append_command(tabs, "close-others");
    append_command(tabs, "close-all");
    g_menu_append_submenu(commands, "Tabs", G_MENU_MODEL(tabs));
    append_command(commands, "reopen-tab");
    append_command(commands, "restore-session");
    g_autoptr(GMenu) exit = g_menu_new();
    append_command(exit, "quit");
    g_autoptr(GMenu) menu = g_menu_new();
    g_menu_append_section(menu, NULL, G_MENU_MODEL(commands));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(exit));
    return toolbar_menu_button("File", G_MENU_MODEL(menu));
}

/* Open the platform command assignment editor from Tools. */
static void configure_shell_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    Editor *editor = data;
    shell_commands_configure(window(editor), editor->config_dir, NULL);
}

/* Run the command assigned to the selected function key for the active file. */
static void run_shell_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    Editor *editor = data;
    Document *doc = current_document(editor);
    shell_commands_run(window(editor), editor->config_dir,
                       doc ? doc->file : NULL, g_variant_get_string(parameter, NULL));
}

#ifdef TARBOEDIT_LINUX_DEFAULTS
/* Ask before modifying the current desktop user's default applications. */
static void offer_file_defaults(Editor *editor)
{
    GtkWidget *dialog = gtk_message_dialog_new(window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_NONE, "Make TarboEdit the default editor?");
    style_dialog(dialog);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
        "This changes which app opens supported text and source file types for your account. "
        "Your previous handlers stay as fallbacks when the TarboEdit desktop package is removed.");
    gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Keep Current Defaults", GTK_RESPONSE_CANCEL,
                           "_Make Default", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
    int response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    if (response != GTK_RESPONSE_ACCEPT || !editor->window)
        return;

    guint count;
    g_autoptr(GError) error = NULL;
    if (!file_defaults_set(editor->languages, &count, &error)) {
        show_error(editor, "Could not update file defaults", error->message);
        return;
    }
    dialog = gtk_message_dialog_new(window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_INFO,
        GTK_BUTTONS_OK, "Saved defaults for %u file types", count);
    style_dialog(dialog);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

/* Let users who declined at first launch make the same choice later. */
static void file_defaults_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    (void)parameter;
    offer_file_defaults(data);
}
#endif

/* Change how future launches register with GTK. */
static void change_multiple_instances(GSimpleAction *action, GVariant *value, gpointer data)
{
    Editor *editor = data;
    g_autoptr(GVariant) old_state = g_action_get_state(G_ACTION(action));
    gboolean previous = g_variant_get_boolean(old_state);
    g_key_file_set_boolean(editor->preferences, "General", "AllowMultipleInstances",
                           g_variant_get_boolean(value));
    if (save_preferences(editor))
        g_simple_action_set_state(action, value);
    else
        g_key_file_set_boolean(editor->preferences, "General", "AllowMultipleInstances", previous);
}

/* Register the Tools menu and the five otherwise unmodified function keys. */
static GtkWidget *build_tools_button(Editor *editor)
{
    g_autoptr(GSimpleAction) configure = g_simple_action_new("configure-shell-commands", NULL);
    g_signal_connect(configure, "activate", G_CALLBACK(configure_shell_action), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(configure));
    g_autoptr(GSimpleAction) run = g_simple_action_new("run-shell-command", G_VARIANT_TYPE_STRING);
    g_signal_connect(run, "activate", G_CALLBACK(run_shell_action), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(run));

    g_autoptr(GMenu) menu = g_menu_new();
    g_autoptr(GSimpleAction) multiple = g_simple_action_new_stateful("allow-multiple-instances", NULL,
        g_variant_new_boolean(g_key_file_get_boolean(editor->preferences, "General", "AllowMultipleInstances", NULL)));
    g_signal_connect(multiple, "change-state", G_CALLBACK(change_multiple_instances), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(multiple));
    g_menu_append(menu, "Allow multiple instances of TurboEdit", "win.allow-multiple-instances");
#ifdef TARBOEDIT_LINUX_DEFAULTS
    if (file_defaults_available()) {
        g_autoptr(GSimpleAction) defaults = g_simple_action_new("file-defaults", NULL);
        g_signal_connect(defaults, "activate", G_CALLBACK(file_defaults_action), editor);
        g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(defaults));
        g_menu_append(menu, "Set as Default Editor…", "win.file-defaults");
    }
#endif
    g_autoptr(GMenu) commands = g_menu_new();
    g_menu_append(commands, "Configure Shell Commands…", "win.configure-shell-commands");
    for (int number = 5; number <= 9; ++number) {
        g_autofree char *key = g_strdup_printf("F%d", number);
        g_autofree char *label = g_strdup_printf("Run %s Command", key);
        g_autoptr(GVariant) target = g_variant_ref_sink(g_variant_new_string(key));
        g_autofree char *detailed = g_action_print_detailed_name("win.run-shell-command", target);
        g_menu_append(commands, label, detailed);
        register_shortcut(editor, detailed, key);
    }
    g_menu_append_section(menu, NULL, G_MENU_MODEL(commands));
    return toolbar_menu_button("Tools", G_MENU_MODEL(menu));
}

/* Create the application window, install actions, and assemble the editor UI. */
static void build_window(Editor *editor)
{
    if (preference_enabled(editor, "Mode7Font", FALSE))
        load_mode7(editor);
    g_autoptr(GError) icon_error = NULL;
    g_autoptr(GdkPixbuf) icon = gdk_pixbuf_new_from_resource(
        "/org/tarboedit/TarboEdit/tarboedit.svg", &icon_error);
    if (icon)
        gtk_window_set_default_icon(icon);
    else
        g_warning("Could not load the TarboEdit window icon: %s", icon_error->message);
    editor->window = gtk_application_window_new(editor->application);
    gtk_window_set_title(window(editor), TARBOEDIT_WINDOW_TITLE);
    gtk_window_set_default_size(window(editor), 960, 640);
    g_signal_connect(editor->window, "delete-event", G_CALLBACK(window_closing), editor);
    g_signal_connect(editor->window, "destroy", G_CALLBACK(window_destroyed), editor);

    editor->header = GTK_HEADER_BAR(gtk_header_bar_new());
    gtk_header_bar_set_title(editor->header, TARBOEDIT_WINDOW_TITLE);
    gtk_header_bar_set_has_subtitle(editor->header, FALSE);
    gtk_header_bar_set_show_close_button(editor->header, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(editor->header)), "tarbo-header");
    gtk_window_set_titlebar(window(editor), GTK_WIDGET(editor->header));
    editor->css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(gtk_widget_get_screen(editor->window),
        GTK_STYLE_PROVIDER(editor->css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    editor->zoom_index = ZOOM_DEFAULT;
    editor->zoom_css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(gtk_widget_get_screen(editor->window),
        GTK_STYLE_PROVIDER(editor->zoom_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_autoptr(GMenu) view = build_view_menu(editor);
    register_shortcut(editor, "win.show-toolbar", "<Primary><Shift>F11");
    register_shortcut(editor, "win.zoom-level(100)", "<Primary>0");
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
    g_autoptr(GMenu) endings = g_menu_new();
    g_autoptr(GMenu) folding = g_menu_new();
    g_autoptr(GMenu) operations = g_menu_new();
    g_autoptr(GMenu) sorting = g_menu_new();
    g_autoptr(GMenu) languages = g_menu_new();
    g_autoptr(GMenu) help = g_menu_new();
    g_autoptr(GSimpleAction) line_action = g_simple_action_new("line-op", G_VARIANT_TYPE_INT32);
    g_signal_connect(line_action, "activate", G_CALLBACK(activate_line_operation), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(line_action));
    for (guint i = 0; i < G_N_ELEMENTS(line_operations); ++i) {
        g_autoptr(GVariant) value = g_variant_ref_sink(g_variant_new_int32(i));
        g_autofree char *detailed = g_action_print_detailed_name("win.line-op", value);
        GMenu *section = i == SORT_ASCENDING || i == SORT_DESCENDING ? sorting : operations;
        g_menu_append(section, line_operations[i].label, detailed);
        register_shortcut(editor, detailed, line_operations[i].shortcut);
    }
    for (guint i = 0; i < G_N_ELEMENTS(actions); ++i) {
        g_autoptr(GSimpleAction) action = g_simple_action_new(actions[i].name, NULL);
        g_signal_connect(action, "activate", G_CALLBACK(activate_action), editor);
        g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(action));
        g_autofree char *detailed_name = g_strconcat("win.", actions[i].name, NULL);
        if (g_str_equal(actions[i].name, "convert-lf") || g_str_equal(actions[i].name, "convert-crlf")) {
            g_menu_append(endings, actions[i].label, detailed_name);
        } else if (g_str_equal(actions[i].name, "fold-all") || g_str_equal(actions[i].name, "unfold-all")) {
            g_menu_append(folding, actions[i].label, detailed_name);
        } else if (g_str_equal(actions[i].name, "edit-profiles") ||
                   g_str_equal(actions[i].name, "profiles") ||
                   g_str_equal(actions[i].name, "reload")) {
            g_menu_append(languages, actions[i].label, detailed_name);
        } else if (g_str_equal(actions[i].name, "fullscreen")) {
            g_menu_prepend(view, actions[i].label, detailed_name);
        } else if (g_str_equal(actions[i].name, "license") || g_str_equal(actions[i].name, "about")) {
            g_menu_append(help, actions[i].label, detailed_name);
        }
        if (actions[i].accelerator)
            register_shortcut(editor, detailed_name, actions[i].accelerator);
    }
    g_autoptr(GSimpleAction) set_language = g_simple_action_new_stateful("set-language", G_VARIANT_TYPE_STRING,
                                 g_variant_new_string(""));
    g_signal_connect(set_language, "activate", G_CALLBACK(set_language_action), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(set_language));
    g_autoptr(GSimpleAction) choose_language = g_simple_action_new("choose-language", NULL);
    g_signal_connect(choose_language, "activate", G_CALLBACK(choose_language_action), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(choose_language));

    register_shortcut(editor, "win.set-language('')", "<Primary><Shift>a");
    register_shortcut(editor, "win.choose-language", "<Primary><Shift>l");

    GtkWidget *layout = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(editor->window), layout);
    editor->toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(editor->toolbar), "tarbo-toolbar");
    gtk_container_set_border_width(GTK_CONTAINER(editor->toolbar), 3);
    gtk_box_pack_start(GTK_BOX(layout), editor->toolbar, FALSE, FALSE, 0);
    GtkWidget *menu_buttons[] = {
        build_file_button(editor),
        build_edit_button(editor, G_MENU_MODEL(operations), G_MENU_MODEL(endings),
                          G_MENU_MODEL(sorting), G_MENU_MODEL(folding)),
        toolbar_menu_button("View", G_MENU_MODEL(view)),
        toolbar_menu_button("Languages", G_MENU_MODEL(languages)),
        build_tools_button(editor),
        toolbar_menu_button("Help", G_MENU_MODEL(help)),
    };
    for (guint i = 0; i < G_N_ELEMENTS(menu_buttons); ++i) {
        if (i > 0)
            gtk_box_pack_start(GTK_BOX(editor->toolbar), gtk_separator_new(GTK_ORIENTATION_VERTICAL),
                               FALSE, FALSE, 2);
        gtk_box_pack_start(GTK_BOX(editor->toolbar), menu_buttons[i], FALSE, FALSE, 0);
    }
    editor->language_picker = GTK_MENU_BUTTON(gtk_menu_button_new());
    gtk_menu_button_set_use_popover(editor->language_picker, FALSE);
    GtkWidget *language_button_content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    editor->language_label = GTK_LABEL(gtk_label_new("Automatic"));
    gtk_label_set_max_width_chars(editor->language_label, 24);
    gtk_label_set_ellipsize(editor->language_label, PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(language_button_content), GTK_WIDGET(editor->language_label), TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(language_button_content),
        gtk_image_new_from_icon_name("pan-down-symbolic", GTK_ICON_SIZE_BUTTON), FALSE, FALSE, 0);
    GtkWidget *default_indicator = gtk_bin_get_child(GTK_BIN(editor->language_picker));
    if (default_indicator)
        gtk_container_remove(GTK_CONTAINER(editor->language_picker), default_indicator);
    gtk_container_add(GTK_CONTAINER(editor->language_picker), language_button_content);
    editor->scheme_picker = GTK_COMBO_BOX_TEXT(gtk_combo_box_text_new());
    gtk_widget_set_tooltip_text(GTK_WIDGET(editor->language_picker), "Language profile");
    gtk_widget_set_tooltip_text(GTK_WIDGET(editor->scheme_picker), "Syntax colour scheme");
    atk_object_set_name(gtk_widget_get_accessible(GTK_WIDGET(editor->language_picker)), "Language profile");
    atk_object_set_name(gtk_widget_get_accessible(GTK_WIDGET(editor->scheme_picker)), "Syntax colour scheme");
    gtk_box_pack_end(GTK_BOX(editor->toolbar), GTK_WIDGET(editor->scheme_picker), FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(editor->toolbar), gtk_separator_new(GTK_ORIENTATION_VERTICAL),
                     FALSE, FALSE, 2);
    gtk_box_pack_end(GTK_BOX(editor->toolbar), GTK_WIDGET(editor->language_picker), FALSE, FALSE, 0);

    editor->notebook = GTK_NOTEBOOK(gtk_notebook_new());
    gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(editor->notebook)), "tarbo-tabs");
    gtk_notebook_set_show_tabs(editor->notebook, FALSE);

    editor->tab_scroll = GTK_SCROLLED_WINDOW(gtk_scrolled_window_new(NULL, NULL));
    gtk_scrolled_window_set_policy(editor->tab_scroll, GTK_POLICY_EXTERNAL, GTK_POLICY_EXTERNAL);
    gtk_scrolled_window_set_propagate_natural_height(editor->tab_scroll, TRUE);
    editor->tab_strip = GTK_FLOW_BOX(gtk_flow_box_new());
    gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(editor->tab_strip)), "tarbo-tab-strip");
    gtk_widget_set_halign(GTK_WIDGET(editor->tab_strip), GTK_ALIGN_START);
    gtk_flow_box_set_column_spacing(editor->tab_strip, 2);
    gtk_flow_box_set_row_spacing(editor->tab_strip, 2);
    gtk_flow_box_set_selection_mode(editor->tab_strip, GTK_SELECTION_SINGLE);
    gtk_flow_box_set_sort_func(editor->tab_strip, compare_tabs, editor->notebook, NULL);
    gtk_container_add(GTK_CONTAINER(editor->tab_scroll), GTK_WIDGET(editor->tab_strip));
    gtk_box_pack_start(GTK_BOX(layout), GTK_WIDGET(editor->tab_scroll), FALSE, FALSE, 0);
    g_signal_connect(editor->tab_strip, "child-activated", G_CALLBACK(tab_activated), editor);
    g_signal_connect(editor->window, "size-allocate", G_CALLBACK(tab_area_resized), editor);
    g_signal_connect(editor->tab_scroll, "size-allocate", G_CALLBACK(tab_area_resized), editor);
    gtk_box_pack_start(GTK_BOX(layout), GTK_WIDGET(editor->notebook), TRUE, TRUE, 0);
    g_signal_connect_after(editor->notebook, "switch-page", G_CALLBACK(page_switched), editor);
    g_signal_connect_after(editor->notebook, "page-reordered", G_CALLBACK(page_reordered), editor);
    const char *tab_signals[] = {"switch-page", "page-reordered", "page-added", "page-removed"};
    for (guint i = 0; i < G_N_ELEMENTS(tab_signals); ++i)
        g_signal_connect_after(editor->notebook, tab_signals[i], G_CALLBACK(update_tab_actions), editor);

    editor->status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_style_context_add_class(gtk_widget_get_style_context(editor->status), "tarbo-status");
    gtk_container_set_border_width(GTK_CONTAINER(editor->status), 4);
    editor->document_status = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_xalign(editor->document_status, 0);
    gtk_box_pack_start(GTK_BOX(editor->status), GTK_WIDGET(editor->document_status), FALSE, FALSE, 4);

    editor->line_ending_button = gtk_menu_button_new();
    gtk_button_set_label(GTK_BUTTON(editor->line_ending_button), "No EOL");
    gtk_menu_button_set_use_popover(GTK_MENU_BUTTON(editor->line_ending_button), FALSE);
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(editor->line_ending_button), G_MENU_MODEL(endings));
    gtk_widget_set_tooltip_text(editor->line_ending_button, "Line endings");
    gtk_box_pack_start(GTK_BOX(editor->status), editor->line_ending_button, FALSE, FALSE, 0);
    editor->language_status = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_xalign(editor->language_status, 0);
    gtk_label_set_ellipsize(editor->language_status, PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(editor->status), GTK_WIDGET(editor->language_status), TRUE, TRUE, 0);

    GtkWidget *lock_status = gtk_label_new(NULL);
    GdkKeymap *keymap = gdk_keymap_get_for_display(gtk_widget_get_display(editor->window));
    refresh_lock_status(keymap, GTK_LABEL(lock_status));
    g_signal_connect_object(keymap, "state-changed", G_CALLBACK(refresh_lock_status), lock_status, 0);
#ifdef G_OS_WIN32
    /* Win32 GTK can read the toggle bits without emitting state-changed. */
    const char *lock_events[] = {"key-press-event", "key-release-event", "focus-in-event"};
    for (guint i = 0; i < G_N_ELEMENTS(lock_events); ++i) {
        g_signal_connect_object(editor->window, lock_events[i],
            G_CALLBACK(refresh_win32_lock_status), lock_status, 0);
    }
#endif
    gtk_box_pack_end(GTK_BOX(editor->status), lock_status, FALSE, FALSE, 4);

    gtk_widget_show_all(editor->status);
    gtk_widget_set_no_show_all(editor->status, TRUE);
    gtk_box_pack_start(GTK_BOX(layout), editor->status, FALSE, FALSE, 0);
    g_signal_connect(editor->scheme_picker, "changed", G_CALLBACK(scheme_changed), editor);

    gtk_drag_dest_set(editor->window, GTK_DEST_DEFAULT_ALL, NULL, 0, GDK_ACTION_COPY);
    gtk_drag_dest_add_uri_targets(editor->window);
    g_signal_connect(editor->window, "drag-data-received", G_CALLBACK(drag_received), editor);

    reload_profiles(editor);
    new_document(editor);
    gtk_widget_show_all(editor->toolbar);
    gtk_widget_set_no_show_all(editor->toolbar, TRUE);
    apply_appearance(editor);
    gtk_widget_show_all(editor->window);
}

/* Create the window on demand and present it to the user. */
static void application_activate(GtkApplication *application, gpointer data)
{
    (void)application;
    Editor *editor = data;
    if (!editor->window) {
        build_window(editor);
        offer_crash_recovery(editor);
#ifdef TARBOEDIT_LINUX_DEFAULTS
        if (editor->window && file_defaults_available() &&
            !g_key_file_get_boolean(editor->preferences, "FileDefaults", "Asked", NULL)) {
            g_key_file_set_boolean(editor->preferences, "FileDefaults", "Asked", TRUE);
            save_preferences(editor);
            offer_file_defaults(editor);
        }
#endif
    }
    if (editor->window)
        gtk_window_present(window(editor));
}

/*
 * Present the editor and open the files delivered by the desktop or command
 * line.
 */
static void application_open(GApplication *application, GFile **files, gint count, const gchar *hint, gpointer data)
{
    (void)hint;
    application_activate(GTK_APPLICATION(application), data);
    Editor *editor = data;
    for (int i = 0; editor->window && i < count; ++i)
        open_file(editor, files[i], FALSE, TEXT_AUTO);
}

/*
 * Handle version output, initialise per-user state, run GTK, and release
 * application resources.
 */
int main(int argc, char **argv)
{
    if (argc == 2 && g_str_equal(argv[1], "--version")) {
        g_print(TARBOEDIT_NAME " %s\n", TARBOEDIT_VERSION);
        return 0;
    }

    Editor editor = {0};
    editor.config_dir = g_build_filename(g_get_user_config_dir(), "tarboedit", NULL);
    editor.language_dir = g_build_filename(editor.config_dir, "language-specs", NULL);
    editor.scheme_dir = g_build_filename(editor.config_dir, "styles", NULL);
    if (g_mkdir_with_parents(editor.language_dir, 0700) < 0 ||
        g_mkdir_with_parents(editor.scheme_dir, 0700) < 0)
        g_warning("Could not create the TarboEdit profile folders in %s", editor.config_dir);
    editor.preferences = g_key_file_new();
    editor.saved_preferences = g_key_file_new();
    editor.recovery_name = instance_recovery_name();
    g_autofree char *path = g_build_filename(editor.config_dir, "preferences.ini", NULL);
    g_key_file_load_from_file(editor.preferences, path, G_KEY_FILE_NONE, NULL);
    gsize preferences_length;
    g_autofree char *preferences_snapshot = g_key_file_to_data(editor.preferences, &preferences_length, NULL);
    g_key_file_load_from_data(editor.saved_preferences, preferences_snapshot, preferences_length,
                              G_KEY_FILE_NONE, NULL);

    editor.schemes = gtk_source_style_scheme_manager_new();
    gtk_source_style_scheme_manager_prepend_search_path(editor.schemes, editor.scheme_dir);
    g_autoptr(GError) temporary_error = NULL;
    editor.generated_profiles = g_dir_make_tmp("tarboedit-profiles-XXXXXX", &temporary_error);
    if (editor.generated_profiles)
        gtk_source_style_scheme_manager_prepend_search_path(editor.schemes, editor.generated_profiles);
    else
        g_warning("Could not prepare language profiles: %s", temporary_error->message);
    GApplicationFlags flags = G_APPLICATION_HANDLES_OPEN;
    if (g_key_file_get_boolean(editor.preferences, "General", "AllowMultipleInstances", NULL))
        flags |= G_APPLICATION_NON_UNIQUE;
    editor.application = gtk_application_new("org.tarboedit.TarboEdit", flags);
    g_signal_connect(editor.application, "activate", G_CALLBACK(application_activate), &editor);
    g_signal_connect(editor.application, "open", G_CALLBACK(application_open), &editor);
    int result = g_application_run(G_APPLICATION(editor.application), argc, argv);
    g_object_unref(editor.application);
    remove_mode7(&editor);
    g_clear_object(&editor.languages);
    g_clear_object(&editor.schemes);
    g_key_file_unref(editor.preferences);
    g_key_file_unref(editor.saved_preferences);
    g_free(editor.recovery_name);
    g_free(editor.recovered_name);
    if (editor.generated_profiles) {
        profile_remove_generated(editor.generated_profiles);
        g_rmdir(editor.generated_profiles);
        g_free(editor.generated_profiles);
    }
    if (editor.session_checkpoint)
        g_source_remove(editor.session_checkpoint);
    g_queue_clear_full(&editor.closed_tabs, (GDestroyNotify)g_key_file_unref);
    g_free(editor.search.needle);
    g_free(editor.search.replacement);
    g_free(editor.scheme_dir);
    g_free(editor.language_dir);
    g_free(editor.config_dir);
    return result;
}
