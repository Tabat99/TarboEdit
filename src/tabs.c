/*
 * Document and tab lifecycle: page construction, close confirmation,
 * selection, wrapped-tab layout, status updates and notebook signals.
 */
#include "tabs.h"
#include "tab-layout.h"
#include "appearance.h"
#include "dialog-chrome.h"
#include "easter-egg.h"
#include "editor-toast.h"
#include "file-drop.h"
#include "file-io.h"
#include "folding.h"
#include "language-picker.h"
#include "line-ops.h"
#include "session.h"
#include "spell-check.h"

static void schedule_tab_layout(Editor *editor);
static gboolean tab_context_menu(GtkWidget *tab, GdkEventButton *event, gpointer data);

/*
 * Resolve the document language from its override or filename, then update
 * its colours.
 */
void editor_apply_language(Document *doc)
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
    spell_check_language_changed(doc);
    const char *width = language ? gtk_source_language_get_metadata(language, "tarbo-tab-width") : NULL;
    guint64 tabs = width ? g_ascii_strtoull(width, NULL, 10) : 0;
    gtk_source_view_set_tab_width(doc->view, tabs >= 1 && tabs <= 32 ? tabs : 4);
    gtk_source_view_set_insert_spaces_instead_of_tabs(doc->view, language &&
        g_strcmp0(gtk_source_language_get_metadata(language, "tarbo-indent-style"), "spaces") == 0);
    apply_scheme(doc);
}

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
void tabs_refresh_line_ending(Document *doc)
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
        tabs_refresh_line_ending(doc);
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
    editor_schedule_session_checkpoint(doc->editor);
}

/* Include pending output encoding changes when checking for unsaved work. */
gboolean editor_document_modified(Document *doc)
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
void editor_refresh_document(Document *doc)
{
    Editor *editor = doc->editor;
    g_autofree char *name = doc->file ? g_file_get_basename(doc->file) : g_strdup("Untitled");
    g_autofree char *display = g_filename_display_name(name);
    GtkSourceLanguage *language = gtk_source_buffer_get_language(doc->buffer);
    const char *language_name = language ? gtk_source_language_get_name(language) : NULL;
    const char *modified = editor_document_modified(doc) ? " •" : "";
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
        tabs_refresh_line_ending(doc);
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
    spell_check_refresh(editor);
}

/* Refresh the tab display when the document's modified state changes. */
static void buffer_updated(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer;
    editor_refresh_document(data);
}

/* Update cursor-dependent status after the insert mark moves. */
static void cursor_updated(GObject *buffer, GParamSpec *property, gpointer data)
{
    (void)buffer;
    (void)property;
    refresh_status(data);
}

/* Find the open tab for a GFile so repeated opens reuse the same document. */
Document *editor_find_document(Editor *editor, GFile *file)
{
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
        Document *doc = document_at(editor, i);
        if (doc && doc->file && g_file_equal(doc->file, file))
            return doc;
    }
    return NULL;
}

/* Verify a retained page still belongs to an active window. */
gboolean tabs_page_is_open(Editor *editor, GtkWidget *page)
{
    return editor->window && !gtk_widget_in_destruction(editor->window) &&
        editor->notebook && page && !gtk_widget_in_destruction(page) &&
        gtk_notebook_page_num(editor->notebook, page) >= 0;
}

/* Make the document current and give its editor keyboard focus. */
void editor_select_document(Document *doc)
{
    Editor *editor = doc->editor;
    gtk_notebook_set_current_page(editor->notebook, gtk_notebook_page_num(editor->notebook, doc->page));
    if (doc->tab && gtk_widget_get_parent(GTK_WIDGET(doc->tab)))
        gtk_flow_box_select_child(editor->tab_strip, doc->tab);
    gtk_widget_grab_focus(GTK_WIDGET(doc->view));
}

/*
 * Ask whether to save or discard unsaved changes before allowing a tab to
 * close.
 */
gboolean tabs_confirm_close(Document *doc)
{
    if (!doc)
        return FALSE;
    Editor *editor = doc->editor;
    g_autoptr(GtkWidget) page = g_object_ref(doc->page);
    if (!tabs_page_is_open(editor, page))
        return FALSE;
    if (!editor_document_modified(doc))
        return TRUE;
    editor_select_document(doc);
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
    if (!tabs_page_is_open(editor, page))
        return FALSE;
    return answer == GTK_RESPONSE_REJECT ||
        (answer == GTK_RESPONSE_ACCEPT && file_io_save_document(doc, FALSE));
}

