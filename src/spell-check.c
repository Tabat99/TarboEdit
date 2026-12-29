/*
 * Spelling is separate from source-language selection. A window owns the
 * lazily loaded packs; every document owns its underline tag and scan state.
 * Live scans cover the visible region in small idle slices; explicit checks
 * cover the document or selection without holding stale GtkTextIters.
 */
#include "spell-check.h"
#include "spell-dictionary.h"
#include "dictionary-changes.h"
#include "dictionary-manager.h"
#include "dictionary-archive.h"
#include "dialog-chrome.h"
#include "editor-toast.h"
#include "tabs.h"
#include <glib/gstdio.h>
#include <string.h>

#define GROUP "Spelling"
enum { LIVE_DELAY = 260, SCAN_CHARS = 2048, TOKEN_CHARS = 128, ADDRESS_CHARS = 256 };

typedef struct {
    char *id;
    gboolean present;
    SpellDictionary *dict;
    GHashTable *changes;
} PackSlot;

typedef struct {
    char *root;
    GMenu *languages;
    GPtrArray *slots;
    char *shortcuts[4];
    gboolean enabled;
} SpellState;

/* Append-only slots keep document and context-menu indices stable on rescan. */
static PackSlot *slot(SpellState *ss, guint index)
{
    return g_ptr_array_index(ss->slots, index);
}
static void free_slot(gpointer data)
{
    PackSlot *p = data;
    spell_dictionary_free(p->dict);
    g_clear_pointer(&p->changes, g_hash_table_unref);
    g_free(p->id);
    g_free(p);
}
static const char *slot_id(SpellState *ss, int index)
{
    return ss && index >= 0 && (guint)index < ss->slots->len ? slot(ss, (guint)index)->id : NULL;
}

typedef struct {
    Document *doc;
    GtkTextTag *tag;
    GtkAdjustment *vertical;
    GHashTable *ignored, *once;
    int pack, start, position, end, popup_offset;
    guint source;
    guint64 generation;
    gboolean live, manual, skip_token;
} SpellDocument;

static SpellState *state(Editor *editor) { return editor->spelling; }
static SpellDocument *spelling(Document *doc) { return doc ? doc->spelling : NULL; }
static GKeyFile *settings(Editor *editor) { return preferences_key_file(editor->preferences); }
static void queue_live(SpellDocument *sd);
static void refresh_documents(Editor *editor);
static void rebuild_language_menu(SpellState *ss);

static gboolean pref_bool(Editor *editor, const char *key, gboolean fallback)
{
    g_autoptr(GError) error = NULL;
    gboolean value = g_key_file_get_boolean(settings(editor), GROUP, key, &error);
    return error ? fallback : value;
}

static gboolean save_value(Editor *editor, const char *group, const char *key, const char *value)
{
    GKeyFile *prefs = settings(editor);
    g_autofree char *old = g_key_file_get_value(prefs, group, key, NULL);
    if (value)
        g_key_file_set_value(prefs, group, key, value);
    else
        g_key_file_remove_key(prefs, group, key, NULL);
    if (editor_save_preferences(editor))
        return TRUE;
    if (old)
        g_key_file_set_value(prefs, group, key, old);
    else
        g_key_file_remove_key(prefs, group, key, NULL);
    return FALSE;
}

static int pack_index(SpellState *ss, const char *id)
{
    for (guint i = 0; i < ss->slots->len; ++i)
        if (g_strcmp0(id, slot_id(ss, i)) == 0)
            return (int)i;
    return -1;
}

static gboolean master_enabled(Editor *editor)
{
    return state(editor) && state(editor)->enabled;
}

static gboolean pack_available(SpellState *ss, int pack)
{
    return ss && pack >= 0 && (guint)pack < ss->slots->len && slot(ss, pack)->present;
}

static int default_pack(Editor *editor)
{
    SpellState *ss = state(editor);
    g_autofree char *id = g_key_file_get_string(settings(editor), GROUP, "Dictionary", NULL);
    int chosen = pack_index(ss, id);
    if (pack_available(ss, chosen))
        return chosen;
    for (guint i = 0; i < ss->slots->len; ++i)
        if (pack_available(ss, i))
            return i;
    return -1;
}

static SpellDictionary *load_pack(SpellDocument *sd, gboolean report)
{
    SpellState *ss = state(sd->doc->editor);
    if (!pack_available(ss, sd->pack))
        return NULL;
    if (!slot(ss, sd->pack)->dict) {
        g_autoptr(GError) error = NULL;
        slot(ss, sd->pack)->dict = spell_dictionary_open(ss->root, slot_id(state(sd->doc->editor), sd->pack), &error);
        if (!slot(ss, sd->pack)->dict) {
            /* Do not repeatedly parse a bad pack on every keystroke.
             * A manual rescan makes it available again after repair. */
            slot(ss, sd->pack)->present = FALSE;
            rebuild_language_menu(ss);
            spell_check_refresh(sd->doc->editor);
            if (report)
                editor_show_error(sd->doc->editor, "Could not load dictionary",
                                  error ? error->message : "Unknown dictionary error");
            else
                g_warning("Could not load spelling dictionary: %s", error ? error->message : "unknown error");
            return NULL;
        }
    }
    return slot(ss, sd->pack)->dict;
}

static GtkTextBuffer *buffer(SpellDocument *sd) { return GTK_TEXT_BUFFER(sd->doc->buffer); }

static void clear_marks(SpellDocument *sd)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer(sd), &start, &end);
    gtk_text_buffer_remove_tag(buffer(sd), sd->tag, &start, &end);
}

static void cancel_scan(SpellDocument *sd)
{
    if (sd->source) {
        g_source_remove(sd->source);
        sd->source = 0;
    }
}

static PangoUnderline underline_style(Editor *editor)
{
    g_autofree char *style = g_key_file_get_string(settings(editor), GROUP, "UnderlineStyle", NULL);
    if (g_strcmp0(style, "single") == 0)
        return PANGO_UNDERLINE_SINGLE;
    if (g_strcmp0(style, "double") == 0)
        return PANGO_UNDERLINE_DOUBLE;
    return PANGO_UNDERLINE_ERROR;
}

