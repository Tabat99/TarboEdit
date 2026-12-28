/*
 * Code folding for GtkSourceView. Native profiles supply explicit markers.
 * Supported built-in languages use their syntax classes to find code blocks
 * and block comments. The gutter controls hide interiors without editing text.
 */

#include "folding.h"
#include "folding-limits.h"
#include <string.h>

#define FOLD_START "tarbo-fold-start"
#define FOLD_MIDDLE "tarbo-fold-middle"
#define FOLD_END "tarbo-fold-end"
#define RULE_PREFIX "tarbo-fold-rule-"

typedef struct {
    int line;
    char *rule;
} Opening;

typedef struct {
    int first, last;
    GtkTextMark *collapsed;
    /* Brace folds can hide two spans to leave a closing-line suffix visible. */
    int body_start, body_end, brace_start, brace_end;
} Fold;

typedef struct {
    GtkSourceBuffer *buffer;
    GtkSourceGutterRenderer *renderer;
    GtkTextTag *hidden;
    GArray *folds;
    guint idle;
    gboolean limited;
} Folding;

/*
 * Find the enclosing fold rule from the syntax context classes at an
 * iterator.
 */
static char *fold_rule(GtkSourceBuffer *buffer, const GtkTextIter *iter)
{
    g_auto(GStrv) classes = gtk_source_buffer_get_context_classes_at_iter(buffer, iter);
    for (guint i = 0; classes && classes[i]; ++i) {
        if (g_str_has_prefix(classes[i], RULE_PREFIX))
            return g_strdup(classes[i]);
    }
    return NULL;
}

/* Advance to the next start or end marker, or set the iterator to buffer end. */
static void advance_marker(GtkSourceBuffer *buffer, GtkTextIter *iter, const char *marker)
{
    GtkTextIter original = *iter;
    if (gtk_source_buffer_iter_has_context_class(buffer, iter, marker)) {
        g_autofree char *rule = fold_rule(buffer, iter);
        GtkSourceLanguage *language = gtk_source_buffer_get_language(buffer);
        g_autofree char *key = rule ? g_strconcat(marker, "-", rule + strlen(RULE_PREFIX), NULL) : NULL;
        const char *length = key && language ? gtk_source_language_get_metadata(language, key) : NULL;
        /*
         * Marker lengths distinguish adjacent identical markers whose syntax
         * classes may form one continuous range.
         */
        char *tail = NULL;
        gint64 count = length ? g_ascii_strtoll(length, &tail, 10) : 0;
        if (tail && !*tail && count > 0 && count <= FOLD_CHAR_LIMIT)
            gtk_text_iter_forward_chars(iter, (int)count);
        else
            gtk_source_buffer_iter_forward_to_context_class_toggle(buffer, iter, marker);
    }
    if (!gtk_source_buffer_iter_has_context_class(buffer, iter, marker) &&
        !gtk_source_buffer_iter_forward_to_context_class_toggle(buffer, iter, marker))
        gtk_text_buffer_get_end_iter(GTK_TEXT_BUFFER(buffer), iter);
    if (gtk_text_iter_equal(&original, iter) && !gtk_text_iter_is_end(iter)) {
        gtk_text_iter_forward_char(iter);
        if (!gtk_source_buffer_iter_has_context_class(buffer, iter, marker) &&
            !gtk_source_buffer_iter_forward_to_context_class_toggle(buffer, iter, marker))
            gtk_text_buffer_get_end_iter(GTK_TEXT_BUFFER(buffer), iter);
    }
}

/*
 * Sort folds by opening line and put the wider range first when openings
 * share a line.
 */
static gint fold_order(gconstpointer a, gconstpointer b)
{
    const Fold *left = a, *right = b;
    if (left->first != right->first)
        return left->first - right->first;
    return right->last - left->last;
}

/* Record a fold only when at least one line can be hidden. */
static void append_fold(GArray *folds, int first, int last)
{
    Fold fold = {.first = first, .last = last, .body_start = -1};
    if (last > first + 1)
        g_array_append_val(folds, fold);
}