/* Remove a tab after its close has been approved. */
static void remove_document(Document *doc)
{
    Editor *editor = doc->editor;
    session_remember_closed_tab(doc);
    gtk_widget_destroy(doc->page);
    editor_schedule_session_checkpoint(editor);
    if (editor->window && !gtk_widget_in_destruction(editor->window) &&
        !gtk_notebook_get_n_pages(editor->notebook))
        editor_new_document(editor);
}

/* Ask about unsaved edits before removing one tab. */
void tabs_close_document(Document *doc)
{
    Editor *editor = doc->editor;
    g_autoptr(GtkWidget) page = g_object_ref(doc->page);
    if (tabs_confirm_close(doc) && tabs_page_is_open(editor, page))
        remove_document(doc);
}

/* Confirm the selected tabs before removing any of them. */
void tabs_close_group(Editor *editor, const char *command)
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
        if (index >= 0 && !tabs_confirm_close(document_at(editor, index)))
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
    tabs_close_document(data);
}

/* Activate a document from the tab strip with the mouse or keyboard. */
static void tab_activated(GtkFlowBox *strip, GtkFlowBoxChild *tab, gpointer data)
{
    (void)strip;
    (void)data;
    Document *doc = g_object_get_data(G_OBJECT(tab), "document");
    if (doc)
        editor_select_document(doc);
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

/* Stop document callbacks before the page releases its child widgets. */
static void document_page_destroyed(GtkWidget *page, gpointer data)
{
    (void)page;
    Document *doc = data;
    spell_check_detach(doc);
    /* A clipboard or search operation can keep the buffer alive after the page. */
    if (doc->buffer)
        g_signal_handlers_disconnect_by_data(doc->buffer, doc);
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
    file_io_stop_monitoring(doc);
}

/* Release per-document allocations and cancel any delayed line-ending scan. */
static void document_free(gpointer data)
{
    Document *doc = data;
    document_page_destroyed(NULL, doc);
    g_clear_object(&doc->buffer);
    g_clear_object(&doc->scheme_css);
    g_clear_object(&doc->file);
    g_free(doc->revision);
    g_free(doc->language);
    g_free(doc);
}

/* Build and register a blank source view and its tab controls. */
Document *editor_new_document(Editor *editor)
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
    file_io_connect_notice(doc);
    gtk_box_pack_start(GTK_BOX(doc->page), GTK_WIDGET(doc->file_notice), FALSE, FALSE, 0);
    g_object_set_data_full(G_OBJECT(doc->page), "document", doc, document_free);
    g_signal_connect(doc->page, "destroy", G_CALLBACK(document_page_destroyed), doc);
    doc->view = GTK_SOURCE_VIEW(gtk_source_view_new());
    doc->buffer = g_object_ref(GTK_SOURCE_BUFFER(gtk_text_view_get_buffer(GTK_TEXT_VIEW(doc->view))));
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
    appearance_attach_document_zoom(doc);
    file_drop_attach_view(doc);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(scroll), "tarbo-document-scroll");
    doc->scheme_css = gtk_css_provider_new();
    GtkWidget *edge_widgets[] = {view, scroll,
        gtk_scrolled_window_get_vscrollbar(GTK_SCROLLED_WINDOW(scroll)),
        gtk_scrolled_window_get_hscrollbar(GTK_SCROLLED_WINDOW(scroll))};
    /* The resolved per-document colours take precedence over toolkit theme
     * defaults, while still allowing GTK user styles to override them. */
    for (guint i = 0; i < G_N_ELEMENTS(edge_widgets); ++i)
        gtk_style_context_add_provider(gtk_widget_get_style_context(edge_widgets[i]),
            GTK_STYLE_PROVIDER(doc->scheme_css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_box_pack_start(GTK_BOX(doc->page), scroll, TRUE, TRUE, 0);
    spell_check_attach(doc, gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll)));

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
    editor_select_document(doc);
    editor_refresh_document(doc);
    editor_schedule_session_checkpoint(editor);
    return doc;
}

/*
 * Check whether a blank untitled tab can be reused without discarding undo
 * history.
 */
