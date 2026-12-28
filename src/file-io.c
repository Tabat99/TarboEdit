/*
 * Document file operations: cancellable reads, protected saves, encoding
 * selection, external-change monitoring and recent-file history.
 */
#include "file-io.h"
#include "dialog-chrome.h"
#include "tabs.h"
#include "session.h"
#include "bulk-edit-buffer.h"

/* Capture the destination revision before asking permission to overwrite it. */
static gboolean confirm_save_target(Editor *editor, GFile *file, char **revision, gboolean *create)
{
    g_autoptr(GError) error = NULL;
    *revision = textfile_revision(file, NULL, &error);
    if (!*revision) {
        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
            *create = TRUE;
            return TRUE;
        }
        editor_show_error(editor, "Could not verify destination", error->message);
        return FALSE;
    }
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

/*
 * Write the buffer in its original encoding, using a chooser when a new path
 * is needed.
 */
static gboolean save_document_to(Document *doc, gboolean save_as, gboolean copy)
{
    Editor *editor = doc->editor;
    g_autoptr(GtkWidget) save_page = g_object_ref(doc->page);
    if (!tabs_page_is_open(editor, save_page))
        return FALSE;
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
        if (!accepted || !target || !tabs_page_is_open(editor, save_page))
            return FALSE;
    }

    gboolean same_file = doc->file && g_file_equal(doc->file, target);
    if (same_file && (doc->external_change || copy || !textfile_revision_valid(doc->revision))) {
        editor_show_error(editor, "Choose a different path",
                   "The original file cannot be safely overwritten. Use Save As to keep your edits.");
        return FALSE;
    }
    Document *existing = editor_find_document(editor, target);
    if (existing && existing != doc) {
        editor_show_error(editor, "Could not save document", "That file is already open in another tab.");
        return FALSE;
    }

    g_autofree char *expected_revision = NULL;
    gboolean create = FALSE;
    if (chose_target) {
        g_autoptr(GtkWidget) page = g_object_ref(doc->page);
        if (!confirm_save_target(editor, target, &expected_revision, &create) ||
            !tabs_page_is_open(editor, page))
            return FALSE;
        if (same_file && (create || g_strcmp0(expected_revision, doc->revision) != 0)) {
            editor_show_error(editor, "The file changed on disk",
                       "Use Save As to save your edits to a different file.");
            return FALSE;
        }
        existing = editor_find_document(editor, target);
        if (existing && existing != doc) {
            editor_show_error(editor, "Could not save document", "That file is already open in another tab.");
            return FALSE;
        }
    }

    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    if ((gsize)gtk_text_buffer_get_char_count(buffer) > TEXTFILE_LIMIT) {
        editor_show_error(editor, "Could not save document",
                   "The document exceeds the 32 MiB decoded-text limit. Split it before saving.");
        return FALSE;
    }
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = bulk_buffer_snapshot(&start, &end, TEXTFILE_LIMIT);
    if (!text) {
        editor_show_error(editor, "Could not save document",
                   "The document exceeds the 32 MiB decoded-text limit. Split it before saving.");
        return FALSE;
    }
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) bytes = textfile_encode_document(text, doc->encoding, &error);
    char *revision = NULL;
    if (bytes) {
        gsize length;
        const char *data = g_bytes_get_data(bytes, &length);
        if (textfile_write(target, data, length, chose_target ? expected_revision : doc->revision,
                              create, &revision, &error)) {
            if (copy) {
                g_free(revision);
                return TRUE;
            }
            g_set_object(&doc->file, target);
            g_free(doc->revision);
            doc->revision = revision;
            doc->disk_encoding = doc->encoding;
            file_io_watch_document(doc);
            editor_apply_language(doc);
            gtk_text_buffer_set_modified(buffer, FALSE);
            editor_refresh_document(doc);
            editor_schedule_session_checkpoint(editor);
            return TRUE;
        }
    }

    const char *detail = error->message;
    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_EXISTS) && create)
        detail = "A file appeared at that location. Choose another filename or run Save As again.";
    else if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG))
        detail = "The file changed on disk. Use Save As to save your edits to a different file.";
    editor_show_error(editor, "Could not save document", detail);
    return FALSE;
}

/* Save the active document and update its file association if necessary. */
gboolean file_io_save_document(Document *doc, gboolean save_as)
{
    return save_document_to(doc, save_as, FALSE);
}

typedef struct {
    gsize limit;
    TextEncoding requested;
    TextEncoding encoding;
    char *text;
    char *revision;
} FileRead;

/* Release worker-owned text and revision data after completion or cancellation. */
static void free_file_read(gpointer data)
{
    FileRead *read = data;
    g_free(read->text);
    g_free(read->revision);
    g_free(read);
}