/* Use brace folding only for built-in languages with brace-delimited blocks. */
static gboolean uses_brace_folds(GtkSourceLanguage *language)
{
    if (!language)
        return FALSE;

    const char *id = gtk_source_language_get_id(language);
    const char *languages[] = {"c", "cpp", "objc", "c-sharp", "java", "rust", "go", "css", "json", "cupl", "beebasm"};
    for (guint i = 0; i < G_N_ELEMENTS(languages); ++i) {
        if (g_str_equal(id, languages[i]))
            return TRUE;
    }
    return FALSE;
}

/* Find the previous header for a brace at the start of its own line. */
static GtkTextIter brace_header(GtkSourceBuffer *source, const GtkTextIter *open)
{
    GtkTextIter header = *open;
    gtk_text_iter_set_line_offset(&header, 0);
    GtkTextIter span = header;
    while (gtk_text_iter_compare(&span, open) < 0) {
        if (!g_unichar_isspace(gtk_text_iter_get_char(&span)))
            return *open;
        gtk_text_iter_forward_char(&span);
    }

    GtkTextIter previous = header;
    if (!gtk_text_iter_backward_line(&previous))
        return *open;
    GtkTextIter text = previous;
    while (!gtk_text_iter_ends_line(&text) && g_unichar_isspace(gtk_text_iter_get_char(&text)))
        gtk_text_iter_forward_char(&text);
    if (gtk_text_iter_ends_line(&text) ||
        gtk_source_buffer_iter_has_context_class(source, &text, "comment") ||
        gtk_text_iter_get_char(&text) == '#')
        return *open;

    if (!gtk_text_iter_ends_line(&previous))
        gtk_text_iter_forward_to_line_end(&previous);
    GtkTextIter last = previous;
    do {
        gtk_text_iter_backward_char(&last);
    } while (g_unichar_isspace(gtk_text_iter_get_char(&last)));
    gunichar ch = gtk_text_iter_get_char(&last);
    if (ch != ';' && ch != '{' && ch != '}' && ch != '[' && ch != ']')
        return previous;
    return *open;
}

/* Include a typedef's trailing declarator and semicolon in its fold. */
static GtkTextIter typedef_suffix(GtkSourceBuffer *source, const GtkTextIter *header,
                                  const GtkTextIter *after_brace)
{
    GtkTextIter first = *header;
    gtk_text_iter_set_line_offset(&first, 0);
    while (gtk_text_iter_compare(&first, header) < 0 &&
           g_unichar_isspace(gtk_text_iter_get_char(&first)))
        gtk_text_iter_forward_char(&first);

    GtkTextIter keyword_start, keyword_end;
    if (!gtk_text_iter_forward_search(&first, "typedef", GTK_TEXT_SEARCH_TEXT_ONLY,
                                      &keyword_start, &keyword_end, header))
        return *after_brace;
    if (!gtk_text_iter_equal(&keyword_start, &first) ||
        !g_unichar_isspace(gtk_text_iter_get_char(&keyword_end)))
        return *after_brace;

    GtkTextIter suffix = *after_brace;
    while (!gtk_text_iter_ends_line(&suffix)) {
        if (gtk_source_buffer_iter_has_context_class(source, &suffix, "comment") ||
            gtk_source_buffer_iter_has_context_class(source, &suffix, "string"))
            break;
        gunichar ch = gtk_text_iter_get_char(&suffix);
        gtk_text_iter_forward_char(&suffix);
        if (ch == ';')
            return suffix;
    }
    return *after_brace;
}