gboolean editor_is_pristine_blank(Document *doc)
{
    if (!doc || doc->file)
        return FALSE;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    return !editor_document_modified(doc) && gtk_text_buffer_get_char_count(buffer) == 0 &&
        !gtk_source_buffer_can_redo(doc->buffer) && !gtk_source_buffer_can_undo(doc->buffer);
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
        editor_show_error(doc->editor, "Could not open the containing folder", error->message);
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
    TabLayout dimensions = tab_layout_calculate(count, width, height, minimum, row_height, column_gap, row_gap);
    guint columns = dimensions.columns;
    guint previous_columns = gtk_flow_box_get_min_children_per_line(editor->tab_strip);
    if (columns > previous_columns)
        gtk_flow_box_set_max_children_per_line(editor->tab_strip, columns);
    if (columns != previous_columns)
        gtk_flow_box_set_min_children_per_line(editor->tab_strip, columns);
    if (columns < previous_columns)
        gtk_flow_box_set_max_children_per_line(editor->tab_strip, columns);

    guint rows = dimensions.rows;
    guint fit = dimensions.visible_rows;
    /* A vertical scrollbar's theme minimum can make a single tab row taller. */
    GtkPolicyType vertical = rows > fit ? GTK_POLICY_AUTOMATIC : GTK_POLICY_EXTERNAL;
    GtkPolicyType current_vertical;
    gtk_scrolled_window_get_policy(editor->tab_scroll, NULL, &current_vertical);
    if (vertical != current_vertical)
        gtk_scrolled_window_set_policy(editor->tab_scroll, GTK_POLICY_EXTERNAL, vertical);
    int shown_height = dimensions.shown_height;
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
    spell_check_refresh(editor);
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
        editor_refresh_document(doc);
    editor_schedule_session_checkpoint(editor);
}

/* Synchronize the strip order after the notebook moves a page. */
static void page_reordered(GtkNotebook *notebook, GtkWidget *page, guint index, gpointer data)
{
    Editor *editor = data;
    if (editor->window && !gtk_widget_in_destruction(editor->window))
        gtk_flow_box_invalidate_sort(editor->tab_strip);
    page_switched(notebook, page, index, editor);
}

/* Build the wrapped tab strip and the editor frame in the main window. */
void tabs_build_area(Editor *editor, GtkWidget *layout)
{
    editor->notebook = GTK_NOTEBOOK(gtk_notebook_new());
    gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(editor->notebook)), "tarbo-tabs");
    gtk_notebook_set_show_tabs(editor->notebook, FALSE);
    gtk_notebook_set_show_border(editor->notebook, FALSE);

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
    GtkWidget *tab_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_box_pack_start(GTK_BOX(tab_bar), GTK_WIDGET(editor->tab_scroll), TRUE, TRUE, 0);
    /* Keep New outside the scrolling/wrapping tabs so it is always available. */
    GtkWidget *new_tab = gtk_button_new_with_label("+");
    gtk_style_context_add_class(gtk_widget_get_style_context(new_tab), "tarbo-new-tab");
    gtk_widget_set_valign(new_tab, GTK_ALIGN_START);
    gtk_widget_set_tooltip_text(new_tab, "New tab (Ctrl+N)");
    atk_object_set_name(gtk_widget_get_accessible(new_tab), "New tab");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(new_tab), "win.new");
    gtk_box_pack_end(GTK_BOX(tab_bar), new_tab, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(layout), tab_bar, FALSE, FALSE, 0);
    g_signal_connect(editor->tab_strip, "child-activated", G_CALLBACK(tab_activated), editor);
    g_signal_connect(editor->window, "size-allocate", G_CALLBACK(tab_area_resized), editor);
    g_signal_connect(editor->tab_scroll, "size-allocate", G_CALLBACK(tab_area_resized), editor);
    /* Own the outer outline instead of relying on the GTK theme's notebook
     * frame. The wrapper includes every document's gutter and scrollbars. */
    GtkWidget *editor_frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(editor_frame), "tarbo-editor-frame");
    GtkWidget *overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(overlay), GTK_WIDGET(editor->notebook));
    easter_egg_attach(editor, GTK_OVERLAY(overlay));
    editor_toast_attach(GTK_OVERLAY(overlay));
    gtk_box_pack_start(GTK_BOX(editor_frame), overlay, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(layout), editor_frame, TRUE, TRUE, 0);
    g_signal_connect_after(editor->notebook, "switch-page", G_CALLBACK(page_switched), editor);
    g_signal_connect_after(editor->notebook, "page-reordered", G_CALLBACK(page_reordered), editor);
    const char *tab_signals[] = {"switch-page", "page-reordered", "page-added", "page-removed"};
    for (guint i = 0; i < G_N_ELEMENTS(tab_signals); ++i)
        g_signal_connect_after(editor->notebook, tab_signals[i], G_CALLBACK(update_tab_actions), editor);
}

/* Release tab-strip state and cancel any pending layout on window teardown. */
void tabs_clear_window(Editor *editor)
{
    if (editor->tab_layout_idle) {
        g_source_remove(editor->tab_layout_idle);
        editor->tab_layout_idle = 0;
    }
    editor->tab_scroll = NULL;
    editor->tab_strip = NULL;
    editor->notebook = NULL;
    editor->tab_fullscreen_requested = FALSE;
}
