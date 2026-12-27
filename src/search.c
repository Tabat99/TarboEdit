/*
 * Find and Replace across the active document or all open tabs. Search runs
 * on UTF-8 snapshots, stores regex offsets in bytes, and maps them back to
 * GTK character positions for navigation and undoable edits.
 */

#include "dialog-chrome.h"
#include "search.h"
#include "search-engine.h"
#include "folding.h"
#include "bulk-edit.h"
#include "bulk-edit-buffer.h"

typedef struct {
    GtkDialog *dialog;
    gboolean closed;
    GtkTextBuffer **buffers;
    guint64 *generations;
    GtkEntry *needle, *replacement;
    GtkComboBox *mode;
    GtkToggleButton *case_sensitive, *whole_word, *backward, *wrap, *selection, *dot;
    GtkToggleButton *stay, *confirm;
    GtkComboBox *transparency;
    GtkRange *opacity;
    GtkLabel *status;
    SearchDocument *documents;
    guint count, active, original;
    GtkTextMark *selection_start, *selection_end;
    char *previous_needle;
    int previous_zero;
    gboolean selection_navigation_started;
    void (*activate)(GtkTextView *, gpointer);
    gpointer data;
} Search;

/* Get the text buffer for an indexed search document. */
static GtkTextBuffer *buffer_at(const Search *search, guint index)
{
    return search->buffers[index];
}

/* Convert a GTK character position to a UTF-8 byte offset in the snapshot. */
static int byte_offset(const char *text, const GtkTextIter *iter)
{
    return g_utf8_offset_to_pointer(text, gtk_text_iter_get_offset(iter)) - text;
}

/*
 * Locate a prepared match in the GTK buffer using its character offsets.
 */
static void match_iters(GtkTextBuffer *buffer, const Match *match,
                        GtkTextIter *start, GtkTextIter *end)
{
    gtk_text_buffer_get_iter_at_offset(buffer, start, match->char_start);
    gtk_text_buffer_get_iter_at_offset(buffer, end, match->char_end);
}

/*
 * Bring a matching tab to the front, reveal folded text, and select the
 * match.
 */
static void show_match(Search *search, guint index, const Match *match)
{
    GtkTextBuffer *buffer = buffer_at(search, index);
    GtkTextIter start, end;
    match_iters(buffer, match, &start, &end);
    search->active = index;
    if (index == search->original && search->selection_start &&
        gtk_toggle_button_get_active(search->selection))
        search->selection_navigation_started = TRUE;
    search->activate(search->documents[index].view, search->data);
    folding_reveal(GTK_SOURCE_VIEW(search->documents[index].view), &start);
    folding_reveal(GTK_SOURCE_VIEW(search->documents[index].view), &end);
    gtk_text_buffer_select_range(buffer, &end, &start);
    gtk_text_view_scroll_to_iter(search->documents[index].view, &start, 0.08, FALSE, 0, 0);
}

/*
 * Apply precomputed replacements in reverse offset order as one undoable
 * action.
 */
static void replace_matches(GtkTextBuffer *buffer, GArray *matches)
{
    if (!matches->len)
        return;
    gtk_text_buffer_begin_user_action(buffer);
    /*
     * Editing from the end keeps the original offsets valid for earlier
     * matches.
     */
    for (guint i = matches->len; i > 0; --i) {
        Match *match = &g_array_index(matches, Match, i - 1);
        GtkTextIter start, end;
        match_iters(buffer, match, &start, &end);
        gtk_text_buffer_delete(buffer, &start, &end);
        gtk_text_buffer_insert(buffer, &start, match->replacement, -1);
    }
    gtk_text_buffer_end_user_action(buffer);
}

/* Read a search option's toggle state. */
static gboolean checked(GtkToggleButton *button)
{
    return gtk_toggle_button_get_active(button);
}

/* Only an immutable snapshot crosses the process boundary. The editor can
 * terminate the worker if a single regex call exceeds the remaining budget. */
typedef struct {
    GSubprocess *process;
    GCancellable *cancel;
    GMainLoop *loop;
    GtkWidget *dialog;
    guint show_id, timeout_id;
    gboolean done, timed_out, cancelled;
    GBytes *output;
    GError *error;
} SearchWait;