/* Hide the braces and the body, keeping any closing-line suffix accessible. */
static void append_brace_fold(GtkSourceBuffer *source, GArray *folds,
                              const GtkTextIter *open, const GtkTextIter *close)
{
    if (gtk_text_iter_get_line(open) == gtk_text_iter_get_line(close))
        return;

    GtkTextIter header = brace_header(source, open);
    GtkTextIter after = *close;
    gtk_text_iter_forward_char(&after);
    GtkTextIter suffix = typedef_suffix(source, &header, &after);
    while (!gtk_text_iter_ends_line(&suffix) && g_unichar_isspace(gtk_text_iter_get_char(&suffix)))
        gtk_text_iter_forward_char(&suffix);
    GtkTextIter body_end = suffix;
    Fold fold = {
        .first = gtk_text_iter_get_line(&header),
        .last = gtk_text_iter_get_line(close),
        .body_start = gtk_text_iter_get_offset(&header),
    };

    if (!gtk_text_iter_ends_line(&suffix)) {
        if (gtk_text_iter_get_char(&suffix) == ';') {
            GtkTextIter tail = suffix;
            gtk_text_iter_forward_char(&tail);
            while (!gtk_text_iter_ends_line(&tail) && g_unichar_isspace(gtk_text_iter_get_char(&tail)))
                gtk_text_iter_forward_char(&tail);
            if (gtk_text_iter_ends_line(&tail)) {
                fold.body_end = gtk_text_iter_get_offset(&suffix);
                g_array_append_val(folds, fold);
                return;
            }
        }
        /* Leave a newline before the suffix so an else/catch block keeps its gutter control. */
        GtkTextIter closing_line = *close;
        gtk_text_iter_set_line_offset(&closing_line, 0);
        body_end = closing_line;
        gtk_text_iter_backward_char(&body_end);
        fold.brace_start = gtk_text_iter_get_offset(&closing_line);
        fold.brace_end = gtk_text_iter_get_offset(&suffix);
    }

    fold.body_end = gtk_text_iter_get_offset(&body_end);
    g_array_append_val(folds, fold);
}

/* Locate complete built-in blocks using the active lexer’s comment and string spans. */
static GArray *find_brace_folds(GtkSourceBuffer *source, GtkSourceLanguage *language)
{
    typedef struct {
        GtkTextIter open;
        gunichar close;
    } Brace;
    GtkTextIter iter, end;
    gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(source), &iter, &end);
    gtk_source_buffer_ensure_highlight(source, &iter, &end);

    g_autoptr(GArray) folds = g_array_new(FALSE, FALSE, sizeof(Fold));
    g_autoptr(GArray) stack = g_array_new(FALSE, FALSE, sizeof(Brace));
    gboolean arrays = g_str_equal(gtk_source_language_get_id(language), "json");
    const char *block_start = gtk_source_language_get_metadata(language, "block-comment-start");
    const char *block_end = gtk_source_language_get_metadata(language, "block-comment-end");
    while (!gtk_text_iter_is_end(&iter)) {
        if (folds->len > FOLD_RANGE_LIMIT)
            return NULL;
        if (gtk_source_buffer_iter_has_context_class(source, &iter, "comment")) {
            GtkTextIter first = iter;
            if (!gtk_source_buffer_iter_forward_to_context_class_toggle(source, &iter, "comment"))
                iter = end;
            else if (gtk_text_iter_equal(&first, &iter))
                gtk_text_iter_forward_char(&iter);
            if (block_start && *block_start && block_end && *block_end) {
                GtkTextIter opening, closing, after_close;
                if (gtk_text_iter_forward_search(&first, block_start, GTK_TEXT_SEARCH_TEXT_ONLY,
                                                 &opening, NULL, &iter) &&
                    gtk_text_iter_equal(&opening, &first) &&
                    gtk_text_iter_backward_search(&iter, block_end, GTK_TEXT_SEARCH_TEXT_ONLY,
                                                  &closing, &after_close, &first) &&
                    gtk_text_iter_equal(&after_close, &iter))
                    append_fold(folds, gtk_text_iter_get_line(&first), gtk_text_iter_get_line(&closing));
            }
            continue;
        }
        if (gtk_source_buffer_iter_has_context_class(source, &iter, "string")) {
            GtkTextIter first = iter;
            if (!gtk_source_buffer_iter_forward_to_context_class_toggle(source, &iter, "string"))
                iter = end;
            else if (gtk_text_iter_equal(&first, &iter))
                gtk_text_iter_forward_char(&iter);
            continue;
        }

        gunichar token = gtk_text_iter_get_char(&iter);
        if (token == '{' || (arrays && token == '[')) {
            if (stack->len >= FOLD_DEPTH_LIMIT)
                return NULL;
            Brace brace = {iter, token == '{' ? '}' : ']'};
            g_array_append_val(stack, brace);
        } else if (stack->len && (token == '}' || (arrays && token == ']'))) {
            Brace brace = g_array_index(stack, Brace, stack->len - 1);
            if (brace.close == token)
                append_brace_fold(source, folds, &brace.open, &iter);
            g_array_set_size(stack, stack->len - 1);
        }
        gtk_text_iter_forward_char(&iter);
    }
    if (folds->len > FOLD_RANGE_LIMIT)
        return NULL;
    g_array_sort(folds, fold_order);
    return g_steal_pointer(&folds);
}

