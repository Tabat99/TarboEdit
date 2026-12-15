/*
 * Find and Replace across the active document or all open tabs. Search runs
 * on UTF-8 snapshots, stores regex offsets in bytes, and maps them back to
 * GTK character positions for navigation and undoable edits.
 */

#include "search.h"
#include "folding.h"

#define SEARCH_RESULTS_LIMIT 1000u
#define SEARCH_MEMORY_LIMIT (32u * 1024 * 1024)

typedef enum { MODE_NORMAL, MODE_EXTENDED, MODE_REGEX } SearchMode;
typedef enum {
    FIND_NEXT = 1, COUNT, FIND_ALL, FIND_OPEN, REPLACE_ONE, REPLACE_ALL, REPLACE_OPEN, SWAP,
    COPY_TO_REPLACE, COPY_TO_FIND
} SearchAction;

typedef struct {
    int start, end;
    int char_start, char_end;
    char *replacement;
} Match;

typedef struct {
    char *text;
    GArray *matches;
    guint64 count;
} Scan;

typedef struct {
    GtkDialog *dialog;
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
    void (*activate)(GtkTextView *, gpointer);
    gpointer data;
} Search;

/* Decode supported Find and Replace escape sequences into UTF-8 text. */
static char *extended_text(const char *input, GError **error)
{
    g_autoptr(GString) output = g_string_new(NULL);
    for (const char *p = input; *p; ++p) {
        if (*p != '\\' || !p[1]) {
            g_string_append_c(output, *p);
            continue;
        }
        const char escape = *++p;
        switch (escape) {
        case 'n': g_string_append_c(output, '\n'); continue;
        case 'r': g_string_append_c(output, '\r'); continue;
        case 't': g_string_append_c(output, '\t'); continue;
        case '\\': g_string_append_c(output, '\\'); continue;
        case '0': break;
        default: {
            const char *formats = "bodxu";
            const char *form = strchr(formats, escape);
            if (!form) {
                g_string_append_c(output, '\\');
                g_string_append_c(output, escape);
                continue;
            }
            const guint bases[] = {2, 8, 10, 16, 16};
            const guint digits[] = {8, 3, 3, 2, 4};
            guint index = form - formats, value = 0;
            for (guint digit = 0; digit < digits[index]; ++digit) {
                int parsed = g_ascii_xdigit_value(p[1]);
                if (parsed < 0 || (guint)parsed >= bases[index])
                    goto invalid;
                value = value * bases[index] + parsed;
                ++p;
            }
            if (value && (escape == 'u' || value <= 255) && g_unichar_validate(value)) {
                g_string_append_unichar(output, value);
                continue;
            }
            break;
        }}
invalid:
        g_set_error_literal(error, G_REGEX_ERROR, G_REGEX_ERROR_REPLACE,
                            "Invalid extended escape. The editor cannot store NUL characters.");
        return NULL;
    }
    return g_string_free(g_steal_pointer(&output), FALSE);
}

/*
 * Compile the pattern and apply the user's literal, word, case, and newline
 * settings.
 */
static GRegex *compile_search(const char *input, int mode, gboolean case_sensitive,
                              gboolean whole_word, gboolean dot_all, GError **error)
{
    if (!*input) {
        g_set_error_literal(error, G_REGEX_ERROR, G_REGEX_ERROR_COMPILE, "Enter text to find.");
        return NULL;
    }
    g_autofree char *extended = mode == MODE_EXTENDED ? extended_text(input, error) : NULL;
    if (mode == MODE_EXTENDED && !extended)
        return NULL;
    g_autofree char *literal = mode != MODE_REGEX ? g_regex_escape_string(extended ? extended : input, -1) : NULL;
    const char *pattern = literal ? literal : input;
    g_autofree char *words = whole_word ?
        g_strdup_printf("(?<![\\p{L}\\p{M}\\p{N}_])(?:%s)(?![\\p{L}\\p{M}\\p{N}_])", pattern) : NULL;
    GRegexCompileFlags flags = G_REGEX_MULTILINE | G_REGEX_NEWLINE_ANYCRLF;
    if (!case_sensitive)
        flags |= G_REGEX_CASELESS;
    if (mode == MODE_REGEX && dot_all)
        flags |= G_REGEX_DOTALL;
    return g_regex_new(words ? words : pattern, flags, 0, error);
}

/* Translate supported dollar-style references into GLib replacement syntax. */
static char *regex_replacement(const char *input)
{
    GString *output = g_string_new(NULL);
    for (const char *p = input; *p; ++p) {
        if (*p == '\\' && p[1]) {
            g_string_append_c(output, *p++);
        } else if (*p == '$' && p[1] == '$') {
            ++p;
        } else if (*p == '$' && p[1] == '&') {
            g_string_append(output, "\\g<0>");
            ++p;
            continue;
        } else if (*p == '$' && g_ascii_isdigit(p[1])) {
            g_string_append(output, "\\g<");
            while (g_ascii_isdigit(p[1]))
                g_string_append_c(output, *++p);
            g_string_append_c(output, '>');
            continue;
        } else if (*p == '$' && p[1] == '{') {
            const char *end = strchr(p + 2, '}');
            if (end && end > p + 2) {
                g_string_append(output, "\\g<");
                g_string_append_len(output, p + 2, end - p - 2);
                g_string_append_c(output, '>');
                p = end;
                continue;
            }
        }
        g_string_append_c(output, *p);
    }
    return g_string_free(output, FALSE);
}