static GdkRGBA underline_colour(Editor *editor)
{
    GdkRGBA colour;
    g_autofree char *value = g_key_file_get_string(settings(editor), GROUP, "UnderlineColour", NULL);
    if (!value || !gdk_rgba_parse(&colour, value))
        gdk_rgba_parse(&colour, "#df4545");
    colour.alpha = 1.0;
    return colour;
}

static void style_tag(SpellDocument *sd)
{
    GdkRGBA colour = underline_colour(sd->doc->editor);
    g_object_set(sd->tag, "underline", underline_style(sd->doc->editor),
                 "underline-rgba", &colour, NULL);
    GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer(sd));
    gtk_text_tag_set_priority(sd->tag, gtk_text_tag_table_get_size(table) - 1);
}

static gboolean token_char(gunichar c)
{
    return g_unichar_isalnum(c) || g_unichar_ismark(c) ||
           c == '_' || c == '\'' || c == 0x2019;
}

static gboolean quote(gunichar c) { return c == '\'' || c == 0x2019; }

static void trim_quotes(GtkTextIter *start, GtkTextIter *end)
{
    while (gtk_text_iter_compare(start, end) < 0 && quote(gtk_text_iter_get_char(start)))
        gtk_text_iter_forward_char(start);
    while (gtk_text_iter_compare(start, end) < 0) {
        GtkTextIter previous = *end;
        gtk_text_iter_backward_char(&previous);
        if (!quote(gtk_text_iter_get_char(&previous)))
            break;
        *end = previous;
    }
}

/* The token must belong to prose, or a syntax context explicitly identified
 * as a comment/string. Respect GtkSourceView's no-spell-check context. */
static gboolean check_context(SpellDocument *sd, const GtkTextIter *iter)
{
    GtkSourceBuffer *source = sd->doc->buffer;
    if (gtk_source_buffer_iter_has_context_class(source, iter, "no-spell-check"))
        return FALSE;
    GtkSourceLanguage *lang = gtk_source_buffer_get_language(source);
    const char *id = lang ? gtk_source_language_get_id(lang) : NULL;
    if (!id || g_str_equal(id, "markdown") || g_str_equal(id, "text"))
        return TRUE;
    return (pref_bool(sd->doc->editor, "Comments", TRUE) &&
            gtk_source_buffer_iter_has_context_class(source, iter, "comment")) ||
           (pref_bool(sd->doc->editor, "Strings", TRUE) &&
            gtk_source_buffer_iter_has_context_class(source, iter, "string"));
}

/* Avoid checking words within a URL or email, with bounded lookaround. */
static gboolean in_address(const GtkTextIter *first, const GtkTextIter *last)
{
    GtkTextIter a = *first, b = *last;
    for (int i = 0; i < ADDRESS_CHARS && !gtk_text_iter_is_start(&a); ++i) {
        GtkTextIter p = a;
        gtk_text_iter_backward_char(&p);
        if (g_unichar_isspace(gtk_text_iter_get_char(&p)))
            break;
        a = p;
    }
    for (int i = 0; i < ADDRESS_CHARS && !gtk_text_iter_is_end(&b) &&
         !g_unichar_isspace(gtk_text_iter_get_char(&b)); ++i)
        gtk_text_iter_forward_char(&b);
    g_autofree char *text = gtk_text_iter_get_text(&a, &b);
    return strstr(text, "://") || strstr(text, "www.") || strchr(text, '@');
}

static const char *user_rule(SpellState *ss, int pack, const char *word)
{
    return ss && pack >= 0 && (guint)pack < ss->slots->len && slot(ss, pack)->changes ?
           g_hash_table_lookup(slot(ss, pack)->changes, word) : NULL;
}

static gboolean correct(SpellDocument *sd, SpellDictionary *dict, const char *word, int offset)
{
    if (!spell_dictionary_word_valid(word) || g_hash_table_contains(sd->ignored, word) ||
        g_strcmp0(g_hash_table_lookup(sd->once, GINT_TO_POINTER(offset)), word) == 0)
        return TRUE;
    const char *rule = user_rule(state(sd->doc->editor), sd->pack, word);
    if (rule)
        return g_str_equal(rule, DICTIONARY_ACCEPT);
    return spell_dictionary_correct(dict, word);
}

