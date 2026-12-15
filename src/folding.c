/*
 * Code folding for GtkSourceView. Generated syntax contexts identify
 * delimiter markers. This module pairs them, adds gutter controls, and hides
 * folded interiors using text tags without changing the document.
 */

#include "folding.h"

#define FOLD_START "tarbo-fold-start"
#define FOLD_END "tarbo-fold-end"
#define RULE_PREFIX "tarbo-fold-rule-"

typedef struct {
    int line;
    const char *rule;
} Opening;

typedef struct {
    int first, last;
    GtkTextMark *collapsed;
} Fold;

typedef struct {
    GtkSourceBuffer *buffer;
    GtkSourceGutterRenderer *renderer;
    GtkTextTag *hidden;
    GArray *folds;
    guint idle;
} Folding;

/*
 * Find the enclosing fold rule from the syntax context classes at an
 * iterator.
 */
static const char *fold_rule(GtkSourceBuffer *buffer, const GtkTextIter *iter)
{
    g_auto(GStrv) classes = gtk_source_buffer_get_context_classes_at_iter(buffer, iter);
    for (guint i = 0; classes && classes[i]; ++i) {
        /*
         * Interned classes outlive the temporary string list and can be
         * compared by pointer.
         */
        if (g_str_has_prefix(classes[i], RULE_PREFIX))
            return g_intern_string(classes[i]);
    }
    return NULL;
}