static void opening_clear(gpointer data)
{
    Opening *opening = data;
    g_free(opening->rule);
}

/* Pair opening and closing markers and split a range at its middle markers. */
static GArray *find_marker_folds(GtkSourceBuffer *source)
{
    const char *markers[] = {FOLD_START, FOLD_MIDDLE, FOLD_END};
    enum { START, MIDDLE, END };
    GtkTextIter cursor[G_N_ELEMENTS(markers)], first, end;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(source);
    gtk_text_buffer_get_bounds(buffer, &first, &end);
    gtk_source_buffer_ensure_highlight(source, &first, &end);
    for (guint i = 0; i < G_N_ELEMENTS(markers); ++i) {
        cursor[i] = first;
        if (!gtk_source_buffer_iter_has_context_class(source, &cursor[i], markers[i]))
            advance_marker(source, &cursor[i], markers[i]);
    }

    g_autoptr(GArray) folds = g_array_new(FALSE, FALSE, sizeof(Fold));
    g_autoptr(GArray) stack = g_array_new(FALSE, FALSE, sizeof(Opening));
    g_array_set_clear_func(stack, opening_clear);
    guint marker_count = 0;
    for (;;) {
        guint next = END;
        for (guint i = 0; i < END; ++i) {
            if (gtk_text_iter_compare(&cursor[i], &cursor[next]) < 0)
                next = i;
        }
        GtkTextIter *iter = &cursor[next];
        if (gtk_text_iter_is_end(iter))
            break;
        if (++marker_count > FOLD_MARKER_LIMIT || folds->len > FOLD_RANGE_LIMIT)
            return NULL;
        int line = gtk_text_iter_get_line(iter);
        g_autofree char *rule = fold_rule(source, iter);
        if (next == START) {
            if (stack->len >= FOLD_DEPTH_LIMIT)
                return NULL;
            Opening opening = {line, g_steal_pointer(&rule)};
            g_array_append_val(stack, opening);
        } else if (next == MIDDLE && stack->len) {
            Opening *opening = &g_array_index(stack, Opening, stack->len - 1);
            if (g_strcmp0(opening->rule, rule) == 0) {
                append_fold(folds, opening->line, line);
                opening->line = line;
            }
        } else if (next == END) {
            for (guint i = stack->len; i > 0; --i) {
                Opening opening = g_array_index(stack, Opening, i - 1);
                if (g_strcmp0(opening.rule, rule) != 0)
                    continue;
                append_fold(folds, opening.line, line);
                g_array_set_size(stack, i - 1);
                break;
            }
        }
        advance_marker(source, iter, markers[next]);
    }
    if (folds->len > FOLD_RANGE_LIMIT)
        return NULL;
    g_array_sort(folds, fold_order);
    return g_steal_pointer(&folds);
}