static gboolean scan_slice(gpointer data)
{
    SpellDocument *sd = data;
    SpellState *ss = state(sd->doc->editor);
    if (!ss || !ss->enabled || !pack_available(ss, sd->pack) || !slot(ss, sd->pack)->dict) {
        sd->source = 0;
        return G_SOURCE_REMOVE;
    }
    SpellDictionary *dict = slot(ss, sd->pack)->dict;
    GtkTextIter iter, limit;
    gtk_text_buffer_get_iter_at_offset(buffer(sd), &iter, sd->position);
    int slice_end = sd->position + MIN(sd->end - sd->position, SCAN_CHARS);
    gtk_text_buffer_get_iter_at_offset(buffer(sd), &limit, slice_end);
    if (gtk_source_buffer_get_language(sd->doc->buffer))
        gtk_source_buffer_ensure_highlight(sd->doc->buffer, &iter, &limit);
    const gint64 deadline = g_get_monotonic_time() + 6000;
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark(buffer(sd), &cursor, gtk_text_buffer_get_insert(buffer(sd)));
    while (gtk_text_iter_get_offset(&iter) < slice_end && !gtk_text_iter_is_end(&iter)) {
        if (!token_char(gtk_text_iter_get_char(&iter))) {
            sd->skip_token = FALSE;
            gtk_text_iter_forward_char(&iter);
        } else {
            GtkTextIter start = iter;
            int n = 0;
            while (!gtk_text_iter_is_end(&iter) && token_char(gtk_text_iter_get_char(&iter)) &&
                   gtk_text_iter_get_offset(&iter) < sd->end && n < TOKEN_CHARS + 1) {
                gtk_text_iter_forward_char(&iter);
                ++n;
            }
            gboolean continues = !gtk_text_iter_is_end(&iter) && token_char(gtk_text_iter_get_char(&iter));
            if (!sd->skip_token && !continues && n <= TOKEN_CHARS) {
                GtkTextIter end = iter;
                trim_quotes(&start, &end);
                if (gtk_text_iter_compare(&start, &end) < 0 && check_context(sd, &start) &&
                    (sd->manual || gtk_text_iter_compare(&cursor, &start) < 0 ||
                     gtk_text_iter_compare(&cursor, &end) > 0) && !in_address(&start, &end)) {
                    g_autofree char *word = gtk_text_iter_get_text(&start, &end);
                    if (!correct(sd, dict, word, gtk_text_iter_get_offset(&start)))
                        gtk_text_buffer_apply_tag(buffer(sd), sd->tag, &start, &end);
                }
            }
            sd->skip_token = continues;
        }
        if (g_get_monotonic_time() >= deadline)
            break;
    }
    sd->position = gtk_text_iter_get_offset(&iter);
    if (sd->position >= sd->end || gtk_text_iter_is_end(&iter)) {
        sd->source = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void begin_scan(SpellDocument *sd, GtkTextIter start, GtkTextIter end, gboolean manual)
{
    cancel_scan(sd);
    clear_marks(sd);
    sd->manual = manual;
    sd->start = sd->position = gtk_text_iter_get_offset(&start);
    sd->end = gtk_text_iter_get_offset(&end);
    sd->skip_token = FALSE;
    if (sd->position > 0) {
        GtkTextIter previous = start;
        gtk_text_iter_backward_char(&previous);
        sd->skip_token = token_char(gtk_text_iter_get_char(&previous));
    }
    if (sd->position < sd->end)
        sd->source = g_idle_add_full(G_PRIORITY_LOW, scan_slice, sd, NULL);
}

static gboolean start_live(gpointer data)
{
    SpellDocument *sd = data;
    sd->source = 0;
    if (!master_enabled(sd->doc->editor) || !sd->live || sd->manual || !gtk_widget_get_mapped(GTK_WIDGET(sd->doc->view)) ||
        !load_pack(sd, FALSE))
        return G_SOURCE_REMOVE;
    GdkRectangle visible;
    GtkTextIter start, end;
    GtkTextView *view = GTK_TEXT_VIEW(sd->doc->view);
    gtk_text_view_get_visible_rect(view, &visible);
    /* Include full boundary lines so wrapping and scrolling never split words. */
    gtk_text_view_get_line_at_y(view, &start, visible.y, NULL);
    gtk_text_iter_set_line_offset(&start, 0);
    gtk_text_view_get_line_at_y(view, &end, visible.y + visible.height, NULL);
    gtk_text_iter_forward_to_line_end(&end);
    /* A pathological unwrapped line must not trigger a whole-file live scan. */
    int first = gtk_text_iter_get_offset(&start);
    int last = first + MIN(gtk_text_iter_get_offset(&end) - first, 65536);
    gtk_text_buffer_get_iter_at_offset(buffer(sd), &end, last);
    begin_scan(sd, start, end, FALSE);
    return G_SOURCE_REMOVE;
}

static void queue_live(SpellDocument *sd)
{
    if (!sd || !master_enabled(sd->doc->editor) || !sd->live || sd->manual || !gtk_widget_get_mapped(GTK_WIDGET(sd->doc->view)) ||
        !pack_available(state(sd->doc->editor), sd->pack))
        return;
    cancel_scan(sd);
    sd->source = g_timeout_add(LIVE_DELAY, start_live, sd);
}

static void changed(GtkTextBuffer *b, gpointer data)
{
    (void)b;
    SpellDocument *sd = data;
    ++sd->generation;
    g_hash_table_remove_all(sd->once);
    sd->popup_offset = -1;
    if (!master_enabled(sd->doc->editor))
        return;
    cancel_scan(sd);
    clear_marks(sd);
    sd->manual = FALSE;
    queue_live(sd);
}

static void cursor_moved(GObject *object, GParamSpec *property, gpointer data)
{
    (void)object; (void)property;
    queue_live(data);
}

static void scrolled(GtkAdjustment *adjustment, gpointer data)
{
    (void)adjustment;
    queue_live(data);
}

static void mapped(GtkWidget *widget, gpointer data)
{
    (void)widget;
    queue_live(data);
}

static void resized(GtkWidget *widget, GtkAllocation *allocation, gpointer data)
{
    (void)widget; (void)allocation;
    queue_live(data);
}

void spell_check_language_changed(Document *doc)
{
    SpellDocument *sd = spelling(doc);
    if (sd)
        changed(buffer(sd), sd);
}

/* Context menu replacements are validated against the original text, pack,
 * generation and still-open page after the menu is clicked. */
enum { REPLACE_WORD, IGNORE_ONCE, IGNORE_WORD, ADD_WORD };
typedef struct {
    GWeakRef page;
    guint64 generation;
    int start, end, pack, operation;
    char *word, *replacement;
} WordAction;

static void word_action_free(gpointer data, GClosure *closure)
{
    (void)closure;
    WordAction *a = data;
    g_weak_ref_clear(&a->page);
    g_free(a->word);
    g_free(a->replacement);
    g_free(a);
}

static void recheck(SpellDocument *sd)
{
    ++sd->generation;
    if (!master_enabled(sd->doc->editor))
        return;
    if (sd->manual && pack_available(state(sd->doc->editor), sd->pack)) {
        GtkTextIter start, end;
        gtk_text_buffer_get_iter_at_offset(buffer(sd), &start, sd->start);
        gtk_text_buffer_get_iter_at_offset(buffer(sd), &end, sd->end);
        begin_scan(sd, start, end, TRUE);
    } else {
        cancel_scan(sd);
        clear_marks(sd);
        queue_live(sd);
    }
}

static void refresh_documents(Editor *editor)
{
    if (!editor->notebook)
        return;
    for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
        SpellDocument *sd = spelling(document_at(editor, i));
        if (sd) {
            style_tag(sd);
            recheck(sd);
        }
    }
    spell_check_refresh(editor);
}

static void word_action(GtkMenuItem *item, gpointer data)
{
    (void)item;
    WordAction *a = data;
    g_autoptr(GtkWidget) page = g_weak_ref_get(&a->page);
    Document *doc = page ? g_object_get_data(G_OBJECT(page), "document") : NULL;
    SpellDocument *sd = spelling(doc);
    if (!sd || !master_enabled(doc->editor) || !tabs_page_is_open(doc->editor, page) || sd->generation != a->generation ||
        sd->pack != a->pack || !pack_available(state(doc->editor), sd->pack))
        return;
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_offset(buffer(sd), &start, a->start);
    gtk_text_buffer_get_iter_at_offset(buffer(sd), &end, a->end);
    g_autofree char *actual = gtk_text_iter_get_text(&start, &end);
    if (g_strcmp0(actual, a->word) != 0)
        return;
    if (a->operation == REPLACE_WORD) {
        if (!gtk_text_view_get_editable(GTK_TEXT_VIEW(doc->view)))
            return;
        gtk_text_buffer_begin_user_action(buffer(sd));
        if (gtk_text_buffer_delete_interactive(buffer(sd), &start, &end, TRUE))
            gtk_text_buffer_insert_interactive(buffer(sd), &start, a->replacement, -1, TRUE);
        gtk_text_buffer_end_user_action(buffer(sd));
    } else if (a->operation == IGNORE_ONCE) {
        g_hash_table_replace(sd->once, GINT_TO_POINTER(a->start), g_strdup(a->word));
        gtk_text_buffer_remove_tag(buffer(sd), sd->tag, &start, &end);
    } else if (a->operation == IGNORE_WORD) {
        g_hash_table_add(sd->ignored, g_strdup(a->word));
        recheck(sd);
    } else {
        Editor *editor = doc->editor;
        const char *id = slot_id(state(sd->doc->editor), sd->pack);
        g_autoptr(GError) error = NULL;
        g_autoptr(GHashTable) incoming = dictionary_changes_new();
        g_autoptr(GHashTable) rules = NULL;
        if (dictionary_changes_set(incoming, a->word, DICTIONARY_ACCEPT, &error))
            rules = dictionary_changes_update(editor->config_dir, id, settings(editor),
                NULL, incoming, DICTIONARY_CHANGES_MERGE_IMPORTED, &error);
        if (!rules) {
            editor_show_error(editor, "Could not save personal dictionary", error ? error->message : "Invalid rule.");
            return;
        }
        SpellState *ss = state(editor);
        g_clear_pointer(&slot(ss, sd->pack)->changes, g_hash_table_unref);
        slot(ss, sd->pack)->changes = g_steal_pointer(&rules);
        refresh_documents(editor);
    }
}

static void add_word_item(GtkMenuShell *menu, SpellDocument *sd, const char *label,
                          const char *word, const char *replacement, int op,
                          const GtkTextIter *start, const GtkTextIter *end)
{
    GtkWidget *item = gtk_menu_item_new_with_label(label);
    WordAction *a = g_new0(WordAction, 1);
    g_weak_ref_init(&a->page, G_OBJECT(sd->doc->page));
    a->generation = sd->generation;
    a->pack = sd->pack;
    a->start = gtk_text_iter_get_offset(start);
    a->end = gtk_text_iter_get_offset(end);
    a->operation = op;
    a->word = g_strdup(word);
    a->replacement = g_strdup(replacement);
    g_signal_connect_data(item, "activate", G_CALLBACK(word_action), a, word_action_free, 0);
    gtk_menu_shell_append(menu, item);
    gtk_widget_show(item);
}

static gboolean right_click(GtkWidget *widget, GdkEventButton *event, gpointer data)
{
    SpellDocument *sd = data;
    sd->popup_offset = -1;
    if (!master_enabled(sd->doc->editor))
        return GDK_EVENT_PROPAGATE;
    if (gdk_event_triggers_context_menu((GdkEvent *)event) &&
        event->window == gtk_text_view_get_window(GTK_TEXT_VIEW(widget), GTK_TEXT_WINDOW_TEXT)) {
        int x, y;
        GtkTextIter iter;
        gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(widget), GTK_TEXT_WINDOW_TEXT,
                                              (int)event->x, (int)event->y, &x, &y);
        if (gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(widget), &iter, x, y))
            sd->popup_offset = gtk_text_iter_get_offset(&iter);
    }
    return GDK_EVENT_PROPAGATE;
}