static void cancel_search_wait(SearchWait *wait)
{
    if (wait->done)
        return;
    wait->cancelled = TRUE;
    g_subprocess_force_exit(wait->process);
    g_cancellable_cancel(wait->cancel);
}

static void search_wait_response(GtkDialog *dialog, int response, gpointer data)
{
    (void)dialog;
    (void)response;
    cancel_search_wait(data);
}

static void search_wait_destroy(GtkWidget *widget, gpointer data)
{
    (void)widget;
    cancel_search_wait(data);
}

static gboolean show_search_wait(gpointer data)
{
    SearchWait *wait = data;
    wait->show_id = 0;
    if (!wait->done && !wait->cancelled)
        gtk_widget_show_all(wait->dialog);
    return G_SOURCE_REMOVE;
}

static gboolean search_wait_timeout(gpointer data)
{
    SearchWait *wait = data;
    wait->timeout_id = 0;
    wait->timed_out = TRUE;
    cancel_search_wait(wait);
    return G_SOURCE_REMOVE;
}

static void search_worker_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    SearchWait *wait = data;
    if (!g_subprocess_communicate_finish(G_SUBPROCESS(source), result, &wait->output, NULL, &wait->error) && !wait->error)
        g_set_error_literal(&wait->error, G_IO_ERROR, G_IO_ERROR_FAILED, "Search worker communication failed.");
    wait->done = TRUE;
    g_main_loop_quit(wait->loop);
}

static gboolean run_search_worker(Search *search, const SearchRequest *request, Scan *scan,
                                   guint *rows, gsize *budget, gint64 deadline, GError **error)
{
    gint64 remaining = deadline - g_get_monotonic_time();
    if (remaining <= 0) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "Search exceeded the 10 second time limit.");
        return FALSE;
    }
    g_autoptr(GBytes) bytes = search_request_encode(request);
    g_autoptr(GSubprocess) process = search_worker_spawn(error);
    if (!process)
        return FALSE;
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(search->dialog),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_INFO,
        GTK_BUTTONS_CANCEL, "Searching…");
    g_autoptr(GtkWidget) dialog_owner = g_object_ref_sink(dialog);
    style_dialog(dialog);
    SearchWait wait = {.process = process, .cancel = cancel, .loop = loop, .dialog = dialog};
    g_signal_connect(dialog, "response", G_CALLBACK(search_wait_response), &wait);
    g_signal_connect(dialog, "destroy", G_CALLBACK(search_wait_destroy), &wait);
    gtk_widget_set_sensitive(GTK_WIDGET(search->dialog), FALSE);
    wait.show_id = g_timeout_add(150, show_search_wait, &wait);
    remaining = deadline - g_get_monotonic_time();
    wait.timeout_id = g_timeout_add((guint)MAX(1, (remaining + 999) / 1000), search_wait_timeout, &wait);
    g_subprocess_communicate_async(process, bytes, cancel, search_worker_finished, &wait);
    g_main_loop_run(loop);
    if (wait.show_id)
        g_source_remove(wait.show_id);
    if (wait.timeout_id)
        g_source_remove(wait.timeout_id);
    g_signal_handlers_disconnect_by_data(dialog, &wait);
    gtk_widget_destroy(dialog);
    if (!search->closed)
        gtk_widget_set_sensitive(GTK_WIDGET(search->dialog), TRUE);
    g_autoptr(GBytes) output = wait.output;
    g_autoptr(GError) failure = wait.error;

    if (wait.timed_out || g_get_monotonic_time() > deadline) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "Search exceeded the 10 second time limit.");
        return FALSE;
    }
    if (wait.cancelled || search->closed) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Search cancelled.");
        return FALSE;
    }
    if (failure) {
        g_propagate_error(error, g_steal_pointer(&failure));
        return FALSE;
    }
    if (!g_subprocess_get_successful(process)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "The search worker stopped before producing results.");
        return FALSE;
    }
    return search_response_decode(output, scan, rows, budget, error);
}

static gboolean results_current(Search *search, GArray *scans)
{
    if (search->closed)
        return FALSE;
    for (guint i = 0; i < scans->len; ++i) {
        Scan *scan = &g_array_index(scans, Scan, i);
        if (scan->matches && scan->generation != search->generations[i]) {
            gtk_label_set_text(search->status, "A document changed during the search. Run the search again.");
            return FALSE;
        }
    }
    return TRUE;
}

/*
 * Capture searchable text and run the operation on the active tab or all open
 * tabs.
 */