/* CUPL and BeebAsm support both brace blocks and lexer-marked directives. */
static GArray *find_folds(GtkSourceBuffer *source)
{
    /* Avoid forcing highlighting on exceptionally long single lines. */
    GtkTextIter line;
    gtk_text_buffer_get_start_iter(GTK_TEXT_BUFFER(source), &line);
    do {
        if (gtk_text_iter_get_chars_in_line(&line) > FOLD_LINE_CHAR_LIMIT)
            return NULL;
    } while (gtk_text_iter_forward_line(&line));

    GtkSourceLanguage *language = gtk_source_buffer_get_language(source);
    if (!uses_brace_folds(language))
        return find_marker_folds(source);

    g_autoptr(GArray) folds = find_brace_folds(source, language);
    if (!folds)
        return NULL;
    if (g_str_equal(gtk_source_language_get_id(language), "cupl") ||
        g_str_equal(gtk_source_language_get_id(language), "beebasm")) {
        g_autoptr(GArray) directives = find_marker_folds(source);
        if (!directives || directives->len > FOLD_RANGE_LIMIT - folds->len)
            return NULL;
        if (directives->len)
            g_array_append_vals(folds, directives->data, directives->len);
        g_array_sort(folds, fold_order);
    }
    return g_steal_pointer(&folds);
}

/* Track or clear a collapsed region with a text mark that follows edits. */
static void set_fold(Folding *state, Fold *fold, gboolean collapsed)
{
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(state->buffer);
    if (collapsed && !fold->collapsed) {
        GtkTextIter first;
        gtk_text_buffer_get_iter_at_line(buffer, &first, fold->first);
        fold->collapsed = gtk_text_buffer_create_mark(buffer, NULL, &first, FALSE);
    } else if (!collapsed && fold->collapsed) {
        gtk_text_buffer_delete_mark(buffer, fold->collapsed);
        fold->collapsed = NULL;
    }
}

/* Resolve a hidden span without changing the line-based rules for custom profiles. */
static void fold_body(GtkTextBuffer *buffer, const Fold *fold, GtkTextIter *first, GtkTextIter *end)
{
    if (fold->body_start >= 0) {
        gtk_text_buffer_get_iter_at_offset(buffer, first, fold->body_start);
        gtk_text_buffer_get_iter_at_offset(buffer, end, fold->body_end);
    } else {
        gtk_text_buffer_get_iter_at_line(buffer, first, fold->first + 1);
        gtk_text_buffer_get_iter_at_line(buffer, end, fold->last);
    }
}

/* Test both hidden spans, including an opening brace on the header line. */
static gboolean fold_hides(GtkTextBuffer *buffer, const Fold *fold, const GtkTextIter *position)
{
    GtkTextIter first, end;
    fold_body(buffer, fold, &first, &end);
    int offset = gtk_text_iter_get_offset(position);
    return gtk_text_iter_in_range(position, &first, &end) ||
           (offset >= fold->brace_start && offset < fold->brace_end);
}

/*
 * Reapply invisibility tags to collapsed interiors and keep the cursor
 * visible.
 */