static void populate_popup(GtkTextView *view, GtkWidget *popup, gpointer data)
{
    (void)view;
    SpellDocument *sd = data;
    int offset = sd->popup_offset;
    sd->popup_offset = -1;
    SpellState *ss = state(sd->doc->editor);
    if (!GTK_IS_MENU(popup) || !ss || !ss->enabled || !pack_available(ss, sd->pack) || !slot(ss, sd->pack)->dict)
        return;
    GtkTextIter point, start, end;
    if (offset >= 0)
        gtk_text_buffer_get_iter_at_offset(buffer(sd), &point, offset);
    else
        gtk_text_buffer_get_iter_at_mark(buffer(sd), &point, gtk_text_buffer_get_insert(buffer(sd)));
    if (!gtk_text_iter_has_tag(&point, sd->tag))
        return;
    start = end = point;
    for (int n = 0; n <= TOKEN_CHARS && !gtk_text_iter_is_start(&start); ++n) {
        GtkTextIter previous = start;
        gtk_text_iter_backward_char(&previous);
        if (!token_char(gtk_text_iter_get_char(&previous)))
            break;
        start = previous;
    }
    for (int n = 0; n <= TOKEN_CHARS && !gtk_text_iter_is_end(&end) &&
         token_char(gtk_text_iter_get_char(&end)); ++n)
        gtk_text_iter_forward_char(&end);
    trim_quotes(&start, &end);
    g_autofree char *word = gtk_text_iter_get_text(&start, &end);
    if (!spell_dictionary_word_valid(word) || correct(sd, slot(ss, sd->pack)->dict, word, gtk_text_iter_get_offset(&start)))
        return;
    GtkWidget *item = gtk_menu_item_new_with_label("Spelling suggestions");
    GtkWidget *submenu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(item), submenu);
    const char *rule = user_rule(ss, sd->pack, word);
    const char *preferred = rule && g_str_has_prefix(rule, DICTIONARY_REPLACE) ?
                            rule + strlen(DICTIONARY_REPLACE) : NULL;
    guint count = 0;
    if (preferred) {
        add_word_item(GTK_MENU_SHELL(submenu), sd, preferred, word, preferred, REPLACE_WORD, &start, &end);
        ++count;
    }
    g_autoptr(GPtrArray) suggestions = spell_dictionary_suggest(slot(ss, sd->pack)->dict, word);
    for (guint i = 0; i < suggestions->len && count < 8; ++i) {
        const char *suggestion = g_ptr_array_index(suggestions, i);
        const char *target_rule = user_rule(ss, sd->pack, suggestion);
        if ((target_rule && !g_str_equal(target_rule, DICTIONARY_ACCEPT)) ||
            g_strcmp0(suggestion, preferred) == 0)
            continue;
        add_word_item(GTK_MENU_SHELL(submenu), sd, suggestion, word, suggestion, REPLACE_WORD, &start, &end);
        ++count;
    }
    if (!count) {
        GtkWidget *none = gtk_menu_item_new_with_label("No suggestions");
        gtk_widget_set_sensitive(none, FALSE);
        gtk_menu_shell_append(GTK_MENU_SHELL(submenu), none);
        gtk_widget_show(none);
    }
    GtkWidget *separator = gtk_separator_menu_item_new();
    gtk_menu_shell_append(GTK_MENU_SHELL(submenu), separator);
    gtk_widget_show(separator);
    add_word_item(GTK_MENU_SHELL(submenu), sd, "Ignore Once", word, NULL, IGNORE_ONCE, &start, &end);
    add_word_item(GTK_MENU_SHELL(submenu), sd, "Ignore All (This Tab)", word, NULL, IGNORE_WORD, &start, &end);
    add_word_item(GTK_MENU_SHELL(submenu), sd, "Add to Personal Dictionary", word, NULL, ADD_WORD, &start, &end);
    gtk_menu_shell_prepend(GTK_MENU_SHELL(popup), item);
    gtk_widget_show(item);
}

