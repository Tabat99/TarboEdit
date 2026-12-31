/*
 * TarboEdit application coordinator: window construction, menus, actions
 * and application lifetime. Document and tab management, file I/O, session
 * recovery, appearance and preferences are handled by their own modules.
 */

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#endif
#include <glib/gstdio.h>

#include "editor-private.h"
#include "appearance.h"
#include "file-io.h"
#include "session.h"
#include "tabs.h"
#include "file-drop.h"
#include "dialog-chrome.h"
#ifdef TARBOEDIT_LINUX_DEFAULTS
#include "file-defaults.h"
#endif
#include "about.h"
#include "festive.h"
#include "folding.h"
#include "hover-menu.h"
#include "line-ops.h"
#include "language-picker.h"
#include "search.h"
#include "profile.h"
#include "preferences.h"
#include "shell-commands.h"
#include "command-process.h"
#include "search-engine.h"
#include "spell-check.h"
#include "textfile.h"

/* Show an error and its detail in a modal message dialog. */
void editor_show_error(Editor *editor, const char *title, const char *detail)
{
    GtkWidget *dialog = gtk_message_dialog_new(window(editor), GTK_DIALOG_MODAL |
        GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", title);
    style_dialog(dialog);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", detail);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

/* Persist settings; keep the error dialogue at the UI boundary. */
gboolean editor_save_preferences(Editor *editor)
{
    g_autoptr(GError) error = NULL;
    if (preferences_save(editor->preferences, &error))
        return TRUE;
    editor_show_error(editor, "Could not save preferences", error->message);
    return FALSE;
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
    g_autoptr(GMenu) menu = language_picker_menu(editor->languages, preferences_key_file(editor->preferences));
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
    editor_apply_language(doc);
    editor_refresh_document(doc);
    editor_schedule_session_checkpoint(editor);
    if (language_picker_remember(editor->languages, preferences_key_file(editor->preferences), id)) {
        update_language_menu(editor);
        editor_save_preferences(editor);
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
    if (id && tabs_page_is_open(editor, page))
        select_language(doc, id);
}

/* GtkSourceView reads language files from disk. Materialise the embedded
 * definitions into the private, automatically cleaned profile directory. */
static void write_bundled_languages(const char *directory)
{
    const char *names[] = {"cupl.lang", "asm65-common.lang", "ca65.lang",
                           "beebasm.lang", "asm6502caed.lang", "asm65c02caed.lang",
                           "asm65816caed.lang", "m68k.lang", "z80.lang", "turbo-pascal.lang"};
    for (guint i = 0; i < G_N_ELEMENTS(names); ++i) {
        g_autofree char *resource = g_strconcat(
            "/org/tarboedit/TarboEdit/language-specs/", names[i], NULL);
        g_autoptr(GError) error = NULL;
        g_autoptr(GBytes) bytes = g_resources_lookup_data(resource, G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
        if (bytes) {
            g_autofree char *path = g_build_filename(directory, names[i], NULL);
            gsize size;
            const char *xml = g_bytes_get_data(bytes, &size);
            if (g_file_set_contents(path, xml, size, &error))
                continue;
        }
        g_warning("Could not load bundled language %s: %s", names[i],
                  error ? error->message : "Unknown error");
    }
}

/*
 * Regenerate custom profiles, rebuild the language manager, and refresh open
 * tabs.
 */
static void reload_profiles(Editor *editor)
{
    if (editor->generated_profiles) {
        profile_generate_all(editor->config_dir, editor->generated_profiles);
        write_bundled_languages(editor->generated_profiles);
        appearance_prepare_schemes(editor);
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
    appearance_refresh_scheme_picker(editor);

    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
        Document *doc = document_at(editor, i);
        editor_apply_language(doc);
        editor_refresh_document(doc);
    }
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
        if (!tabs_confirm_close(document_at(editor, i)))
            return TRUE;
    }
    session_stop_timer(editor);
    if (active && gtk_notebook_page_num(editor->notebook, active) >= 0)
        gtk_notebook_set_current_page(editor->notebook, gtk_notebook_page_num(editor->notebook, active));
    session_finish_window(editor);
    return FALSE;
}

/* Release window-owned models and detach the screen-wide CSS provider. */
static void window_destroyed(GtkWidget *widget, gpointer data)
{
    Editor *editor = data;
    appearance_clear_window(editor, widget);
    g_clear_object(&editor->recent_files);
    session_detach_window(editor);
    spell_check_clear(editor);
    tabs_clear_window(editor);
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
    Editor *editor = doc->editor;
    g_autoptr(GtkWidget) page = g_object_ref(doc->page);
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
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT && tabs_page_is_open(editor, page)) {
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
    if (doc && operation >= 0 && (guint)operation < G_N_ELEMENTS(line_operations)) {
        g_autoptr(GError) error = NULL;
        if (!line_operation(GTK_TEXT_BUFFER(doc->buffer), operation, &error))
            editor_show_error(doc->editor, "Line operation refused", error->message);
    }
}

/* Use the source view's indentation rules over the selection or current line. */
static void indent_document(Document *doc, gboolean unindent)
{
    GtkTextIter start, end;
    g_autoptr(GError) error = NULL;
    guint width = MAX(gtk_source_view_get_tab_width(doc->view),
                      (guint)MAX(0, gtk_source_view_get_indent_width(doc->view)));
    if (!line_indent_allowed(GTK_TEXT_BUFFER(doc->buffer), width, unindent, &error)) {
        editor_show_error(doc->editor, "Indentation refused", error->message);
        return;
    }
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
        editor_new_document(editor);
    } else if (g_str_equal(name, "open")) {
        file_io_choose_files(editor);
    } else if (g_str_equal(name, "reopen-tab")) {
        session_reopen_closed_tab(editor);
    } else if (g_str_equal(name, "restore-session")) {
        session_restore_previous(editor);
    } else if (g_str_equal(name, "find") || g_str_equal(name, "replace")) {
        open_search_dialog(editor, g_str_equal(name, "replace"));
    } else if (doc && g_str_equal(name, "go-to-line")) {
        go_to_line(doc);
    } else if (doc && (g_str_equal(name, "indent") || g_str_equal(name, "unindent"))) {
        indent_document(doc, g_str_equal(name, "unindent"));
    } else if (doc && g_str_equal(name, "line-comment")) {
        GtkSourceLanguage *language = gtk_source_buffer_get_language(doc->buffer);
        const char *marker = language ? gtk_source_language_get_metadata(language, "line-comment-start") : NULL;
        if (marker && *marker) {
            g_autoptr(GError) error = NULL;
            if (!toggle_line_comments(GTK_TEXT_BUFFER(doc->buffer), marker, &error))
                editor_show_error(editor, "Line commenting refused", error->message);
        } else
            editor_show_error(editor, "Line comments unavailable", "The current language has no line comment marker.");
    } else if (doc && (g_str_equal(name, "convert-lf") || g_str_equal(name, "convert-crlf"))) {
        g_autoptr(GError) error = NULL;
        if (convert_line_endings(GTK_TEXT_BUFFER(doc->buffer), g_str_equal(name, "convert-crlf"), &error))
            tabs_refresh_line_ending(doc);
        else
            editor_show_error(editor, "Line-ending conversion refused", error->message);
    } else if (doc && (g_str_equal(name, "fold-all") || g_str_equal(name, "unfold-all"))) {
        if (!folding_set_all(doc->view, g_str_equal(name, "fold-all")))
            editor_show_error(editor, "Folding unavailable", "This document exceeds the folding size or complexity limits. Its text has not been changed.");
    } else if (g_str_equal(name, "fullscreen")) {
        /* Use the window manager's actual state so external changes are respected. */
        GdkWindow *surface = gtk_widget_get_window(editor->window);
        if (surface && (gdk_window_get_state(surface) & GDK_WINDOW_STATE_FULLSCREEN))
            gtk_window_unfullscreen(window(editor));
        else
            gtk_window_fullscreen(window(editor));
    } else if (g_str_equal(name, "license")) {
        show_license_dialog(window(editor));
    } else if (g_str_equal(name, "additional-licensing")) {
        show_additional_licensing_dialog(window(editor));
    } else if (g_str_equal(name, "about")) {
        show_about_dialog(window(editor), festive_current_theme(editor->festive_config,
            preferences_key_file(editor->preferences), editor->festive_test_mode));
    } else if (g_str_equal(name, "edit-profiles")) {
        if (!editor->generated_profiles)
            editor_show_error(editor, "Could not start the profile editor", TARBOEDIT_NAME " needs a writable temporary directory to load profiles.");
        else if (profile_edit(window(editor), editor->config_dir))
            reload_profiles(editor);
    } else if (g_str_equal(name, "profiles")) {
        g_autofree char *uri = g_filename_to_uri(editor->config_dir, NULL, NULL);
        g_autoptr(GError) error = NULL;
        if (!gtk_show_uri_on_window(window(editor), uri, GDK_CURRENT_TIME, &error))
            editor_show_error(editor, "Could not open the profiles folder", error->message);
    } else if (g_str_equal(name, "reload")) {
        reload_profiles(editor);
    } else if (g_str_equal(name, "quit")) {
        gtk_window_close(window(editor));
    } else if (doc && g_str_equal(name, "save")) {
        file_io_save_document(doc, FALSE);
    } else if (doc && g_str_equal(name, "save-as")) {
        file_io_save_document(doc, TRUE);
    } else if (doc && g_str_equal(name, "reopen-encoding")) {
        file_io_change_document_encoding(doc, TRUE);
    } else if (doc && g_str_equal(name, "convert-encoding")) {
        file_io_change_document_encoding(doc, FALSE);
    } else if (doc && g_str_equal(name, "close")) {
        tabs_close_document(doc);
    } else if (g_str_has_prefix(name, "close-")) {
        tabs_close_group(editor, name);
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
    {"additional-licensing", "Additional Licensing…", NULL},
    {"about", "About", NULL},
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
    file_io_init_recent_menu(editor);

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
        editor_show_error(editor, "Could not update file defaults", error->message);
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
    g_key_file_set_boolean(preferences_key_file(editor->preferences), "General", "AllowMultipleInstances",
                           g_variant_get_boolean(value));
    if (editor_save_preferences(editor))
        g_simple_action_set_state(action, value);
    else
        g_key_file_set_boolean(preferences_key_file(editor->preferences), "General", "AllowMultipleInstances", previous);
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
        g_variant_new_boolean(g_key_file_get_boolean(preferences_key_file(editor->preferences), "General", "AllowMultipleInstances", NULL)));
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
    appearance_init_window(editor);
    g_autoptr(GMenu) view = build_view_menu(editor);
    register_shortcut(editor, "win.show-toolbar", "<Primary><Shift>F11");
    if (editor->festive_testing)
        register_shortcut(editor, "win.festive-test", "<Primary><Shift><Alt>F7");
    register_shortcut(editor, "win.zoom-level(100)", "<Primary>0");
    appearance_attach_window_zoom(editor);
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
        } else if (g_str_equal(actions[i].name, "license") ||
                   g_str_equal(actions[i].name, "additional-licensing") ||
                   g_str_equal(actions[i].name, "about")) {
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
    g_autoptr(GMenu) spelling_menu = spell_check_menu(editor);
    register_shortcut(editor, "win.spell-enabled", "F10");
    register_shortcut(editor, "win.spell-manage", "<Primary>F10");
    GtkWidget *menu_buttons[TOOLBAR_MENU_COUNT] = {
        [TOOLBAR_FILE] = build_file_button(editor),
        [TOOLBAR_EDIT] = build_edit_button(editor, G_MENU_MODEL(operations), G_MENU_MODEL(endings),
                                           G_MENU_MODEL(sorting), G_MENU_MODEL(folding)),
        [TOOLBAR_VIEW] = toolbar_menu_button("View", G_MENU_MODEL(view)),
        [TOOLBAR_LANGUAGES] = toolbar_menu_button("Languages", G_MENU_MODEL(languages)),
        [TOOLBAR_TOOLS] = build_tools_button(editor),
        [TOOLBAR_SPELLING] = toolbar_menu_button("Spelling", G_MENU_MODEL(spelling_menu)),
        [TOOLBAR_HELP] = toolbar_menu_button("Help", G_MENU_MODEL(help)),
    };
    for (guint i = 0; i < G_N_ELEMENTS(menu_buttons); ++i) {
        editor->toolbar_buttons[i] = menu_buttons[i];
        if (i > 0) {
            editor->toolbar_separators[i] = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
            gtk_box_pack_start(GTK_BOX(editor->toolbar), editor->toolbar_separators[i],
                               FALSE, FALSE, 2);
        }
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
    editor->toolbar_picker_separator = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_box_pack_end(GTK_BOX(editor->toolbar), editor->toolbar_picker_separator,
                     FALSE, FALSE, 2);
    gtk_box_pack_end(GTK_BOX(editor->toolbar), GTK_WIDGET(editor->language_picker), FALSE, FALSE, 0);

    tabs_build_area(editor, layout);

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
    appearance_connect_scheme_picker(editor);

    file_drop_attach_window(editor);

    reload_profiles(editor);
    editor_new_document(editor);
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
        session_offer_crash_recovery(editor);
#ifdef TARBOEDIT_LINUX_DEFAULTS
        if (editor->window && file_defaults_available() &&
            !g_key_file_get_boolean(preferences_key_file(editor->preferences), "FileDefaults", "Asked", NULL)) {
            g_key_file_set_boolean(preferences_key_file(editor->preferences), "FileDefaults", "Asked", TRUE);
            editor_save_preferences(editor);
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
        file_io_open_file(editor, files[i], FALSE, TEXT_AUTO);
}

/*
 * Handle version output, initialise per-user state, run GTK, and release
 * application resources.
 */
int main(int argc, char **argv)
{
#ifdef G_OS_WIN32
    /* Restrict subsequent default DLL searches before GTK or worker startup.
     * The packaged runtime is beside the executable; Windows DLLs are in System32.
     * This cannot change the loader's initial import resolution before main(). */
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        g_printerr("Could not secure the Windows DLL search path (Windows error %lu).\n",
                   (unsigned long)GetLastError());
        return 125;
    }
#endif
    if (argc == 2 && g_str_equal(argv[1], SEARCH_WORKER_OPTION))
        return search_worker_main();
    if (argc > 1 && g_str_equal(argv[1], COMMAND_HOST_OPTION))
        return command_process_host_main(argc, argv);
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
    editor.preferences = preferences_new(editor.config_dir);
    session_init(&editor);

    editor.schemes = gtk_source_style_scheme_manager_new();
    gtk_source_style_scheme_manager_prepend_search_path(editor.schemes, editor.scheme_dir);
    g_autoptr(GError) temporary_error = NULL;
    editor.generated_profiles = g_dir_make_tmp("tarboedit-profiles-XXXXXX", &temporary_error);
    if (editor.generated_profiles)
        gtk_source_style_scheme_manager_prepend_search_path(editor.schemes, editor.generated_profiles);
    else
        g_warning("Could not prepare language profiles: %s", temporary_error->message);
    GApplicationFlags flags = G_APPLICATION_HANDLES_OPEN;
    if (g_key_file_get_boolean(preferences_key_file(editor.preferences), "General", "AllowMultipleInstances", NULL))
        flags |= G_APPLICATION_NON_UNIQUE;
    editor.application = gtk_application_new("org.tarboedit.TarboEdit", flags);
    festive_register_testing_option(G_APPLICATION(editor.application), &editor.festive_testing);
    g_signal_connect(editor.application, "activate", G_CALLBACK(application_activate), &editor);
    g_signal_connect(editor.application, "open", G_CALLBACK(application_open), &editor);
    int result = g_application_run(G_APPLICATION(editor.application), argc, argv);
    g_object_unref(editor.application);
    remove_mode7(&editor);
    g_clear_object(&editor.languages);
    g_clear_object(&editor.schemes);
    preferences_free(editor.preferences);
    if (editor.generated_profiles) {
        profile_remove_generated(editor.generated_profiles);
        g_rmdir(editor.generated_profiles);
        g_free(editor.generated_profiles);
    }
    session_clear(&editor);
    g_free(editor.search.needle);
    g_free(editor.search.replacement);
    g_free(editor.scheme_dir);
    g_free(editor.language_dir);
    g_free(editor.config_dir);
    return result;
}