static GArray *scan_documents(Search *search, const char *pattern, int mode, int action,
                              const char *replacement, GError **error)
{
    gboolean all = action == FIND_OPEN || action == REPLACE_OPEN;
    guint rows = SEARCH_RESULTS_LIMIT;
    gsize budget = SEARCH_MEMORY_LIMIT;
    guint edit_count = 0;
    gint64 deadline = g_get_monotonic_time() + SEARCH_WORKER_TIMEOUT_US;
    g_autoptr(GArray) scans = g_array_new(FALSE, TRUE, sizeof(Scan));
    g_array_set_clear_func(scans, scan_clear);
    g_array_set_size(scans, search->count);
    for (guint i = 0; i < search->count; ++i) {
        if (!all && i != search->active)
            continue;
        Scan *scan = &g_array_index(scans, Scan, i);
        GtkTextBuffer *buffer = buffer_at(search, i);
        if ((gsize)gtk_text_buffer_get_char_count(buffer) > SEARCH_MEMORY_LIMIT) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The document exceeds the 32 MiB search snapshot limit.");
            return NULL;
        }
        scan->generation = search->generations[i];
        GtkTextIter start, end, selected_start, selected_end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        gtk_text_buffer_get_selection_bounds(buffer, &selected_start, &selected_end);
        scan->text = bulk_buffer_snapshot(&start, &end, SEARCH_MEMORY_LIMIT);
        if (!scan->text) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The document exceeds the 32 MiB search snapshot limit.");
            return NULL;
        }

        int first = byte_offset(scan->text, &start);
        int last = byte_offset(scan->text, &end);
        int left = byte_offset(scan->text, &selected_start);
        int right = byte_offset(scan->text, &selected_end);
        gboolean scoped = !all && i == search->original && search->selection_start &&
                          checked(search->selection);
        gboolean backward = checked(search->backward);
        if (scoped) {
            gtk_text_buffer_get_iter_at_mark(buffer, &start, search->selection_start);
            gtk_text_buffer_get_iter_at_mark(buffer, &end, search->selection_end);
            first = byte_offset(scan->text, &start);
            last = byte_offset(scan->text, &end);
            selection_navigation(action, first, last, &left, &right, backward,
                                 search->selection_navigation_started);
        } else if (!all && !checked(search->wrap) && (action == COUNT || action == REPLACE_ALL)) {
            if (backward)
                last = right;
            else
                first = left;
        }
        SearchRequest request = {.text = scan->text, .pattern = pattern, .replacement = replacement,
            .mode = mode, .action = action, .first = first, .last = last, .left = left, .right = right,
            .previous_zero = search->previous_zero, .case_sensitive = checked(search->case_sensitive),
            .whole_word = checked(search->whole_word), .dot_all = checked(search->dot),
            .backward = backward, .wrap = checked(search->wrap), .rows = rows, .budget = budget};
        if (!run_search_worker(search, &request, scan, &rows, &budget, deadline, error))
            return NULL;
        if (replacement && (action == REPLACE_ALL || action == REPLACE_OPEN)) {
            /* All tabs are checked before a single modification is applied. */
            if (scan->matches->len > BULK_EDIT_COUNT_LIMIT - edit_count) {
                g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                    "Bulk replacement is limited to 25,000 edits per operation. Use a smaller selection.");
                return NULL;
            }
            edit_count += scan->matches->len;
        }
        g_clear_pointer(&scan->text, g_free);
    }
    return g_steal_pointer(&scans);
}

typedef enum { NO_MATCH, MATCH_SELECTED, MATCH_REPLACED } FindResult;

/* Apply a prepared replacement or show the chosen navigation match. */
static FindResult find_one(Search *search, Scan *scan, gboolean replace)
{
    if (!scan->matches->len)
        return NO_MATCH;
    Match *match = &g_array_index(scan->matches, Match, 0);
    if (replace && match->replacement) {
        GtkTextBuffer *buffer = buffer_at(search, search->active);
        GtkTextIter a, b;
        match_iters(buffer, match, &a, &b);
        gtk_text_buffer_begin_user_action(buffer);
        gtk_text_buffer_delete(buffer, &a, &b);
        gtk_text_buffer_insert(buffer, &a, match->replacement, -1);
        gtk_text_buffer_place_cursor(buffer, &a);
        gtk_text_buffer_end_user_action(buffer);
        search->previous_zero = -1;
        return MATCH_REPLACED;
    }
    show_match(search, search->active, match);
    search->previous_zero = match->start == match->end ? match->start : -1;
    return MATCH_SELECTED;
}