void spell_check_attach(Document *doc, GtkAdjustment *vertical)
{
    SpellDocument *sd = g_new0(SpellDocument, 1);
    doc->spelling = sd;
    sd->doc = doc;
    sd->pack = default_pack(doc->editor);
    sd->live = pref_bool(doc->editor, "Live", TRUE);
    sd->popup_offset = -1;
    sd->ignored = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    sd->once = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    sd->tag = gtk_text_buffer_create_tag(buffer(sd), NULL, NULL);
    style_tag(sd);
    sd->vertical = g_object_ref(vertical);
    g_signal_connect(buffer(sd), "changed", G_CALLBACK(changed), sd);
    g_signal_connect(buffer(sd), "notify::cursor-position", G_CALLBACK(cursor_moved), sd);
    g_signal_connect(vertical, "value-changed", G_CALLBACK(scrolled), sd);
    g_signal_connect(doc->view, "map", G_CALLBACK(mapped), sd);
    g_signal_connect(doc->view, "size-allocate", G_CALLBACK(resized), sd);
    g_signal_connect(doc->view, "button-press-event", G_CALLBACK(right_click), sd);
    g_signal_connect(doc->view, "populate-popup", G_CALLBACK(populate_popup), sd);
}

void spell_check_detach(Document *doc)
{
    SpellDocument *sd = spelling(doc);
    if (!sd)
        return;
    doc->spelling = NULL;
    cancel_scan(sd);
    g_signal_handlers_disconnect_by_data(buffer(sd), sd);
    g_signal_handlers_disconnect_by_data(doc->view, sd);
    g_signal_handlers_disconnect_by_data(sd->vertical, sd);
    gtk_text_tag_table_remove(gtk_text_buffer_get_tag_table(buffer(sd)), sd->tag);
    g_clear_object(&sd->vertical);
    g_hash_table_unref(sd->ignored);
    g_hash_table_unref(sd->once);
    g_free(sd);
}

static GSimpleAction *action(Editor *editor, const char *name)
{
    return G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(editor->window), name));
}

void spell_check_refresh(Editor *editor)
{
    if (!editor->window || gtk_widget_in_destruction(GTK_WIDGET(editor->window)) || !state(editor))
        return;
    SpellDocument *sd = spelling(current_document(editor));
    gboolean installed = sd && pack_available(state(editor), sd->pack);
    gboolean available = installed && master_enabled(editor);
    g_simple_action_set_enabled(action(editor, "spell-live"), available);
    g_simple_action_set_enabled(action(editor, "spell-document"), available);
    g_simple_action_set_enabled(action(editor, "spell-selection"), available);
    g_simple_action_set_enabled(action(editor, "spell-personal"), sd != NULL);
    g_simple_action_set_enabled(action(editor, "spell-dictionary"), sd != NULL);
    g_simple_action_set_state(action(editor, "spell-live"),
                             g_variant_new_boolean(sd ? sd->live : pref_bool(editor, "Live", TRUE)));
    g_simple_action_set_state(action(editor, "spell-dictionary"),
                             g_variant_new_string(installed ? slot_id(state(sd->doc->editor), sd->pack) : ""));
    if (sd)
        queue_live(sd);
}

static void live_action(GSimpleAction *a, GVariant *parameter, gpointer data)
{
    (void)parameter;
    Editor *editor = data;
    SpellDocument *sd = spelling(current_document(editor));
    if (!sd || !master_enabled(editor) || !pack_available(state(editor), sd->pack))
        return;
    gboolean enabled = !sd->live;
    g_autoptr(GtkWidget) page = g_object_ref(sd->doc->page);
    if (enabled && !load_pack(sd, TRUE))
        return;
    if (!save_value(editor, GROUP, "Live", enabled ? "true" : "false") ||
        !tabs_page_is_open(editor, page))
        return;
    sd->live = enabled;
    changed(buffer(sd), sd);
    g_simple_action_set_state(a, g_variant_new_boolean(sd->live));
}