static void apply_folds(Folding *state)
{
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(state->buffer);
    GtkTextIter first, end, cursor;
    gtk_text_buffer_get_bounds(buffer, &first, &end);
    gtk_text_buffer_remove_tag(buffer, state->hidden, &first, &end);
    gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
    g_autoptr(GArray) spans = g_array_new(FALSE, FALSE, sizeof(FoldSpan));
    for (guint i = 0; i < state->folds->len; ++i) {
        Fold fold = g_array_index(state->folds, Fold, i);
        if (!fold.collapsed)
            continue;
        fold_body(buffer, &fold, &first, &end);
        if (fold_hides(buffer, &fold, &cursor)) {
            gtk_text_buffer_get_iter_at_line(buffer, &cursor, fold.first);
            gtk_text_buffer_place_cursor(buffer, &cursor);
        }
        FoldSpan span = {gtk_text_iter_get_offset(&first), gtk_text_iter_get_offset(&end)};
        g_array_append_val(spans, span);
        if (fold.brace_end > fold.brace_start) {
            FoldSpan brace = {fold.brace_start, fold.brace_end};
            g_array_append_val(spans, brace);
        }
    }
    size_t count = fold_merge_spans((FoldSpan *)spans->data, spans->len);
    for (size_t i = 0; i < count; ++i) {
        FoldSpan span = g_array_index(spans, FoldSpan, i);
        gtk_text_buffer_get_iter_at_offset(buffer, &first, span.start);
        gtk_text_buffer_get_iter_at_offset(buffer, &end, span.end);
        gtk_text_buffer_apply_tag(buffer, state->hidden, &first, &end);
    }
    gtk_source_gutter_renderer_queue_draw(state->renderer);
}

/* Check whether the active syntax language advertises fold markers. */
static gboolean supports_folding(GtkSourceBuffer *buffer)
{
    GtkSourceLanguage *language = gtk_source_buffer_get_language(buffer);
    return language && (uses_brace_folds(language) ||
                        gtk_source_language_get_metadata(language, "tarbo-foldable"));
}

/*
 * Recompute fold ranges and carry forward collapse state for surviving
 * openings.
 */
static gboolean rebuild_folds(gpointer data)
{
    Folding *state = data;
    state->idle = 0;
    gboolean enabled = supports_folding(state->buffer);
    /*
     * The saved text marks have already moved with edits. Use their current
     * lines to restore collapse state in the new ranges.
     */
    g_autoptr(GHashTable) collapsed = g_hash_table_new(g_direct_hash, g_direct_equal);
    for (guint i = 0; i < state->folds->len; ++i) {
        Fold *fold = &g_array_index(state->folds, Fold, i);
        if (fold->collapsed) {
            GtkTextIter iter;
            gtk_text_buffer_get_iter_at_mark(GTK_TEXT_BUFFER(state->buffer), &iter, fold->collapsed);
            g_hash_table_add(collapsed, GINT_TO_POINTER(gtk_text_iter_get_line(&iter)));
            set_fold(state, fold, FALSE);
        }
    }
    g_array_unref(state->folds);
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(state->buffer);
    state->limited = enabled && !fold_scan_allowed(gtk_text_buffer_get_char_count(buffer),
                                                gtk_text_buffer_get_line_count(buffer));
    state->folds = enabled && !state->limited ? find_folds(state->buffer) : NULL;
    if (!state->folds) {
        state->limited = enabled;
        state->folds = g_array_new(FALSE, FALSE, sizeof(Fold));
    }
    for (guint i = 0; i < state->folds->len; ++i) {
        Fold *fold = &g_array_index(state->folds, Fold, i);
        if (g_hash_table_remove(collapsed, GINT_TO_POINTER(fold->first)))
            set_fold(state, fold, TRUE);
    }
    gtk_source_gutter_renderer_set_visible(state->renderer, state->folds->len > 0);
    apply_folds(state);
    return G_SOURCE_REMOVE;
}

/* Coalesce fold updates; for large buffers wait until typing pauses. */
static void schedule_rebuild(Folding *state)
{
    gboolean large = gtk_text_buffer_get_char_count(GTK_TEXT_BUFFER(state->buffer)) > 250000;
    if (large && state->idle) {
        g_source_remove(state->idle);
        state->idle = 0;
    }
    if (!state->idle)
        state->idle = g_timeout_add(large ? 400 : 120, rebuild_folds, state);
}