enum { RESULT_NAME, RESULT_LINE, RESULT_TEXT, RESULT_DOC, RESULT_INDEX, RESULT_COLUMNS };

/* Select the activated results row and request navigation to that match. */
static void result_activated(GtkTreeView *view, GtkTreePath *path, GtkTreeViewColumn *column, gpointer dialog)
{
    (void)column;
    gtk_tree_selection_select_path(gtk_tree_view_get_selection(view), path);
    gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
}

/* Display bounded match previews and navigate to the result the user chooses. */
static void show_results(Search *search, GArray *scans)
{
    g_autoptr(GtkListStore) store = gtk_list_store_new(RESULT_COLUMNS, G_TYPE_STRING, G_TYPE_INT,
                                                       G_TYPE_STRING, G_TYPE_UINT, G_TYPE_UINT);
    for (guint i = 0; i < scans->len; ++i) {
        Scan *scan = &g_array_index(scans, Scan, i);
        if (!scan->matches)
            continue;
        GtkTextBuffer *buffer = buffer_at(search, i);
        for (guint j = 0; j < scan->matches->len; ++j) {
            Match *match = &g_array_index(scan->matches, Match, j);
            GtkTextIter start, end;
            match_iters(buffer, match, &start, &end);
            int line = gtk_text_iter_get_line(&start) + 1;
            gtk_text_iter_set_line_offset(&start, 0);
            end = start;
            for (int k = 0; k < 160 && !gtk_text_iter_ends_line(&end); ++k)
                gtk_text_iter_forward_char(&end);
            g_autofree char *preview = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
            gtk_list_store_insert_with_values(store, NULL, -1, RESULT_NAME, search->documents[i].name,
                RESULT_LINE, line, RESULT_TEXT, preview, RESULT_DOC, i, RESULT_INDEX, j, -1);
        }
    }
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Search Results", GTK_WINDOW(search->dialog),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_USE_HEADER_BAR,
        "_Close", GTK_RESPONSE_CLOSE, "_Go to Match", GTK_RESPONSE_ACCEPT, NULL);
    g_autoptr(GtkWidget) dialog_owner = g_object_ref_sink(dialog);
    style_dialog(dialog);

    gtk_window_set_default_size(GTK_WINDOW(dialog), 650, 380);
    GtkWidget *view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    GtkTreeView *tree = GTK_TREE_VIEW(view);
    const char *headers[] = {"Document", "Line", "Text"};
    for (int i = 0; i < (int)G_N_ELEMENTS(headers); ++i)
        gtk_tree_view_insert_column_with_attributes(tree, -1, headers[i], gtk_cell_renderer_text_new(), "text", i, NULL);
    g_signal_connect(tree, "row-activated", G_CALLBACK(result_activated), dialog);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), scroll, TRUE, TRUE, 0);
    gtk_widget_show_all(dialog);
    while (!search->closed && gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        if (search->closed)
            break;
        GtkTreeIter iter;
        if (gtk_tree_selection_get_selected(gtk_tree_view_get_selection(tree), NULL, &iter)) {
            guint document, index;
            gtk_tree_model_get(GTK_TREE_MODEL(store), &iter, RESULT_DOC, &document, RESULT_INDEX, &index, -1);
            Scan *scan = &g_array_index(scans, Scan, document);
            if (results_current(search, scans))
                show_match(search, document, &g_array_index(scan->matches, Match, index));
            break;
        }
    }
    gtk_widget_destroy(dialog);
}

/* Ask the user to confirm replacements across open tabs. */
static gboolean confirm_all(Search *search, guint64 count)
{
    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(search->dialog),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
        "Replace %" G_GUINT64_FORMAT " matches in open tabs?", count);
    g_autoptr(GtkWidget) dialog_owner = g_object_ref_sink(dialog);
    style_dialog(dialog);
    gtk_dialog_add_buttons(GTK_DIALOG(dialog), "_Cancel", GTK_RESPONSE_CANCEL,
                           "_Replace All", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
    gboolean accepted = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
    gtk_widget_destroy(dialog);
    return accepted;
}