static void dictionary_action(GSimpleAction *a, GVariant *parameter, gpointer data)
{
    Editor *editor = data;
    SpellDocument *sd = spelling(current_document(editor));
    if (!parameter)
        return;
    int pack = pack_index(state(editor), g_variant_get_string(parameter, NULL));
    if (!sd)
        return;
    if (!pack_available(state(editor), pack)) {
        editor_toast_show(GTK_WIDGET(editor->notebook), "Dictionary not installed");
        return;
    }
    int old = sd->pack;
    g_autoptr(GtkWidget) page = g_object_ref(sd->doc->page);
    sd->pack = pack;
    if ((master_enabled(editor) && !load_pack(sd, TRUE)) || !save_value(editor, GROUP, "Dictionary", slot_id(state(editor), pack))) {
        if (tabs_page_is_open(editor, page)) {
            sd->pack = old;
            spell_check_refresh(editor);
        }
        return;
    }
    if (!tabs_page_is_open(editor, page))
        return;
    g_hash_table_remove_all(sd->ignored);
    changed(buffer(sd), sd);
    g_simple_action_set_state(a, parameter);
    spell_check_refresh(editor);
    g_autofree char *label = spell_pack_display_name(slot_id(state(editor), pack));
    editor_toast_show(GTK_WIDGET(editor->notebook), label);
}

static void check_action(GSimpleAction *a, GVariant *parameter, gpointer data)
{
    (void)parameter;
    Editor *editor = data;
    SpellDocument *sd = spelling(current_document(editor));
    if (!sd || !master_enabled(editor) || !load_pack(sd, TRUE))
        return;
    GtkTextIter start, end;
    if (g_str_equal(g_action_get_name(G_ACTION(a)), "spell-selection")) {
        if (!gtk_text_buffer_get_selection_bounds(buffer(sd), &start, &end)) {
            editor_show_error(editor, "No text selected", "Select the text you want to check first.");
            return;
        }
    } else {
        gtk_text_buffer_get_bounds(buffer(sd), &start, &end);
    }
    begin_scan(sd, start, end, TRUE);
}

static void rebuild_language_menu(SpellState *ss)
{
    g_menu_remove_all(ss->languages);
    g_autoptr(GMenu) other = g_menu_new();
    for (guint i = 0; i < ss->slots->len; ++i) {
        g_autofree char *name = spell_pack_display_name(slot_id(ss, i));
        if (slot(ss, i)->present) {
            g_autoptr(GMenuItem) item = g_menu_item_new(name, NULL);
            g_menu_item_set_action_and_target(item, "win.spell-dictionary", "s", slot_id(ss, i));
            g_menu_append_item(i < SPELL_PACK_COUNT ? ss->languages : other, item);
        } else if (i < SPELL_PACK_COUNT) {
            g_autofree char *label = g_strdup_printf("%s (not installed)", name);
            g_menu_append(ss->languages, label, "win.spell-unavailable");
        }
    }
    if (g_menu_model_get_n_items(G_MENU_MODEL(other)) == 0)
        g_menu_append(other, "No additional dictionaries installed", "win.spell-unavailable");
    g_autoptr(GMenu) tools = g_menu_new();
    g_menu_append(tools, "Dictionary Manager…", "win.spell-manage");
    g_menu_append_section(other, NULL, G_MENU_MODEL(tools));
    g_menu_append_submenu(ss->languages, "Other Languages", G_MENU_MODEL(other));
}

/* Bind keys directly to the existing dictionary action so menu accelerator
 * labels and the existing notification path remain consistent. */
static void update_shortcuts(Editor *editor)
{
    SpellState *ss = state(editor);
    const char *empty[] = {NULL};
    static const char *const keys[] = {"F1", "F2", "F3", "F4"};
    for (guint i = 0; i < G_N_ELEMENTS(keys); ++i) {
        if (spell_pack_known(ss->shortcuts[i])) {
            g_autofree char *detail = g_strdup_printf("win.spell-dictionary('%s')", ss->shortcuts[i]);
            gtk_application_set_accels_for_action(editor->application, detail, empty);
        }
        g_free(ss->shortcuts[i]);
        ss->shortcuts[i] = spell_pack_shortcut(settings(editor), i + 1);
    }
    for (guint i = 0; i < G_N_ELEMENTS(keys); ++i) {
        const char *id = ss->shortcuts[i];
        if (!spell_pack_known(id))
            continue;
        const char *accels[5] = {NULL};
        guint n = 0;
        for (guint j = 0; j < G_N_ELEMENTS(keys); ++j)
            if (g_strcmp0(id, ss->shortcuts[j]) == 0)
                accels[n++] = keys[j];
        g_autofree char *detail = g_strdup_printf("win.spell-dictionary('%s')", id);
        gtk_application_set_accels_for_action(editor->application, detail, accels);
    }
}

static void discover(Editor *editor)
{
    SpellState *ss = state(editor);
    g_autofree char *changes_root = g_build_filename(editor->config_dir, "dictionary-changes", NULL);
    g_autoptr(GPtrArray) locales = spell_pack_list(ss->root, changes_root);
    for (guint i = 0; i < locales->len; ++i) {
        const char *id = g_ptr_array_index(locales, i);
        if (pack_index(ss, id) < 0) {
            PackSlot *p = g_new0(PackSlot, 1);
            p->id = g_strdup(id);
            g_ptr_array_add(ss->slots, p);
        }
    }
    for (guint i = 0; i < ss->slots->len; ++i) {
        spell_dictionary_free(slot(ss, i)->dict);
        slot(ss, i)->dict = NULL;
        slot(ss, i)->present = spell_dictionary_supported() && spell_pack_present(ss->root, slot_id(ss, i));
        g_autoptr(GError) error = NULL;
        GHashTable *rules = dictionary_changes_load(editor->config_dir, slot_id(ss, i), settings(editor), &error);
        if (rules) {
            g_clear_pointer(&slot(ss, i)->changes, g_hash_table_unref);
            slot(ss, i)->changes = rules;
        } else {
            g_warning("Could not load user dictionary changes: %s", error ? error->message : "unknown error");
        }
    }
    update_shortcuts(editor);
    rebuild_language_menu(ss);
    if (editor->notebook) {
        for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
            SpellDocument *sd = spelling(document_at(editor, i));
            if (sd) {
                cancel_scan(sd);
                if (!pack_available(ss, sd->pack)) {
                    sd->pack = default_pack(editor);
                    g_hash_table_remove_all(sd->ignored);
                }
                changed(buffer(sd), sd);
            }
        }
        spell_check_refresh(editor);
    }
}

