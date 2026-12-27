/*
 * Session and crash-recovery coordination, including tab snapshots, the
 * checkpoint worker, restoration and the closed-tab history.
 */
#include "session.h"
#include "session-storage.h"
#include "dialog-chrome.h"
#include "file-io.h"
#include "tabs.h"
#include "language-picker.h"
#include "bulk-edit-buffer.h"
#include <glib/gstdio.h>
#include <errno.h>
#include <string.h>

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
    if (!remaining || !editor_document_modified(doc))
        return NULL;
    if ((gsize)gtk_text_buffer_get_char_count(buffer) > MIN(TEXTFILE_LIMIT, *remaining)) {
        g_key_file_set_boolean(session, "Session", "OmittedEdits", TRUE);
        return NULL;
    }

    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = bulk_buffer_snapshot(&start, &end, MIN(TEXTFILE_LIMIT, *remaining));
    if (!text) {
        g_key_file_set_boolean(session, "Session", "OmittedEdits", TRUE);
        return NULL;
    }
    *remaining -= strlen(text);
    if (textfile_revision_valid(doc->revision))
        g_key_file_set_string(session, group, "Revision", doc->revision);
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
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
        Document *doc = document_at(editor, i);
        if (!doc || (!doc->file && (!edits || editor_is_pristine_blank(doc))))
            continue;
        if (count >= SESSION_TAB_LIMIT) {
            g_key_file_set_boolean(session, "Session", "OmittedTabs", TRUE);
            if (edits && editor_document_modified(doc))
                g_key_file_set_boolean(session, "Session", "OmittedEdits", TRUE);
            continue;
        }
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