/* Schedule an update after editing a document with a foldable language. */
static void changed(GtkTextBuffer *buffer, gpointer data)
{
    Folding *state = data;
    if (!supports_folding(GTK_SOURCE_BUFFER(buffer)))
        return;
    if (!fold_scan_allowed(gtk_text_buffer_get_char_count(buffer), gtk_text_buffer_get_line_count(buffer))) {
        if (state->idle) {
            g_source_remove(state->idle);
            state->idle = 0;
        }
        if (!state->limited || state->folds->len) {
            /* Expand immediately instead of waiting for a typing pause. */
            for (guint i = 0; i < state->folds->len; ++i)
                set_fold(state, &g_array_index(state->folds, Fold, i), FALSE);
            g_array_set_size(state->folds, 0);
            state->limited = TRUE;
            gtk_source_gutter_renderer_set_visible(state->renderer, FALSE);
            apply_folds(state);
        }
        return;
    }
    schedule_rebuild(state);
}

/* Discard the previous language's collapsed state and schedule a fresh scan. */
static void language_changed(GObject *buffer, GParamSpec *property, gpointer data)
{
    (void)buffer;
    (void)property;
    Folding *state = data;
    for (guint i = 0; i < state->folds->len; ++i)
        set_fold(state, &g_array_index(state->folds, Fold, i), FALSE);
    apply_folds(state);
    schedule_rebuild(state);
}

/* Find the fold associated with a given gutter line. */
static Fold *fold_at(Folding *state, const GtkTextIter *iter)
{
    int line = gtk_text_iter_get_line(iter);
    guint left = 0, right = state->folds->len;
    while (left < right) {
        guint middle = left + (right - left) / 2;
        if (g_array_index(state->folds, Fold, middle).first < line)
            left = middle + 1;
        else
            right = middle;
    }
    if (left < state->folds->len && g_array_index(state->folds, Fold, left).first == line)
        return &g_array_index(state->folds, Fold, left);
    return NULL;
}

/* Set the gutter marker for the fold at the line GTK is drawing. */
static void gutter_data(GtkSourceGutterRenderer *renderer, GtkTextIter *start, GtkTextIter *end,
                        GtkSourceGutterRendererState flags, gpointer data)
{
    (void)end;
    (void)flags;
    Folding *state = data;
    Fold *fold = state->idle ? NULL : fold_at(state, start);
    const char *marker = fold ? (fold->collapsed ? "[+]" : "[−]") : "";
    gtk_source_gutter_renderer_text_set_text(GTK_SOURCE_GUTTER_RENDERER_TEXT(renderer), marker, -1);
}

/* Tell GTK whether the gutter cell can toggle a fold. */
static gboolean gutter_activatable(GtkSourceGutterRenderer *renderer, GtkTextIter *iter,
                                   GdkRectangle *area, GdkEvent *event, gpointer data)
{
    (void)renderer;
    (void)area;
    guint button;
    Folding *state = data;
    return !state->idle && gdk_event_get_button(event, &button) && button == 1 && fold_at(state, iter);
}

/* Toggle the clicked fold and update the hidden text tags. */
static void gutter_activate(GtkSourceGutterRenderer *renderer, GtkTextIter *iter,
                            GdkRectangle *area, GdkEvent *event, gpointer data)
{
    if (!gutter_activatable(renderer, iter, area, event, data))
        return;
    Folding *state = data;
    Fold *fold = fold_at(state, iter);
    set_fold(state, fold, !fold->collapsed);
    apply_folds(state);
}

/*
 * Cancel pending work, disconnect signals, and release fold marks and owned
 * objects.
 */
static void folding_free(gpointer data)
{
    Folding *state = data;
    if (state->idle)
        g_source_remove(state->idle);
    g_signal_handlers_disconnect_by_data(state->buffer, state);
    g_signal_handlers_disconnect_by_data(state->renderer, state);
    for (guint i = 0; i < state->folds->len; ++i)
        set_fold(state, &g_array_index(state->folds, Fold, i), FALSE);
    g_array_unref(state->folds);
    gtk_text_tag_table_remove(gtk_text_buffer_get_tag_table(GTK_TEXT_BUFFER(state->buffer)), state->hidden);
    g_object_unref(state->renderer);
    g_object_unref(state->buffer);
    g_free(state);
}