/* Perform file I/O and decoding outside the GTK main thread. */
static void read_file_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    FileRead *read = data;
    g_autoptr(GError) error = NULL;
    read->text = textfile_read(G_FILE(source), read->limit, read->requested, &read->encoding,
                                &read->revision, cancel, &error);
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
char *file_io_read_with_cancel(Editor *editor, GFile *file, gsize limit,
                                   TextEncoding requested, TextEncoding *encoding, char **revision, GError **error)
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
    if (revision)
        *revision = g_steal_pointer(&read->revision);
    return g_steal_pointer(&read->text);
}

static gboolean check_document_file(gpointer data);

typedef struct {
    GWeakRef page;
    GCancellable *cancel;
} FileCheck;

/* Hash the current file on a worker so even timestamp-preserving changes are detected. */
static void check_file_revision_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    (void)data;
    g_autoptr(GError) error = NULL;
    char *revision = textfile_revision(G_FILE(source), cancel, &error);
    if (revision)
        g_task_return_pointer(task, revision, g_free);
    else
        g_task_return_error(task, g_steal_pointer(&error));
}

/* Compare the completed revision with the opened snapshot on the GTK thread. */
static void file_checked(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    FileCheck *check = data;
    g_autoptr(GError) error = NULL;
    g_autofree char *revision = g_task_propagate_pointer(G_TASK(result), &error);
    g_autoptr(GtkWidget) page = g_weak_ref_get(&check->page);
    Document *doc = page ? g_object_get_data(G_OBJECT(page), "document") : NULL;
    if (doc && doc->file_check == check->cancel) {
        g_clear_object(&doc->file_check);
        gboolean superseded = doc->file_check_pending;
        doc->file_check_pending = FALSE;
        if (superseded && !doc->file_check_timeout)
            doc->file_check_timeout = g_timeout_add(250, check_document_file, doc);
        gboolean missing = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
        gboolean unverifiable = !revision || !textfile_revision_valid(doc->revision);
        if (!superseded && (missing || unverifiable || g_strcmp0(revision, doc->revision) != 0)) {
            doc->external_change = TRUE;
            gtk_label_set_text(doc->file_notice_text, missing ?
                "This file is no longer at its original path." : unverifiable ?
                "The file revision could not be verified. Use Save As to keep your edits." :
                "This file changed on disk.");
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
    if (doc->file_check) {
        doc->file_check_pending = TRUE;
        return G_SOURCE_REMOVE;
    }
    doc->file_check_pending = FALSE;
    if (!doc->file)
        return G_SOURCE_REMOVE;
    doc->file_check = g_cancellable_new();
    FileCheck *check = g_new0(FileCheck, 1);
    g_weak_ref_init(&check->page, doc->page);
    check->cancel = g_object_ref(doc->file_check);
    g_autoptr(GTask) task = g_task_new(doc->file, check->cancel, file_checked, check);
    g_task_run_in_thread(task, check_file_revision_worker);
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
    if (doc->file_check)
        doc->file_check_pending = TRUE;
    if (doc->file_check_timeout)
        g_source_remove(doc->file_check_timeout);
    doc->file_check_timeout = g_timeout_add(250, check_document_file, doc);
}

/* Cancel all outstanding revision checks and disconnect the monitor. */
void file_io_stop_monitoring(Document *doc)
{
    if (doc->file_check_timeout) {
        g_source_remove(doc->file_check_timeout);
        doc->file_check_timeout = 0;
    }
    if (doc->file_check)
        g_cancellable_cancel(doc->file_check);
    g_clear_object(&doc->file_check);
    doc->file_check_pending = FALSE;
    if (doc->monitor) {
        g_signal_handlers_disconnect_by_data(doc->monitor, doc);
        g_file_monitor_cancel(doc->monitor);
        g_clear_object(&doc->monitor);
    }
}

/* Follow the path of the saved revision, including after Save As or Reload. */
void file_io_watch_document(Document *doc)
{
    file_io_stop_monitoring(doc);
    doc->external_change = FALSE;
    gtk_widget_hide(GTK_WIDGET(doc->file_notice));
    if (!doc->file)
        return;
    if (!textfile_revision_valid(doc->revision)) {
        doc->external_change = TRUE;
        gtk_label_set_text(doc->file_notice_text,
            "The original file revision could not be verified. Use Save As to keep your edits.");
        gtk_info_bar_set_response_sensitive(doc->file_notice, GTK_RESPONSE_ACCEPT, TRUE);
        gtk_widget_show(GTK_WIDGET(doc->file_notice));
    }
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
    if (editor_document_modified(doc)) {
        GtkWidget *dialog = gtk_message_dialog_new(window(editor), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Reload and discard unsaved edits?");
        style_dialog(dialog);
        gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL, "_Reload", GTK_RESPONSE_ACCEPT, NULL);
        gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
        int answer = gtk_dialog_run(GTK_DIALOG(dialog));
        gtk_widget_destroy(dialog);
        if (answer != GTK_RESPONSE_ACCEPT || !tabs_page_is_open(editor, page))
            return;
    }
    g_autoptr(GError) error = NULL;
    g_autofree char *revision = NULL;
    TextEncoding encoding;
    g_autofree char *text = file_io_read_with_cancel(editor, file, TEXTFILE_LIMIT, requested, &encoding, &revision, &error);
    if (!tabs_page_is_open(editor, page) ||
        (!doc->file || !g_file_equal(file, doc->file)) || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;
    if (!text) {
        editor_show_error(editor, "Could not reload file", error->message);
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
    g_free(doc->revision);
    doc->revision = g_steal_pointer(&revision);
    doc->encoding = encoding;
    doc->disk_encoding = encoding;
    file_io_watch_document(doc);
    editor_refresh_document(doc);
    editor_schedule_session_checkpoint(editor);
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
void file_io_change_document_encoding(Document *doc, gboolean reopen)
{
    Editor *editor = doc->editor;
    if (reopen && !doc->file) {
        editor_show_error(editor, "No file to reopen", "Save the tab before reopening it with an encoding.");
        return;
    }
    g_autoptr(GtkWidget) page = g_object_ref(doc->page);
    TextEncoding chosen;
    if (!choose_encoding(editor, reopen ? "Reopen with Encoding" : "Convert Encoding",
            reopen ? "Read the file again using the selected encoding." :
                     "Write the document in the selected encoding the next time it is saved.",
            reopen ? doc->disk_encoding : doc->encoding, &chosen) ||
        !tabs_page_is_open(editor, page))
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
    g_autoptr(GBytes) encoded = textfile_encode_document(text, chosen, &error);
    if (!encoded) {
        editor_show_error(editor, "Could not convert encoding", error->message);
        return;
    }
    doc->encoding = chosen;
    editor_refresh_document(doc);
    editor_schedule_session_checkpoint(editor);
}

/* Connect the document's file-change notice to its private handler. */
void file_io_connect_notice(Document *doc)
{
    g_signal_connect(doc->file_notice, "response", G_CALLBACK(reload_file_notice), doc);
}

/* Rebuild the Recent submenu using separate sections for the history and
 * its clear command. Only actual file rows receive a right-click action. */
static void refresh_recent_file_menu(Editor *editor)
{
    g_autoptr(GPtrArray) files = preferences_recent_files(editor->preferences);
    g_autoptr(GMenu) history = g_menu_new();
    for (guint i = 0; i < files->len; ++i) {
        const char *uri = files->pdata[i];
        g_autoptr(GFile) file = g_file_new_for_uri(uri);
        g_autofree char *name = g_file_get_parse_name(file);
        g_auto(GStrv) parts = g_strsplit(name, "_", -1);
        g_autofree char *label = g_strjoinv("__", parts);
        g_autoptr(GMenuItem) item = g_menu_item_new(label, NULL);
        g_menu_item_set_action_and_target(item, "win.open-recent", "s", uri);
        g_menu_item_set_attribute(item, "tarbo-context-action", "s", "win.remove-recent");
        g_menu_item_set_attribute(item, "tarbo-context-label", "s", "Clear from history");
        g_menu_append_item(history, item);
    }
    if (!files->len)
        g_menu_append(history, "No recent files", NULL);

    g_autoptr(GMenu) commands = g_menu_new();
    g_menu_append(commands, "Clear history", "win.clear-recent");
    g_menu_remove_all(editor->recent_files);
    g_menu_append_section(editor->recent_files, NULL, G_MENU_MODEL(history));
    g_menu_append_section(editor->recent_files, NULL, G_MENU_MODEL(commands));
    GAction *clear = g_action_map_lookup_action(G_ACTION_MAP(editor->window), "clear-recent");
    g_simple_action_set_enabled(G_SIMPLE_ACTION(clear), files->len > 0);
}

/* Apply and persist the history change before rebuilding the menu. */
static void change_recent_history(Editor *editor, PreferencesRecentOperation operation, const char *uri)
{
    g_autoptr(GError) error = NULL;
    if (!preferences_update_recent(editor->preferences, operation, uri, &error)) {
        editor_show_error(editor, "Could not save recent file history", error->message);
        return;
    }
    refresh_recent_file_menu(editor);
}

static void remember_recent_file(Editor *editor, GFile *file)
{
    g_autofree char *uri = g_file_get_uri(file);
    change_recent_history(editor, PREFERENCES_RECENT_ADD, uri);
}

/* Right-click removal changes only the history list, without confirmation. */
static void remove_recent_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    change_recent_history(data, PREFERENCES_RECENT_REMOVE, g_variant_get_string(parameter, NULL));
}

/* Clearing all history is deliberate and defaults to Cancel. */
static void clear_recent_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action; (void)parameter;
    Editor *editor = data;
    GtkWidget *dialog = gtk_message_dialog_new(window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_NONE, "Clear all recent file history?");
    style_dialog(dialog);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
        "This removes all entries from the Recent menu. Your files and open tabs will not be deleted or changed.");
    gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL,
                           "Clear history", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
    int response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    if (response == GTK_RESPONSE_ACCEPT && editor->window)
        change_recent_history(editor, PREFERENCES_RECENT_CLEAR, NULL);
}

/*
 * Reuse an existing tab or load the file into a clean or newly created
 * document.
 */
void file_io_open_file(Editor *editor, GFile *file, gboolean new_tab, TextEncoding requested)
{
    if (!editor->window || gtk_widget_in_destruction(editor->window))
        return;
    Document *doc = editor_find_document(editor, file);
    if (doc) {
        editor_select_document(doc);
        remember_recent_file(editor, file);
        return;
    }

    g_autoptr(GError) error = NULL;
    g_autofree char *revision = NULL;
    TextEncoding encoding;
    g_autofree char *text = file_io_read_with_cancel(editor, file, TEXTFILE_LIMIT, requested, &encoding, &revision, &error);
    if (!editor->window || gtk_widget_in_destruction(editor->window) ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;
    if (!text && requested == TEXT_AUTO &&
        (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA) || error->domain == G_CONVERT_ERROR)) {
        TextEncoding chosen;
        g_autofree char *name = g_file_get_parse_name(file);
        g_autofree char *detail = g_strdup_printf("%s could not be decoded automatically. Choose its encoding.", name);
        if (choose_encoding(editor, "Open with Encoding", detail, TEXT_WINDOWS_1252, &chosen) && editor->window)
            file_io_open_file(editor, file, new_tab, chosen);
        return;
    }
    if (!text) {
        g_autofree char *name = g_file_get_parse_name(file);
        g_autofree char *title = g_strdup_printf("Could not open %s", name);
        editor_show_error(editor, title, error->message);
        return;
    }

    /*
     * The read dialog runs a nested GTK loop, so the file may have acquired a
     * tab while the worker was reading.
     */
    doc = editor_find_document(editor, file);
    if (doc) {
        editor_select_document(doc);
        remember_recent_file(editor, file);
        return;
    }
    doc = current_document(editor);
    if (new_tab || !editor_is_pristine_blank(doc))
        doc = editor_new_document(editor);

    doc->file = g_object_ref(file);
    doc->revision = g_steal_pointer(&revision);
    doc->encoding = encoding;
    doc->disk_encoding = encoding;
    file_io_watch_document(doc);
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    gtk_source_buffer_begin_not_undoable_action(doc->buffer);
    gtk_text_buffer_set_text(buffer, text, -1);
    gtk_source_buffer_end_not_undoable_action(doc->buffer);
    gtk_text_buffer_set_modified(buffer, FALSE);
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(buffer, &start);
    gtk_text_buffer_place_cursor(buffer, &start);
    editor_apply_language(doc);
    editor_refresh_document(doc);
    remember_recent_file(editor, file);
}

/* Open the file URI carried by the selected Recent menu entry. */
static void open_recent_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action;
    g_autoptr(GFile) file = g_file_new_for_uri(g_variant_get_string(parameter, NULL));
    file_io_open_file(data, file, FALSE, TEXT_AUTO);
}

/* Let the user select one or more files and open each selected item. */
void file_io_choose_files(Editor *editor)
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
    for (GSList *item = files; editor->window && item; item = item->next)
        file_io_open_file(editor, item->data, FALSE, TEXT_AUTO);
    g_slist_free_full(files, g_object_unref);
}

/* Initialise recent-file history and bind its window action. */
void file_io_init_recent_menu(Editor *editor)
{
    editor->recent_files = g_menu_new();
    const GActionEntry actions[] = {
        {.name = "open-recent", .activate = open_recent_action, .parameter_type = "s"},
        {.name = "remove-recent", .activate = remove_recent_action, .parameter_type = "s"},
        {.name = "clear-recent", .activate = clear_recent_action}
    };
    g_action_map_add_action_entries(G_ACTION_MAP(editor->window), actions, G_N_ELEMENTS(actions), editor);
    refresh_recent_file_menu(editor);
}
