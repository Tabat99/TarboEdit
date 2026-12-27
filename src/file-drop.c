/* URI drag-and-drop: open files or insert their text as an undoable edit. */
#include "file-drop.h"
#include "dialog-chrome.h"
#include "file-io.h"
#include "tabs.h"
#include "bulk-edit.h"
#include "bulk-edit-buffer.h"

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
        g_autofree char *text = file_io_read_with_cancel(editor, file, TEXTFILE_LIMIT - combined->len, TEXT_AUTO, &encoding, NULL, &error);
        if (!editor->window || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            return NULL;
        if (!text) {
            g_autofree char *name = g_file_get_parse_name(file);
            g_autofree char *title = g_strdup_printf("Could not read %s", name);
            editor_show_error(editor, title, error->message);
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
        file_io_open_file(editor, file, new_tab, TEXT_AUTO);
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
    if (!doc || editor_is_pristine_blank(doc)) {
        open_dropped_files(editor, uris, FALSE);
        return;
    }

    /*
     * Keep the original page alive across the modal dialogs, then check that
     * it still belongs to the notebook before editing it.
     */
    g_autoptr(GtkWidget) page = g_object_ref(doc->page);
    int action = ask_drop_action(editor, doc, g_strv_length(uris));
    if (!tabs_page_is_open(editor, page))
        return;
    if (action == DROP_OPEN_NEW_TAB) {
        open_dropped_files(editor, uris, TRUE);
        return;
    }
    if (action < DROP_REPLACE || action > DROP_AT_BOTTOM)
        return;

    g_autoptr(GString) text = read_dropped_text(editor, uris);
    if (!text || !tabs_page_is_open(editor, page))
        return;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(doc->buffer);
    gsize size;
    if (action != DROP_REPLACE &&
        (!bulk_buffer_size(buffer, TEXTFILE_LIMIT, &size) ||
         !bulk_result_size(size, 0, text->len, TEXTFILE_LIMIT, NULL))) {
        editor_show_error(editor, "Could not insert dropped files", "The result would exceed the 32 MiB decoded document limit.");
        return;
    }
    apply_dropped_text(buffer, action, text);
}

/* Install the URI drop handlers on a document view. */
void file_drop_attach_view(Document *doc)
{
    Editor *editor = doc->editor;
    GtkWidget *view = GTK_WIDGET(doc->view);
    gtk_drag_dest_add_uri_targets(view);
    g_signal_connect(view, "drag-motion", G_CALLBACK(file_drag_motion), editor);
    g_signal_connect(view, "drag-drop", G_CALLBACK(file_drag_drop), editor);
    g_signal_connect(view, "drag-data-received", G_CALLBACK(drag_received), editor);
}

/* Install the URI drop handler on the main window. */
void file_drop_attach_window(Editor *editor)
{
    gtk_drag_dest_set(editor->window, GTK_DEST_DEFAULT_ALL, NULL, 0, GDK_ACTION_COPY);
    gtk_drag_dest_add_uri_targets(editor->window);
    g_signal_connect(editor->window, "drag-data-received", G_CALLBACK(drag_received), editor);
}