/*
 * Interpret a dialog command, perform its search or replacement, and report
 * the outcome.
 */
static void run_search(Search *search, int action)
{
    g_autofree char *input = g_strdup(gtk_entry_get_text(search->needle));
    if (action == SWAP || action == COPY_TO_FIND || action == COPY_TO_REPLACE) {
        g_autofree char *saved = g_strdup(input);
        if (action != COPY_TO_REPLACE)
            gtk_entry_set_text(search->needle, gtk_entry_get_text(search->replacement));
        if (action != COPY_TO_FIND)
            gtk_entry_set_text(search->replacement, saved);
        return;
    }

    g_autoptr(GError) error = NULL;
    int mode = gtk_combo_box_get_active(search->mode);
    gboolean replacing = action == REPLACE_ONE || action == REPLACE_ALL || action == REPLACE_OPEN;
    g_autofree char *replacement = NULL;
    g_autoptr(GArray) scans = NULL;
    g_autofree char *status = NULL;
    if (!*input || strlen(input) > SEARCH_PATTERN_LIMIT) {
        g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Enter a search expression of at most 32 KiB.");
        goto failed;
    }
    if (replacing) {
        const char *value = gtk_entry_get_text(search->replacement);
        if (strlen(value) > SEARCH_PATTERN_LIMIT) {
            g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The replacement exceeds 32 KiB.");
            goto failed;
        }
        if (mode == MODE_EXTENDED) {
            replacement = extended_text(value, &error);
            if (!replacement)
                goto failed;
        } else if (mode == MODE_REGEX) {
            replacement = regex_replacement(value);
            if (!g_regex_check_replacement(replacement, NULL, &error))
                goto failed;
        } else {
            replacement = g_strdup(value);
        }
    }

    if ((action == FIND_NEXT || action == REPLACE_ONE) && g_strcmp0(search->previous_needle, input) != 0) {
        g_free(search->previous_needle);
        search->previous_needle = g_strdup(input);
        search->previous_zero = -1;
    }
    scans = scan_documents(search, input, mode, action, replacement, &error);
    if (!scans)
        goto failed;
    if (!results_current(search, scans))
        return;
    if (action == FIND_NEXT || action == REPLACE_ONE) {
        FindResult result = find_one(search, &g_array_index(scans, Scan, search->active), replacing);
        if (result != NO_MATCH && search->active == search->original && checked(search->selection))
            search->selection_navigation_started = TRUE;
        if (result == NO_MATCH) {
            gtk_label_set_text(search->status, "No further matches.");
        } else if (result == MATCH_SELECTED) {
            gtk_label_set_text(search->status, "Match selected.");
        } else {
            const char *message = "Replaced one match.";
            if (!checked(search->stay)) {
                g_autoptr(GArray) next = scan_documents(search, input, mode, FIND_NEXT, NULL, &error);
                if (search->closed)
                    return;
                if (next && results_current(search, next) && find_one(search, &g_array_index(next, Scan, search->active), FALSE) == MATCH_SELECTED)
                    message = "Replaced one match. Next match selected.";
                else if (!next && error) {
                    g_autofree char *detail = g_strdup_printf("Replaced one match. %s", error->message);
                    gtk_label_set_text(search->status, detail);
                    return;
                }
            }
            gtk_label_set_text(search->status, message);
        }
        return;
    }

    guint64 total = 0;
    for (guint i = 0; i < scans->len; ++i) {
        Scan *scan = &g_array_index(scans, Scan, i);
        if (scan->matches)
            total += scan->count;
    }
    if (replacing && total) {
        if (action == REPLACE_OPEN && checked(search->confirm) && !confirm_all(search, total))
            return;
        if (!results_current(search, scans))
            return;
        for (guint i = 0; i < scans->len; ++i) {
            Scan *scan = &g_array_index(scans, Scan, i);
            if (scan->matches)
                replace_matches(buffer_at(search, i), scan->matches);
        }
        search->previous_zero = -1;
    }
    if ((action == FIND_ALL || action == FIND_OPEN) && total > SEARCH_RESULTS_LIMIT)
        status = g_strdup_printf("%" G_GUINT64_FORMAT " matches found. Showing the first %u.",
                                 total, SEARCH_RESULTS_LIMIT);
    else
        status = g_strdup_printf(replacing ? "%" G_GUINT64_FORMAT " matches replaced." : "%" G_GUINT64_FORMAT " matches found.", total);
    gtk_label_set_text(search->status, status);
    if (total && (action == FIND_ALL || action == FIND_OPEN))
        show_results(search, scans);
    return;

failed:
    if (search->closed)
        return;
    gtk_label_set_text(search->status, error ? error->message : "Search failed.");
}