/* Free any replacement string owned by a match record. */
static void match_clear(gpointer value)
{
    Match *match = value;
    g_free(match->replacement);
}

/*
 * Scan the requested range, retaining only the records needed for the
 * selected action.
 */
static gboolean collect_matches(GRegex *regex, Scan *scan, int first, int last,
                                int action, int left, int right, int previous_zero,
                                gboolean backward, gboolean wrap, const char *replacement,
                                gboolean regex_mode, guint *rows, gsize *budget, GError **error)
{
    gboolean navigation = action == FIND_NEXT || action == REPLACE_ONE;
    gsize original_size = replacement ? strlen(scan->text) : 0;
    gsize result_size = original_size;
    Match chosen = {.start = -1}, fallback = {.start = -1};
    g_autoptr(GMatchInfo) info = NULL;
    g_autoptr(GArray) matches = g_array_new(FALSE, FALSE, sizeof(Match));
    g_array_set_clear_func(matches, match_clear);
    /*
     * Match against the full snapshot so anchors and lookarounds retain their
     * normal context. Limit accepted matches to the requested range.
     */
    g_regex_match_full(regex, scan->text, -1, first, 0, &info, error);
    if (*error)
        return FALSE;
    while (g_match_info_matches(info)) {
        Match match = {0};
        g_match_info_fetch_pos(info, 0, &match.start, &match.end);
        if (match.start > last)
            break;
        if (match.end > last) {
            if (!g_match_info_next(info, error))
                break;
            continue;
        }
        ++scan->count;
        gboolean selected = FALSE;
        if (navigation) {
            gboolean repeated = left == right && left == previous_zero &&
                                match.start == left && match.end == left;
            selected = action == REPLACE_ONE && match.start == left && match.end == right &&
                       (left != right || repeated);
            /*
             * Keep a wraparound candidate separately from the candidate in
             * the requested direction. An exact selection takes priority when
             * replacing one match.
             */
            if (!selected) {
                if (wrap && (backward || fallback.start < 0))
                    fallback = match;
                if (!repeated && (backward ? match.end <= left : match.start >= right)) {
                    chosen = match;
                    if (!backward)
                        break;
                }
            }
        }

        gboolean keep = selected || (!navigation && replacement);
        if (!navigation && !replacement && action != COUNT && *rows) {
            --*rows;
            keep = TRUE;
        }
        if (keep) {
            if (replacement) {
                match.replacement = regex_mode ?
                    g_match_info_expand_references(info, replacement, error) : g_strdup(replacement);
                if (!match.replacement)
                    return FALSE;
                if (!g_utf8_validate(match.replacement, -1, NULL)) {
                    g_free(match.replacement);
                    g_set_error_literal(error, G_REGEX_ERROR, G_REGEX_ERROR_REPLACE,
                                        "The replacement is not valid Unicode text.");
                    return FALSE;
                }
                gsize replacement_size = strlen(match.replacement);
                gsize cost = sizeof match + replacement_size + 1;
                result_size = result_size - (match.end - match.start) + replacement_size;
                if (cost > *budget) {
                    g_free(match.replacement);
                    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                                        "The replacements exceed the 32 MiB operation limit.");
                    return FALSE;
                }
                *budget -= cost;
            }
            g_array_append_val(matches, match);
        }
        if (selected || !g_match_info_next(info, error))
            break;
    }
    if (*error)
        return FALSE;
    if (navigation && !matches->len) {
        Match match = chosen.start >= 0 ? chosen : fallback;
        if (match.start >= 0)
            g_array_append_val(matches, match);
    }
    if (result_size > MAX(original_size, SEARCH_MEMORY_LIMIT)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                            "The replacement would grow this document beyond 32 MiB.");
        return FALSE;
    }
    /* GTK needs character offsets. Walk the UTF-8 snapshot once in match order. */
    const char *previous = scan->text;
    int offset = 0;
    for (guint i = 0; i < matches->len; ++i) {
        Match *match = &g_array_index(matches, Match, i);
        const char *start = scan->text + match->start, *end = scan->text + match->end;
        match->char_start = offset + g_utf8_pointer_to_offset(previous, start);
        match->char_end = match->char_start + g_utf8_pointer_to_offset(start, end);
        previous = end;
        offset = match->char_end;
    }
    scan->matches = g_steal_pointer(&matches);
    return TRUE;
}