static void manage_action(GSimpleAction *a, GVariant *parameter, gpointer data)
{
    (void)a; (void)parameter;
    Editor *editor = data;
    SpellDocument *sd = spelling(current_document(editor));
    dictionary_manager_show(editor, state(editor)->root, sd ? slot_id(state(editor), sd->pack) : NULL, FALSE);
    if (editor->window && state(editor))
        discover(editor);
}

/* Show information only; the link buttons use the system's default browser.
 * Opening the finder never downloads files or changes dictionary settings. */
static void find_dictionaries_action(GSimpleAction *a, GVariant *parameter, gpointer data)
{
    (void)a; (void)parameter;
    Editor *editor = data;
    if (!editor->window || !state(editor))
        return;
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Find Dictionaries", window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Dictionary Manager…", GTK_RESPONSE_ACCEPT, "Close", GTK_RESPONSE_CLOSE, NULL);
    g_object_ref_sink(dialog);
    style_dialog(dialog);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 570, -1);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CLOSE);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 16);
    gtk_box_set_spacing(GTK_BOX(content), 10);

    GtkWidget *instructions = gtk_label_new(
        "Look for UTF-8 Hunspell dictionaries. A pack must contain a matching "
        "dictionary (.dic) and affix (.aff) file, for example fr.dic and fr.aff, "
        "or de_DE.dic and de_DE.aff. The affix file must declare SET UTF-8.\n\n"
        "Place the matching pair and its original copyright and licence notices "
        "in a ZIP file (one language per ZIP), then import it using Dictionary Manager.");
    gtk_label_set_xalign(GTK_LABEL(instructions), 0);
    gtk_label_set_line_wrap(GTK_LABEL(instructions), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(instructions), 72);
    gtk_box_pack_start(GTK_BOX(content), instructions, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),
                       FALSE, FALSE, 0);

    GtkWidget *heading = gtk_label_new("Dictionary sources");
    gtk_label_set_xalign(GTK_LABEL(heading), 0);
    gtk_box_pack_start(GTK_BOX(content), heading, FALSE, FALSE, 0);

    static const struct { const char *label, *detail, *uri; } sources[] = {
        {"English Speller Database", "English regional dictionaries",
         "https://wordlist.aspell.net/dicts/"},
        {"LibreOffice Dictionaries", "Multiple languages (choose one matching file pair)",
         "https://github.com/LibreOffice/dictionaries"},
        {"Grammalecte", "French dictionaries",
         "https://grammalecte.net/"}
    };
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_box_pack_start(GTK_BOX(content), grid, FALSE, FALSE, 0);
    for (guint i = 0; i < G_N_ELEMENTS(sources); ++i) {
        GtkWidget *link = gtk_link_button_new_with_label(sources[i].uri, sources[i].label);
        gtk_widget_set_halign(link, GTK_ALIGN_START);
        gtk_widget_set_tooltip_text(link, sources[i].uri);
        gtk_grid_attach(GTK_GRID(grid), link, 0, i, 1, 1);
        GtkWidget *detail = gtk_label_new(sources[i].detail);
        gtk_label_set_line_wrap(GTK_LABEL(detail), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(detail), 34);
        gtk_label_set_xalign(GTK_LABEL(detail), 0);
        gtk_widget_set_hexpand(detail, TRUE);
        gtk_grid_attach(GTK_GRID(grid), detail, 1, i, 1, 1);
    }
    GtkWidget *notice = gtk_label_new("Third-party dictionaries are subject to their respective licences.");
    gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE);
    gtk_label_set_xalign(GTK_LABEL(notice), 0);
    gtk_box_pack_start(GTK_BOX(content), notice, FALSE, FALSE, 0);

    gtk_widget_show_all(content);
    int response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    g_object_unref(dialog);
    if (response == GTK_RESPONSE_ACCEPT && editor->window && state(editor))
        manage_action(NULL, NULL, editor);
}

static void master_action(GSimpleAction *a, GVariant *parameter, gpointer data)
{
    (void)parameter;
    Editor *editor = data;
    SpellState *ss = state(editor);
    if (!ss)
        return;
    gboolean enabled = !ss->enabled;
    if (!save_value(editor, GROUP, "Enabled", enabled ? "true" : "false") || !editor->window || !state(editor))
        return;
    ss->enabled = enabled;
    g_simple_action_set_state(a, g_variant_new_boolean(enabled));
    if (editor->notebook) {
        for (int i = 0; i < gtk_notebook_get_n_pages(editor->notebook); ++i) {
            SpellDocument *sd = spelling(document_at(editor, i));
            if (!sd)
                continue;
            ++sd->generation;
            sd->popup_offset = -1;
            cancel_scan(sd);
            clear_marks(sd);
            sd->manual = FALSE;
            if (enabled)
                queue_live(sd);
        }
    }
    spell_check_refresh(editor);
}