/* Apply the selected transparency mode and slider value to the dialog. */
static void update_opacity(GtkWidget *widget, gpointer data)
{
    (void)widget;
    Search *search = data;
    int mode = gtk_combo_box_get_active(search->transparency);
    gboolean transparent = mode == 2 ||
        (mode == 1 && !gtk_window_is_active(GTK_WINDOW(search->dialog)));
    gtk_widget_set_sensitive(GTK_WIDGET(search->opacity), mode != 0);
    gtk_widget_set_opacity(GTK_WIDGET(search->dialog), transparent ? gtk_range_get_value(search->opacity) : 1.0);
}

/* Reapply transparency when the dialog's focus state changes. */
static void search_focus_changed(GObject *window, GParamSpec *property, gpointer data)
{
    (void)property;
    update_opacity(GTK_WIDGET(window), data);
}

/* Keep related search controls in sync when an option changes. */
static void option_changed(GtkWidget *widget, gpointer data)
{
    (void)widget;
    Search *search = data;
    gtk_widget_set_sensitive(GTK_WIDGET(search->dot), gtk_combo_box_get_active(search->mode) == MODE_REGEX);
    gtk_widget_set_sensitive(GTK_WIDGET(search->selection),
        search->selection_start && search->active == search->original);
    if (search->active != search->original)
        gtk_toggle_button_set_active(search->selection, FALSE);
    search->previous_zero = -1;
    search->selection_navigation_started = FALSE;
}

/*
 * Add a search checkbox at the requested grid position with its initial
 * state.
 */
static GtkToggleButton *check(GtkGrid *grid, const char *label, int col, int row, gboolean value)
{
    GtkWidget *button = gtk_check_button_new_with_label(label);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), value);
    gtk_grid_attach(grid, button, col, row, 1, 1);
    return GTK_TOGGLE_BUTTON(button);
}

/* Add a labelled text entry to the search form. */
static GtkEntry *field(GtkGrid *grid, const char *label, int row)
{
    GtkWidget *entry = gtk_entry_new();
    GtkWidget *caption = gtk_label_new_with_mnemonic(label);
    gtk_widget_set_halign(caption, GTK_ALIGN_START);
    gtk_label_set_mnemonic_widget(GTK_LABEL(caption), entry);
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_grid_attach(grid, caption, 0, row, 1, 1);
    gtk_grid_attach(grid, entry, 1, row, 2, 1);
    return GTK_ENTRY(entry);
}

/* Forward an operation button's action as a dialog response. */
static void dispatch(GtkButton *button, gpointer data)
{
    gtk_dialog_response(GTK_DIALOG(gtk_widget_get_toplevel(GTK_WIDGET(button))), GPOINTER_TO_INT(data));
}

/* Create and connect a button for one search operation. */
static void operation(GtkGrid *grid, int column, int row, const char *label, SearchAction action)
{
    GtkWidget *button = gtk_button_new_with_mnemonic(label);
    gtk_grid_attach(grid, button, column, row, 1, 1);
    g_signal_connect(button, "clicked", G_CALLBACK(dispatch), GINT_TO_POINTER(action));
}

static void search_closed(GtkWidget *widget, gpointer data)
{
    (void)widget;
    Search *search = data;
    search->closed = TRUE;
}

static void search_buffer_changed(GtkTextBuffer *buffer, gpointer data)
{
    (void)buffer;
    ++*(guint64 *)data;
}

/*
 * Build and run the Find or Replace dialog, then return its options to the
 * caller.
 */