/* Save the tab metadata for Restore Previous Session on normal exit. */
static gboolean write_session(Editor *editor, const char *name)
{
    g_autoptr(GKeyFile) session = snapshot_session(editor, NULL);
    g_autofree char *path = g_build_filename(editor->config_dir, name, NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GError) error = NULL;
    if (session_storage_save(session, file, NULL, &error))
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
        char *text = g_ptr_array_index(write->edits, i);
        if (text) {
            g_autofree char *group = g_strdup_printf("Tab %u", i);
            g_key_file_set_string(write->session, group, "Edits", text);
            /* The key file now owns the encoded copy; release the raw snapshot. */
            g_free(text);
            g_ptr_array_index(write->edits, i) = NULL;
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
    if (!session_storage_save(write->session, file, cancel, &error))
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
    if (g_rename(write->stage, path) == 0) {
        if (!g_key_file_get_boolean(write->session, "Session", "OmittedEdits", NULL) &&
            !g_key_file_get_boolean(write->session, "Session", "OmittedTabs", NULL))
            remove_recovered_checkpoint(editor);
    } else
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
void editor_schedule_session_checkpoint(Editor *editor)
{
    if (editor->window && !gtk_widget_in_destruction(editor->window) &&
        editor->session_ready && !editor->restoring_session && !editor->session_checkpoint)
        editor->session_checkpoint = g_timeout_add_seconds(3, checkpoint_session, editor);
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
    Document *doc = file ? editor_find_document(editor, file) : NULL;
    if (edits && strlen(edits) <= TEXTFILE_LIMIT && g_utf8_validate(edits, -1, NULL)) {
        /* A conflicting live tab keeps its edits. Recover the snapshot as untitled. */
        gboolean conflict = doc != NULL;
        doc = current_document(editor);
        if (!editor_is_pristine_blank(doc))
            doc = editor_new_document(editor);
        if (file && !conflict) {
            doc->file = g_object_ref(file);
            doc->revision = g_key_file_get_string(session, group, "Revision", NULL);
            /* Legacy checkpoints have only an ETag; never trust it for overwrite. */
            if (!textfile_revision_valid(doc->revision))
                g_clear_pointer(&doc->revision, g_free);
            file_io_watch_document(doc);
            if (!doc->revision) {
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
        file_io_open_file(editor, file, FALSE, disk_encoding);
        if (!editor->window)
            return NULL;
        doc = editor_find_document(editor, file);
    }
    if (!doc)
        return NULL;

    editor_apply_language(doc);
    g_autofree char *language = g_key_file_get_string(session, group, "Language", NULL);
    if (language && language_picker_name(editor->languages, language)) {
        g_free(doc->language);
        doc->language = g_steal_pointer(&language);
        editor_apply_language(doc);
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
    editor_select_document(doc);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(doc->view),
        gtk_text_buffer_get_insert(buffer), 0.1, FALSE, 0, 0);
    editor_refresh_document(doc);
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
        editor_select_document(g_object_get_data(G_OBJECT(selected), "document"));
    editor->restoring_session = FALSE;
    editor_schedule_session_checkpoint(editor);
}

/* Present a crash checkpoint before any new edits can replace it. */
void session_offer_crash_recovery(Editor *editor)
{
    g_autofree char *name = session_storage_find_abandoned(editor->config_dir, editor->recovery_name);
    g_autoptr(GKeyFile) session = name ? session_storage_read(editor->config_dir, name) : NULL;
    if (session && g_key_file_get_integer(session, "Session", "Count", NULL) > 0) {
        GtkWidget *dialog = gtk_message_dialog_new(window(editor), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "Restore the previous working session?");
        style_dialog(dialog);
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s",
            g_key_file_get_boolean(session, "Session", "OmittedEdits", NULL) ?
              "The last checkpoint exceeded the text or tab recovery limits. Some unsaved text could not be kept." :
              g_key_file_get_boolean(session, "Session", "OmittedTabs", NULL) ?
              "The last checkpoint exceeded the tab limit. Some tabs could not be kept." :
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
        editor_schedule_session_checkpoint(editor);
}

/* Remember saved tabs in a bounded stack for the current run. */
void session_remember_closed_tab(Document *doc)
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
void session_reopen_closed_tab(Editor *editor)
{
    g_autoptr(GKeyFile) tab = g_queue_pop_head(&editor->closed_tabs);
    if (!tab) {
        editor_show_error(editor, "No closed tab to reopen", "Only tabs backed by a file can be reopened.");
        return;
    }
    if (!restore_tab(editor, tab, "Tab", FALSE))
        g_queue_push_head(&editor->closed_tabs, g_steal_pointer(&tab));
}

/* Initialise the instance name before GTK starts. */
void session_init(Editor *editor)
{
    editor->recovery_name = session_storage_instance_name();
}

/* Stop delayed checkpoints before closing the window. */
void session_stop_timer(Editor *editor)
{
    if (editor->session_checkpoint) {
        g_source_remove(editor->session_checkpoint);
        editor->session_checkpoint = 0;
    }
}

/* Cancel a pending worker so it cannot publish after window destruction. */
static void session_cancel_writer(Editor *editor)
{
    if (editor->session_write)
        g_cancellable_cancel(editor->session_write);
    g_clear_object(&editor->session_write);
}

/* Stop all checkpoint activity before an editor window is detached. */
void session_detach_window(Editor *editor)
{
    editor->session_ready = FALSE;
    session_stop_timer(editor);
    session_cancel_writer(editor);
}

/* Save the normal-exit session and remove checkpoints only on success. */
void session_finish_window(Editor *editor)
{
    /* Restoring the active tab may have queued another checkpoint. */
    session_stop_timer(editor);
    session_cancel_writer(editor);
    if (write_session(editor, PREVIOUS_SESSION) && editor->session_ready) {
        g_autofree char *path = g_build_filename(editor->config_dir, editor->recovery_name, NULL);
        g_unlink(path);
        remove_recovered_checkpoint(editor);
    }
    editor->session_ready = FALSE;
}

/* Restore the session recorded on the previous normal exit. */
void session_restore_previous(Editor *editor)
{
    if (!editor->restoring_session) {
        g_autoptr(GKeyFile) session = session_storage_read(editor->config_dir, PREVIOUS_SESSION);
        if (session) {
            if (g_key_file_get_boolean(session, "Session", "OmittedTabs", NULL))
                editor_show_error(editor, "Incomplete previous session",
                           "The previous session exceeded 256 tabs. Only the recorded tabs will be restored.");
            if (editor->window)
                restore_session(editor, session, FALSE);
        } else
            editor_show_error(editor, "No previous session", "TarboEdit saves a session when the window closes normally.");
    }
}

/* Release session-owned state after the application exits. */
void session_clear(Editor *editor)
{
    session_detach_window(editor);
    g_clear_pointer(&editor->recovery_name, g_free);
    g_clear_pointer(&editor->recovered_name, g_free);
    g_queue_clear_full(&editor->closed_tabs, (GDestroyNotify)g_key_file_unref);
}