/* Advance to the next start or end marker, or set the iterator to buffer end. */
static void advance_marker(GtkSourceBuffer *buffer, GtkTextIter *iter, const char *marker)
{
    if (gtk_source_buffer_iter_has_context_class(buffer, iter, marker)) {
        const char *rule = fold_rule(buffer, iter);
        GtkSourceLanguage *language = gtk_source_buffer_get_language(buffer);
        g_autofree char *key = rule ? g_strconcat(marker, "-", rule + strlen(RULE_PREFIX), NULL) : NULL;
        const char *length = key && language ? gtk_source_language_get_metadata(language, key) : NULL;
        /*
         * Marker lengths distinguish adjacent identical markers whose syntax
         * classes may form one continuous range.
         */
        int count = length ? (int)g_ascii_strtoll(length, NULL, 10) : 0;
        if (count > 0)
            gtk_text_iter_forward_chars(iter, count);
        else
            gtk_source_buffer_iter_forward_to_context_class_toggle(buffer, iter, marker);
    }
    if (!gtk_source_buffer_iter_has_context_class(buffer, iter, marker) &&
        !gtk_source_buffer_iter_forward_to_context_class_toggle(buffer, iter, marker))
        gtk_text_buffer_get_end_iter(GTK_TEXT_BUFFER(buffer), iter);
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

/* Pair highlighted opening and closing markers into foldable line ranges. */
static GArray *find_folds(GtkSourceBuffer *source)
{
    GtkTextIter open, close, end;
    GtkTextBuffer *buffer = GTK_TEXT_BUFFER(source);
    gtk_text_buffer_get_bounds(buffer, &open, &end);
    gtk_source_buffer_ensure_highlight(source, &open, &end);
    close = open;
    if (!gtk_source_buffer_iter_has_context_class(source, &open, FOLD_START))
        advance_marker(source, &open, FOLD_START);
    if (!gtk_source_buffer_iter_has_context_class(source, &close, FOLD_END))
        advance_marker(source, &close, FOLD_END);

    GArray *folds = g_array_new(FALSE, FALSE, sizeof(Fold));
    g_autoptr(GArray) stack = g_array_new(FALSE, FALSE, sizeof(Opening));
    while (!gtk_text_iter_is_end(&open) || !gtk_text_iter_is_end(&close)) {
        if (gtk_text_iter_compare(&open, &close) < 0) {
            Opening opening = {gtk_text_iter_get_line(&open), fold_rule(source, &open)};
            g_array_append_val(stack, opening);
            advance_marker(source, &open, FOLD_START);
            continue;
        }
        const char *rule = fold_rule(source, &close);
        for (guint i = stack->len; i > 0; --i) {
            Opening opening = g_array_index(stack, Opening, i - 1);
            if (opening.rule != rule)
                continue;
            Fold fold = {opening.line, gtk_text_iter_get_line(&close), NULL};
            if (fold.last > fold.first + 1)
                g_array_append_val(folds, fold);
            g_array_set_size(stack, i - 1);
            break;
        }
        advance_marker(source, &close, FOLD_END);
    }
    g_array_sort(folds, fold_order);
    return folds;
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
    for (guint i = 0; i < state->folds->len; ++i) {
        Fold fold = g_array_index(state->folds, Fold, i);
        if (!fold.collapsed)
            continue;
        gtk_text_buffer_get_iter_at_line(buffer, &first, fold.first + 1);
        gtk_text_buffer_get_iter_at_line(buffer, &end, fold.last);
        if (gtk_text_iter_in_range(&cursor, &first, &end)) {
            gtk_text_buffer_get_iter_at_line(buffer, &cursor, fold.first);
            gtk_text_buffer_place_cursor(buffer, &cursor);
        }
        gtk_text_buffer_apply_tag(buffer, state->hidden, &first, &end);
    }
    gtk_source_gutter_renderer_queue_draw(state->renderer);
}

/* Check whether the active syntax language advertises fold markers. */
static gboolean supports_folding(GtkSourceBuffer *buffer)
{
    GtkSourceLanguage *language = gtk_source_buffer_get_language(buffer);
    return language && gtk_source_language_get_metadata(language, "tarbo-foldable");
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
    state->folds = enabled ? find_folds(state->buffer) : g_array_new(FALSE, FALSE, sizeof(Fold));
    for (guint i = 0; i < state->folds->len; ++i) {
        Fold *fold = &g_array_index(state->folds, Fold, i);
        if (g_hash_table_remove(collapsed, GINT_TO_POINTER(fold->first)))
            set_fold(state, fold, TRUE);
    }
    gtk_source_gutter_renderer_set_visible(state->renderer, state->folds->len > 0);
    apply_folds(state);
    return G_SOURCE_REMOVE;
}

/* Coalesce fold updates into one delayed rebuild. */
static void schedule_rebuild(Folding *state)
{
    if (!state->idle)
        state->idle = g_timeout_add(120, rebuild_folds, state);
}

/* Schedule an update after editing a document with a foldable language. */
static void changed(GtkTextBuffer *buffer, gpointer data)
{
    if (supports_folding(GTK_SOURCE_BUFFER(buffer)))
        schedule_rebuild(data);
}

/* Discard the previous language's collapsed state and schedule a fresh scan. */
static void language_changed(GObject *buffer, GParamSpec *property, gpointer data)
{
    (void)buffer;
    (void)property;
    Folding *state = data;
    for (guint i = 0; i < state->folds->len; ++i)
        set_fold(state, &g_array_index(state->folds, Fold, i), FALSE);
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
    gtk_source_gutter_renderer_pixbuf_set_icon_name(GTK_SOURCE_GUTTER_RENDERER_PIXBUF(renderer),
        fold ? (fold->collapsed ? "pan-end-symbolic" : "pan-down-symbolic") : NULL);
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
    state->renderer = g_object_ref_sink(gtk_source_gutter_renderer_pixbuf_new());
    gtk_source_gutter_renderer_set_size(state->renderer, 15);
    gtk_source_gutter_renderer_set_visible(state->renderer, FALSE);
    gtk_source_gutter_insert(gtk_source_view_get_gutter(view, GTK_TEXT_WINDOW_LEFT), state->renderer, -10);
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
void folding_set_all(GtkSourceView *view, gboolean collapsed)
{
    Folding *state = g_object_get_data(G_OBJECT(view), "tarboedit-folding");
    rebuild_if_pending(state);
    for (guint i = 0; i < state->folds->len; ++i)
        set_fold(state, &g_array_index(state->folds, Fold, i), collapsed);
    apply_folds(state);
}

/* Expand folds that would hide a requested search or navigation position. */
void folding_reveal(GtkSourceView *view, const GtkTextIter *position)
{
    Folding *state = g_object_get_data(G_OBJECT(view), "tarboedit-folding");
    int line = gtk_text_iter_get_line(position);
    rebuild_if_pending(state);
    gboolean changed_visibility = FALSE;
    for (guint i = 0; i < state->folds->len; ++i) {
        Fold *fold = &g_array_index(state->folds, Fold, i);
        if (fold->collapsed && fold->first < line && line < fold->last) {
            set_fold(state, fold, FALSE);
            changed_visibility = TRUE;
        }
    }
    if (changed_visibility)
        apply_folds(state);
}