/* Get the text buffer for an indexed search document. */
static GtkTextBuffer *buffer_at(const Search *search, guint index)
{
    return gtk_text_view_get_buffer(search->documents[index].view);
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

/* Free the document snapshot and its retained search matches. */
static void scan_clear(gpointer data)
{
    Scan *scan = data;
    g_free(scan->text);
    g_clear_pointer(&scan->matches, g_array_unref);
}

/*
 * Capture searchable text and run the operation on the active tab or all open
 * tabs.
 */
static GArray *scan_documents(Search *search, GRegex *regex, int action,
                              const char *replacement, gboolean regex_mode, GError **error)
{
    gboolean all = action == FIND_OPEN || action == REPLACE_OPEN;
    guint rows = SEARCH_RESULTS_LIMIT;
    gsize budget = SEARCH_MEMORY_LIMIT;
    g_autoptr(GArray) scans = g_array_new(FALSE, TRUE, sizeof(Scan));
    g_array_set_clear_func(scans, scan_clear);
    g_array_set_size(scans, search->count);
    for (guint i = 0; i < search->count; ++i) {
        if (!all && i != search->active)
            continue;
        Scan *scan = &g_array_index(scans, Scan, i);
        GtkTextBuffer *buffer = buffer_at(search, i);
        GtkTextIter start, end, selected_start, selected_end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        gtk_text_buffer_get_selection_bounds(buffer, &selected_start, &selected_end);
        scan->text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);

        if (!all && (action == COUNT || action == REPLACE_ALL) &&
            checked(search->selection)) {
            gtk_text_buffer_get_iter_at_mark(buffer, &start, search->selection_start);
            gtk_text_buffer_get_iter_at_mark(buffer, &end, search->selection_end);
        } else if (!all && !checked(search->wrap) && (action == COUNT || action == REPLACE_ALL)) {
            if (checked(search->backward))
                end = selected_end;
            else
                start = selected_start;
        }
        if (!collect_matches(regex, scan, byte_offset(scan->text, &start), byte_offset(scan->text, &end),
                             action, byte_offset(scan->text, &selected_start),
                             byte_offset(scan->text, &selected_end), search->previous_zero,
                             checked(search->backward), checked(search->wrap),
                             replacement, regex_mode, &rows, &budget, error))
            return NULL;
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
    gtk_style_context_add_class(gtk_widget_get_style_context(dialog), "tarbo-profile-dialog");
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
    while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        GtkTreeIter iter;
        if (gtk_tree_selection_get_selected(gtk_tree_view_get_selection(tree), NULL, &iter)) {
            guint document, index;
            gtk_tree_model_get(GTK_TREE_MODEL(store), &iter, RESULT_DOC, &document, RESULT_INDEX, &index, -1);
            Scan *scan = &g_array_index(scans, Scan, document);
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
    const char *input = gtk_entry_get_text(search->needle);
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
    g_autoptr(GRegex) regex = compile_search(input, mode, checked(search->case_sensitive),
        checked(search->whole_word), checked(search->dot), &error);
    if (!regex)
        goto failed;
    if (replacing) {
        const char *value = gtk_entry_get_text(search->replacement);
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
    scans = scan_documents(search, regex, action, replacement, mode == MODE_REGEX, &error);
    if (!scans)
        goto failed;
    if (action == FIND_NEXT || action == REPLACE_ONE) {
        FindResult result = find_one(search, &g_array_index(scans, Scan, search->active), replacing);
        if (result == NO_MATCH) {
            gtk_label_set_text(search->status, "No further matches.");
        } else if (result == MATCH_SELECTED) {
            gtk_label_set_text(search->status, "Match selected.");
        } else {
            const char *message = "Replaced one match.";
            if (!checked(search->stay)) {
                g_autoptr(GArray) next = scan_documents(search, regex, FIND_NEXT, NULL, FALSE, &error);
                if (next && find_one(search, &g_array_index(next, Scan, search->active), FALSE) == MATCH_SELECTED)
                    message = "Replaced one match. Next match selected.";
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
    GtkWidget *dialog = gtk_dialog_new_with_buttons(replace ? "Replace" : "Find", parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_USE_HEADER_BAR,
        "_Close", GTK_RESPONSE_CLOSE, "_Find Next", FIND_NEXT, NULL);
    search.dialog = GTK_DIALOG(dialog);
    gtk_style_context_add_class(gtk_widget_get_style_context(dialog), "tarbo-profile-dialog");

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

    gtk_dialog_set_default_response(search.dialog, FIND_NEXT);
    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(GTK_WIDGET(search.needle));
    gtk_editable_select_region(GTK_EDITABLE(search.needle), 0, -1);
    int action;
    option_changed(NULL, &search);
    while ((action = gtk_dialog_run(search.dialog)) > 0) {
        run_search(&search, action);
        if (search.active != search.original)
            option_changed(NULL, &search);
    }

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
    if (search.selection_start) {
        gtk_text_buffer_delete_mark(original, search.selection_start);
        gtk_text_buffer_delete_mark(original, search.selection_end);
    }
    g_free(search.previous_needle);
    g_signal_handlers_disconnect_by_data(dialog, &search);
    gtk_widget_destroy(dialog);
}