static void preferences_action(GSimpleAction *a, GVariant *parameter, gpointer data)
{
    (void)a; (void)parameter;
    Editor *editor = data;
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Spelling Preferences", window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "Cancel", GTK_RESPONSE_CANCEL,
        "Apply", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(dialog);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
    gtk_box_pack_start(GTK_BOX(content), grid, FALSE, FALSE, 0);
    GdkRGBA rgba = underline_colour(editor);
    GtkWidget *colour = gtk_color_button_new_with_rgba(&rgba);
    GtkWidget *style = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(style), "wavy", "Wavy");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(style), "single", "Single");
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(style), "double", "Double");
    PangoUnderline current = underline_style(editor);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(style), current == PANGO_UNDERLINE_SINGLE ? "single" :
                                current == PANGO_UNDERLINE_DOUBLE ? "double" : "wavy");
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Underline colour"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), colour, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Underline style"), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), style, 1, 1, 1, 1);
    GtkWidget *comments = gtk_check_button_new_with_label("Check source code comments");
    GtkWidget *strings = gtk_check_button_new_with_label("Check source code strings");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(comments), pref_bool(editor, "Comments", TRUE));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(strings), pref_bool(editor, "Strings", TRUE));
    gtk_grid_attach(GTK_GRID(grid), comments, 0, 2, 2, 1);
    gtk_grid_attach(GTK_GRID(grid), strings, 0, 3, 2, 1);
    gtk_widget_show_all(content);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT && editor->window) {
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(colour), &rgba);
        rgba.alpha = 1.0;
        g_autofree char *value = gdk_rgba_to_string(&rgba);
        const char *keys[] = {"UnderlineColour", "UnderlineStyle", "Comments", "Strings"};
        const char *values[] = {value, gtk_combo_box_get_active_id(GTK_COMBO_BOX(style)),
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(comments)) ? "true" : "false",
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(strings)) ? "true" : "false"};
        GKeyFile *prefs = settings(editor);
        char *previous[G_N_ELEMENTS(keys)] = {0};
        for (guint i = 0; i < G_N_ELEMENTS(keys); ++i) {
            previous[i] = g_key_file_get_value(prefs, GROUP, keys[i], NULL);
            g_key_file_set_value(prefs, GROUP, keys[i], values[i]);
        }
        if (editor_save_preferences(editor))
            refresh_documents(editor);
        else
            for (guint i = 0; i < G_N_ELEMENTS(keys); ++i) {
                if (previous[i])
                    g_key_file_set_value(prefs, GROUP, keys[i], previous[i]);
                else
                    g_key_file_remove_key(prefs, GROUP, keys[i], NULL);
            }
        for (guint i = 0; i < G_N_ELEMENTS(keys); ++i)
            g_free(previous[i]);
    }
    gtk_widget_destroy(dialog);
}

static void personal_action(GSimpleAction *a, GVariant *parameter, gpointer data)
{
    (void)a; (void)parameter;
    Editor *editor = data;
    SpellDocument *sd = spelling(current_document(editor));
    dictionary_manager_show(editor, state(editor)->root, sd ? slot_id(state(editor), sd->pack) : NULL, TRUE);
    if (editor->window && state(editor))
        discover(editor);
}

/* Every distribution embeds the same two ZIPs; no installer-specific
 * writable paths, current working directory or external unzip tool required. */
static void provision_bundled_dictionaries(const char *root)
{
    if (!spell_dictionary_supported())
        return;
    static const char *const ids[] = {"en_GB", "en_US"};
    for (guint i = 0; i < G_N_ELEMENTS(ids); ++i) {
        g_autofree char *resource = g_strdup_printf(
            "/org/tarboedit/TarboEdit/dictionaries/%s.zip", ids[i]);
        g_autoptr(GError) error = NULL;
        g_autoptr(GBytes) zip = g_resources_lookup_data(resource, G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
        if (!zip || !dictionary_archive_provision_pack(root, ids[i], zip, &error))
            g_warning("Could not provision bundled dictionary %s: %s", ids[i],
                      error ? error->message : "Unknown error");
    }
}

GMenu *spell_check_menu(Editor *editor)
{
    SpellState *ss = g_new0(SpellState, 1);
    editor->spelling = ss;
    ss->root = g_build_filename(editor->config_dir, "dictionaries", NULL);
    provision_bundled_dictionaries(ss->root);
    ss->languages = g_menu_new();
    ss->slots = g_ptr_array_new_with_free_func(free_slot);
    ss->enabled = pref_bool(editor, "Enabled", FALSE);
    g_autoptr(GSimpleAction) master = g_simple_action_new_stateful("spell-enabled", NULL, g_variant_new_boolean(ss->enabled));
    g_signal_connect(master, "activate", G_CALLBACK(master_action), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(master));

    g_autoptr(GSimpleAction) live = g_simple_action_new_stateful("spell-live", NULL,
        g_variant_new_boolean(pref_bool(editor, "Live", TRUE)));
    g_signal_connect(live, "activate", G_CALLBACK(live_action), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(live));
    g_autoptr(GSimpleAction) dictionary = g_simple_action_new_stateful("spell-dictionary",
        G_VARIANT_TYPE_STRING, g_variant_new_string(""));
    g_signal_connect(dictionary, "activate", G_CALLBACK(dictionary_action), editor);
    g_action_map_add_action(G_ACTION_MAP(editor->window), G_ACTION(dictionary));

    const GActionEntry actions[] = {
        {.name = "spell-document", .activate = check_action},
        {.name = "spell-selection", .activate = check_action},
        {.name = "spell-manage", .activate = manage_action},
        {.name = "spell-preferences", .activate = preferences_action},
        {.name = "spell-personal", .activate = personal_action},
        {.name = "spell-find-dictionaries", .activate = find_dictionaries_action},
        {.name = "spell-unavailable"}
    };
    g_action_map_add_action_entries(G_ACTION_MAP(editor->window), actions, G_N_ELEMENTS(actions), editor);
    g_simple_action_set_enabled(action(editor, "spell-unavailable"), FALSE);
    discover(editor);
    GMenu *menu = g_menu_new();
    g_autoptr(GMenu) master_section = g_menu_new();
    g_menu_append(master_section, "Enable Spell Checking", "win.spell-enabled");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(master_section));
    g_autoptr(GMenu) checks = g_menu_new();
    g_menu_append(checks, "Check Spelling As You Type", "win.spell-live");
    g_menu_append(checks, "Check Document", "win.spell-document");
    g_menu_append(checks, "Check Selection", "win.spell-selection");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(checks));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(ss->languages));
    g_autoptr(GMenu) management = g_menu_new();
    g_menu_append(management, "Dictionary Manager…", "win.spell-manage");
    g_menu_append(management, "Manage User Changes…", "win.spell-personal");
    g_menu_append(management, "Spelling Preferences…", "win.spell-preferences");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(management));
    g_autoptr(GMenu) finder = g_menu_new();
    g_menu_append(finder, "Find Dictionaries…", "win.spell-find-dictionaries");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(finder));
    spell_check_refresh(editor);
    return menu;
}

void spell_check_clear(Editor *editor)
{
    SpellState *ss = state(editor);
    if (!ss)
        return;
    editor->spelling = NULL;
    g_ptr_array_unref(ss->slots);
    for (guint i = 0; i < G_N_ELEMENTS(ss->shortcuts); ++i)
        g_free(ss->shortcuts[i]);
    g_object_unref(ss->languages);
    g_free(ss->root);
    g_free(ss);
}