/* Clear the per-view folding state when the source view is destroyed. */
static void view_destroyed(GtkWidget *view)
{
    g_object_set_data(G_OBJECT(view), "tarboedit-folding", NULL);
}

/*
 * Install the fold gutter renderer and connect the signals for keeping it up
 * to date.
 */
void folding_attach(GtkSourceView *view)
{
    Folding *state = g_new0(Folding, 1);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    state->buffer = g_object_ref(GTK_SOURCE_BUFFER(buffer));
    state->hidden = gtk_text_buffer_create_tag(buffer, NULL, "invisible", TRUE, NULL);
    state->folds = g_array_new(FALSE, FALSE, sizeof(Fold));
    state->renderer = g_object_ref_sink(gtk_source_gutter_renderer_text_new());
    gtk_source_gutter_renderer_set_alignment(state->renderer, 0.5, 0.5);
    gtk_source_gutter_insert(gtk_source_view_get_gutter(view, GTK_TEXT_WINDOW_LEFT), state->renderer, -10);
    int width, height;
    gtk_source_gutter_renderer_text_measure(GTK_SOURCE_GUTTER_RENDERER_TEXT(state->renderer),
                                            "[−]", &width, &height);
    gtk_source_gutter_renderer_set_size(state->renderer, MAX(width + 6, 24));
    gtk_source_gutter_renderer_set_visible(state->renderer, FALSE);
    g_object_set_data_full(G_OBJECT(view), "tarboedit-folding", state, folding_free);
    g_signal_connect(view, "destroy", G_CALLBACK(view_destroyed), NULL);
    g_signal_connect(buffer, "changed", G_CALLBACK(changed), state);
    g_signal_connect(buffer, "notify::language", G_CALLBACK(language_changed), state);
    g_signal_connect(state->renderer, "query-data", G_CALLBACK(gutter_data), state);
    g_signal_connect(state->renderer, "query-activatable", G_CALLBACK(gutter_activatable), state);
    g_signal_connect(state->renderer, "activate", G_CALLBACK(gutter_activate), state);
}

/* Flush a delayed fold scan before acting on the current fold list. */
static void rebuild_if_pending(Folding *state)
{
    if (state->idle) {
        g_source_remove(state->idle);
        rebuild_folds(state);
    }
}

/* Collapse or expand all folds in the view, then refresh the hidden ranges. */
gboolean folding_set_all(GtkSourceView *view, gboolean collapsed)
{
    Folding *state = g_object_get_data(G_OBJECT(view), "tarboedit-folding");
    if (!state)
        return TRUE;
    if (collapsed) {
        rebuild_if_pending(state);
        if (state->limited)
            return FALSE;
    }
    for (guint i = 0; i < state->folds->len; ++i)
        set_fold(state, &g_array_index(state->folds, Fold, i), collapsed);
    apply_folds(state);
    return TRUE;
}

/* Expand folds that would hide a requested search or navigation position. */
void folding_reveal(GtkSourceView *view, const GtkTextIter *position)
{
    Folding *state = g_object_get_data(G_OBJECT(view), "tarboedit-folding");
    if (!state)
        return;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(state->buffer);
    gboolean has_collapsed = FALSE;
    for (guint i = 0; i < state->folds->len; ++i) {
        if (g_array_index(state->folds, Fold, i).collapsed) {
            has_collapsed = TRUE;
            break;
        }
    }
    if (!has_collapsed)
        return;
    rebuild_if_pending(state);
    gboolean changed_visibility = FALSE;
    for (guint i = 0; i < state->folds->len; ++i) {
        Fold *fold = &g_array_index(state->folds, Fold, i);
        if (fold->collapsed && fold_hides(buffer, fold, position)) {
            set_fold(state, fold, FALSE);
            changed_visibility = TRUE;
        }
    }
    if (changed_visibility)
        apply_folds(state);
}