void search_dialog(GtkWindow *parent, SearchDocument *documents, guint count, guint active,
                   gboolean replace, SearchPreferences *preferences,
                   void (*activate)(GtkTextView *, gpointer), gpointer data)
{
    Search search = {.documents = documents, .count = count, .active = active,
        .original = active, .previous_zero = -1, .activate = activate, .data = data};
    search.buffers = g_new0(GtkTextBuffer *, count);
    search.generations = g_new0(guint64, count);
    for (guint i = 0; i < count; ++i) {
        g_object_ref(documents[i].view);
        search.buffers[i] = g_object_ref(gtk_text_view_get_buffer(documents[i].view));
        g_signal_connect(search.buffers[i], "changed", G_CALLBACK(search_buffer_changed), &search.generations[i]);
    }
    GtkWidget *dialog = gtk_dialog_new_with_buttons(replace ? "Replace" : "Find", parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_USE_HEADER_BAR,
        "_Close", GTK_RESPONSE_CLOSE, "_Find Next", FIND_NEXT, NULL);
    style_dialog(dialog);
    g_autoptr(GtkWidget) dialog_owner = g_object_ref_sink(dialog);
    search.dialog = GTK_DIALOG(dialog);
    g_signal_connect(dialog, "destroy", G_CALLBACK(search_closed), &search);


    GtkTextBuffer *original = buffer_at(&search, active);
    GtkTextIter start, end;
    g_autofree char *selected = NULL;
    if (gtk_text_buffer_get_selection_bounds(original, &start, &end)) {
        search.selection_start = gtk_text_buffer_create_mark(original, NULL, &start, TRUE);
        search.selection_end = gtk_text_buffer_create_mark(original, NULL, &end, FALSE);
        if (gtk_text_iter_get_line(&start) == gtk_text_iter_get_line(&end) &&
            gtk_text_iter_get_offset(&end) - gtk_text_iter_get_offset(&start) <= 1024)
            selected = gtk_text_buffer_get_text(original, &start, &end, TRUE);
    }

    GtkGrid *grid = GTK_GRID(gtk_grid_new());
    gtk_grid_set_row_spacing(grid, 8);
    gtk_grid_set_column_spacing(grid, 10);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 14);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(search.dialog)), GTK_WIDGET(grid), TRUE, TRUE, 0);
    search.needle = field(grid, "Find _what", 0);
    gtk_entry_set_text(search.needle, preferences->needle ? preferences->needle : selected ? selected : "");
    if (replace) {
        search.replacement = field(grid, "Replace w_ith", 1);
        gtk_entry_set_text(search.replacement, preferences->replacement ? preferences->replacement : "");
        operation(grid, 0, 2, "Swap", SWAP);
        operation(grid, 1, 2, "Copy Find to Replace", COPY_TO_REPLACE);
        operation(grid, 2, 2, "Copy Replace to Find", COPY_TO_FIND);
    }

    GtkComboBoxText *mode = GTK_COMBO_BOX_TEXT(gtk_combo_box_text_new());
    gtk_combo_box_text_append_text(mode, "Normal");
    gtk_combo_box_text_append_text(mode, "Extended (\\n, \\r, \\t, \\x…)");
    gtk_combo_box_text_append_text(mode, "Regular expression");
    search.mode = GTK_COMBO_BOX(mode);
    gtk_combo_box_set_active(search.mode, preferences->mode);
    gtk_grid_attach(grid, gtk_label_new("Search mode"), 0, 3, 1, 1);
    gtk_grid_attach(grid, GTK_WIDGET(mode), 1, 3, 2, 1);
    search.case_sensitive = check(grid, "Match case", 0, 4, preferences->case_sensitive);
    search.whole_word = check(grid, "Match whole word", 1, 4, preferences->whole_word);
    search.backward = check(grid, "Backward direction", 2, 4, preferences->backward);
    search.wrap = check(grid, "Wrap around", 0, 5, !preferences->no_wrap);
    search.selection = check(grid, "In selection", 1, 5, search.selection_start && preferences->selection);
    search.dot = check(grid, ". matches newline", 2, 5, preferences->dot_all);

    operation(grid, 0, 6, "_Count", COUNT);
    operation(grid, 1, 6, "Find All in This _Tab", FIND_ALL);
    operation(grid, 2, 6, "Find All in _Open Tabs", FIND_OPEN);
    if (replace) {
        operation(grid, 0, 7, "_Replace", REPLACE_ONE);
        operation(grid, 1, 7, "Replace _All", REPLACE_ALL);
        operation(grid, 2, 7, "Replace All in O_pen Tabs", REPLACE_OPEN);
        search.stay = check(grid, "Stay after replacing", 0, 8, preferences->stay_at_replacement);
        search.confirm = check(grid, "Confirm replacement in open tabs", 2, 8, !preferences->skip_bulk_confirmation);
    }
    GtkComboBoxText *transparency = GTK_COMBO_BOX_TEXT(gtk_combo_box_text_new());
    gtk_combo_box_text_append_text(transparency, "Opaque");
    gtk_combo_box_text_append_text(transparency, "On losing focus");
    gtk_combo_box_text_append_text(transparency, "Always transparent");
    search.transparency = GTK_COMBO_BOX(transparency);
    gtk_combo_box_set_active(search.transparency, 0);
    gtk_grid_attach(grid, GTK_WIDGET(transparency), 1, 9, 1, 1);
    gtk_grid_attach(grid, gtk_label_new("Transparency"), 0, 9, 1, 1);
    GtkWidget *opacity = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.45, 1.0, 0.05);
    search.opacity = GTK_RANGE(opacity);
    gtk_scale_set_draw_value(GTK_SCALE(opacity), FALSE);
    atk_object_set_name(gtk_widget_get_accessible(opacity), "Dialog opacity");
    gtk_range_set_value(search.opacity, 0.8);
    gtk_widget_set_sensitive(opacity, FALSE);
    gtk_grid_attach(grid, opacity, 2, 9, 1, 1);
    g_signal_connect(transparency, "changed", G_CALLBACK(update_opacity), &search);
    g_signal_connect(opacity, "value-changed", G_CALLBACK(update_opacity), &search);
    g_signal_connect(dialog, "notify::is-active", G_CALLBACK(search_focus_changed), &search);
    search.status = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_line_wrap(search.status, TRUE);
    gtk_widget_set_halign(GTK_WIDGET(search.status), GTK_ALIGN_START);
    gtk_grid_attach(grid, GTK_WIDGET(search.status), 0, 10, 3, 1);
    g_signal_connect(search.mode, "changed", G_CALLBACK(option_changed), &search);
    g_signal_connect(search.case_sensitive, "toggled", G_CALLBACK(option_changed), &search);
    g_signal_connect(search.whole_word, "toggled", G_CALLBACK(option_changed), &search);
    g_signal_connect(search.dot, "toggled", G_CALLBACK(option_changed), &search);
    g_signal_connect(search.selection, "toggled", G_CALLBACK(option_changed), &search);
    g_signal_connect(search.backward, "toggled", G_CALLBACK(option_changed), &search);
    g_signal_connect(search.wrap, "toggled", G_CALLBACK(option_changed), &search);

    gtk_dialog_set_default_response(search.dialog, FIND_NEXT);
    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(GTK_WIDGET(search.needle));
    gtk_editable_select_region(GTK_EDITABLE(search.needle), 0, -1);
    int action;
    option_changed(NULL, &search);
    while (!search.closed && (action = gtk_dialog_run(search.dialog)) > 0) {
        run_search(&search, action);
        if (!search.closed && search.active != search.original)
            option_changed(NULL, &search);
    }

    if (!search.closed) {
        g_free(preferences->needle);
        preferences->needle = g_strdup(gtk_entry_get_text(search.needle));
        if (replace) {
            g_free(preferences->replacement);
            preferences->replacement = g_strdup(gtk_entry_get_text(search.replacement));
            preferences->stay_at_replacement = checked(search.stay);
            preferences->skip_bulk_confirmation = !checked(search.confirm);
        }
        preferences->mode = gtk_combo_box_get_active(search.mode);
        preferences->case_sensitive = checked(search.case_sensitive);
        preferences->whole_word = checked(search.whole_word);
        preferences->backward = checked(search.backward);
        preferences->no_wrap = !checked(search.wrap);
        preferences->selection = checked(search.selection);
        preferences->dot_all = checked(search.dot);
    }
    if (search.selection_start) {
        gtk_text_buffer_delete_mark(original, search.selection_start);
        gtk_text_buffer_delete_mark(original, search.selection_end);
    }
    g_free(search.previous_needle);
    for (guint i = 0; i < count; ++i) {
        g_signal_handlers_disconnect_by_data(search.buffers[i], &search.generations[i]);
        g_object_unref(search.buffers[i]);
        g_object_unref(documents[i].view);
    }
    g_free(search.buffers);
    g_free(search.generations);
    g_signal_handlers_disconnect_by_data(dialog, &search);
    if (!search.closed)
        gtk_widget_destroy(dialog);
}
