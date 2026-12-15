/*
 * The compact language dropdown and full language chooser. Recent choices are
 * stored as stable language IDs. The chooser provides alphabetic groups and a
 * Unicode-aware search over names and IDs.
 */

#include "language-picker.h"

#define RECENT_LIMIT 5

static const char recent_group[] = "Languages";
static const char recent_key[] = "RecentlySelected";

/* Look up a display label for a language ID, including the plain-text choice. */
const char *language_picker_name(GtkSourceLanguageManager *manager, const char *id)
{
    if (!id || !*id)
        return "Automatic";
    if (g_str_equal(id, "plain-text"))
        return "Plain text";

    GtkSourceLanguage *language = gtk_source_language_manager_get_language(manager, id);
    return language && !gtk_source_language_get_hidden(language) ? gtk_source_language_get_name(language) : NULL;
}

/* Append a menu item that passes a language ID to the selection action. */
static void add_language_item(GMenu *menu, const char *id, const char *name)
{
    g_autoptr(GMenuItem) item = g_menu_item_new(name, NULL);
    g_menu_item_set_action_and_target(item, "win.set-language", "s", id);
    g_menu_append_item(menu, item);
}

/* Add a valid language to recent history unless it is already present. */
static void add_recent(GtkSourceLanguageManager *manager, GPtrArray *items, const char *id)
{
    if (id && *id && items->len < RECENT_LIMIT &&
        language_picker_name(manager, id) && !g_ptr_array_find_with_equal_func(items, id, g_str_equal, NULL))
        g_ptr_array_add(items, (gpointer)id);
}

/* Build a bounded list of valid, unique recent language IDs. */
static GPtrArray *recent_ids(GtkSourceLanguageManager *manager, GStrv old, const char *selected)
{
    GPtrArray *items = g_ptr_array_new();
    add_recent(manager, items, selected);
    for (guint i = 0; old && old[i] && items->len < RECENT_LIMIT; ++i)
        add_recent(manager, items, old[i]);
    return items;
}

/*
 * Build the dropdown with Automatic, recently used languages, and the full
 * chooser.
 */
GMenu *language_picker_menu(GtkSourceLanguageManager *manager, GKeyFile *preferences)
{
    GMenu *menu = g_menu_new();
    g_autoptr(GMenu) automatic = g_menu_new();
    add_language_item(automatic, "", "Automatic");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(automatic));

    g_auto(GStrv) saved = g_key_file_get_string_list(preferences, recent_group, recent_key, NULL, NULL);
    g_autoptr(GPtrArray) items = recent_ids(manager, saved, NULL);
    if (items->len) {
        g_autoptr(GMenu) recent = g_menu_new();
        for (guint i = 0; i < items->len; ++i) {
            const char *id = items->pdata[i];
            add_language_item(recent, id, language_picker_name(manager, id));
        }
        g_menu_append_section(menu, NULL, G_MENU_MODEL(recent));
    }

    g_autoptr(GMenu) chooser = g_menu_new();
    g_menu_append(chooser, "Select a Language…", "win.choose-language");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(chooser));
    return menu;
}

/* Update saved language history and report whether it changed. */
gboolean language_picker_remember(GtkSourceLanguageManager *manager, GKeyFile *preferences, const char *id)
{
    if (!id || !*id || !language_picker_name(manager, id))
        return FALSE;
    gsize old_length = 0;
    g_auto(GStrv) old = g_key_file_get_string_list(preferences, recent_group, recent_key, &old_length, NULL);
    g_autoptr(GPtrArray) items = recent_ids(manager, old, id);

    gboolean changed = items->len != old_length;
    for (guint i = 0; !changed && i < items->len; ++i)
        changed = !g_str_equal(old[i], items->pdata[i]);
    if (!changed)
        return FALSE;

    g_key_file_set_string_list(preferences, recent_group, recent_key,
                               (const char *const *)items->pdata, items->len);
    return TRUE;
}

static const struct {
    const char *label;
    char first, last;
} ranges[] = {
    {"0-9", '0', '9'},
    {"A-C", 'A', 'C'},
    {"D-F", 'D', 'F'},
    {"G-I", 'G', 'I'},
    {"J-L", 'J', 'L'},
    {"M-O", 'M', 'O'},
    {"P-R", 'P', 'R'},
    {"S-V", 'S', 'V'},
    {"W-Z", 'W', 'Z'},
};

/*
 * Map a display name to its alphabetic tab using its first sortable
 * character.
 */
static guint language_group(const char *name)
{
    g_autofree char *ascii = g_str_to_ascii(name, NULL);
    const char *start = ascii;
    while (*start && !g_ascii_isalnum(*start))
        ++start;
    char initial = g_ascii_toupper(*start);
    for (guint i = 0; i < G_N_ELEMENTS(ranges); ++i) {
        if (initial >= ranges[i].first && initial <= ranges[i].last)
            return i;
    }
    return 0;
}

enum { COL_NAME, COL_ID, COL_SEARCH_NAME, COL_SEARCH_ID, COL_COUNT };

typedef struct {
    GtkDialog *dialog;
    GtkNotebook *tabs;
    GtkStack *stack;
    GtkTreeView *lists[G_N_ELEMENTS(ranges)];
    GtkTreeView *results;
    GtkTreeModelFilter *filter;
    char *query;
} Chooser;

/*
 * Create an alphabetically sorted store for language labels, IDs, and search
 * keys.
 */
static GtkListStore *new_catalogue(void)
{
    GtkListStore *store = gtk_list_store_new(COL_COUNT, G_TYPE_STRING, G_TYPE_STRING,
                                             G_TYPE_STRING, G_TYPE_STRING);
    gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(store), COL_NAME, GTK_SORT_ASCENDING);
    return store;
}

/* Case-fold and normalise Unicode text before comparing names and IDs. */
static char *search_key(const char *text)
{
    g_autofree char *folded = g_utf8_casefold(text, -1);
    return g_utf8_normalize(folded, -1, G_NORMALIZE_ALL_COMPOSE);
}

/* Insert a language row with precomputed search keys for its label and ID. */
static void add_profile(GtkListStore *store, const char *id, const char *name)
{
    g_autofree char *search_name = search_key(name);
    g_autofree char *search_id = search_key(id);
    gtk_list_store_insert_with_values(store, NULL, -1, COL_NAME, name, COL_ID, id,
                                      COL_SEARCH_NAME, search_name, COL_SEARCH_ID, search_id, -1);
}

/* Test whether the chooser query matches a stored label or language ID. */
static gboolean profile_matches(GtkTreeModel *model, GtkTreeIter *iter, gpointer data)
{
    const Chooser *chooser = data;
    if (!chooser->query || !*chooser->query)
        return TRUE;
    g_autofree char *name = NULL;
    g_autofree char *id = NULL;
    gtk_tree_model_get(model, iter, COL_SEARCH_NAME, &name, COL_SEARCH_ID, &id, -1);
    return g_strstr_len(name, -1, chooser->query) || g_strstr_len(id, -1, chooser->query);
}

/*
 * Return the tree view for the active alphabetic tab or current search
 * results.
 */
static GtkTreeView *active_list(Chooser *chooser)
{
    if (chooser->query && *chooser->query)
        return chooser->results;
    int page = gtk_notebook_get_current_page(chooser->tabs);
    return page >= 0 ? chooser->lists[page] : NULL;
}

/* Return a newly allocated copy of the selected language ID. */
static char *selected_language(GtkTreeView *view)
{
    GtkTreeModel *model;
    GtkTreeIter iter;
    char *id = NULL;
    if (view && gtk_tree_selection_get_selected(gtk_tree_view_get_selection(view), &model, &iter))
        gtk_tree_model_get(model, &iter, COL_ID, &id, -1);
    return id;
}

/* Enable confirmation only when the visible list has a selection. */
static void update_accept(Chooser *chooser)
{
    g_autofree char *id = selected_language(active_list(chooser));
    gtk_dialog_set_response_sensitive(chooser->dialog, GTK_RESPONSE_ACCEPT, id != NULL);
}

/* Recheck the confirmation button when a list selection changes. */
static void selection_changed(GtkTreeSelection *selection, gpointer data)
{
    (void)selection;
    update_accept(data);
}

/* Recheck the selection after switching alphabetic groups. */
static void tab_changed(GtkNotebook *tabs, GtkWidget *page, guint index, gpointer data)
{
    (void)tabs;
    (void)page;
    (void)index;
    update_accept(data);
}

/* Select the activated row and accept it as the language choice. */
static void row_activated(GtkTreeView *view, GtkTreePath *path, GtkTreeViewColumn *column, gpointer data)
{
    (void)column;
    Chooser *chooser = data;
    gtk_tree_selection_select_path(gtk_tree_view_get_selection(view), path);
    gtk_dialog_response(chooser->dialog, GTK_RESPONSE_ACCEPT);
}

/* Create a scrollable list with selection and row activation handlers. */
static GtkWidget *build_list(Chooser *chooser, GtkTreeModel *model, GtkTreeView **list)
{
    GtkWidget *view = gtk_tree_view_new_with_model(model);
    *list = GTK_TREE_VIEW(view);
    gtk_tree_view_set_headers_visible(*list, FALSE);
    gtk_tree_view_set_enable_search(*list, FALSE);
    GtkCellRenderer *text = gtk_cell_renderer_text_new();
    gtk_tree_view_insert_column_with_attributes(*list, -1, "Language", text, "text", COL_NAME, NULL);
    g_signal_connect(gtk_tree_view_get_selection(*list), "changed", G_CALLBACK(selection_changed), chooser);
    g_signal_connect(view, "row-activated", G_CALLBACK(row_activated), chooser);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    return scroll;
}

/*
 * Refilter the catalogue, switch panes, and select the first result when
 * available.
 */
static void search_changed(GtkEditable *entry, gpointer data)
{
    Chooser *chooser = data;
    g_free(chooser->query);
    chooser->query = search_key(gtk_entry_get_text(GTK_ENTRY(entry)));
    g_strstrip(chooser->query);
    gtk_tree_model_filter_refilter(chooser->filter);
    gboolean searching = *chooser->query != '\0';
    gboolean has_results = gtk_tree_model_iter_n_children(GTK_TREE_MODEL(chooser->filter), NULL) > 0;
    gtk_stack_set_visible_child_name(chooser->stack, searching ? (has_results ? "results" : "empty") : "groups");
    if (searching && has_results) {
        g_autoptr(GtkTreePath) first = gtk_tree_path_new_first();
        gtk_tree_view_set_cursor(chooser->results, first, NULL, FALSE);
    }
    update_accept(chooser);
}

/* Accept the current language selection when the user presses Enter. */
static void search_activated(GtkEntry *entry, gpointer data)
{
    (void)entry;
    Chooser *chooser = data;
    g_autofree char *id = selected_language(active_list(chooser));
    if (id)
        gtk_dialog_response(chooser->dialog, GTK_RESPONSE_ACCEPT);
}

/* Open the alphabetic language chooser and return the selected ID or NULL. */
char *language_picker_choose(GtkWindow *parent, GtkSourceLanguageManager *manager, const char *current_id)
{
    Chooser chooser = {0};
    g_autoptr(GtkListStore) catalogue = new_catalogue();
    GtkListStore *groups[G_N_ELEMENTS(ranges)];
    for (guint i = 0; i < G_N_ELEMENTS(groups); ++i)
        groups[i] = new_catalogue();

    const char *const *ids = gtk_source_language_manager_get_language_ids(manager);
    for (guint i = 0; ids && ids[i]; ++i) {
        const char *name = language_picker_name(manager, ids[i]);
        if (name && !g_str_equal(ids[i], "plain-text")) {
            add_profile(catalogue, ids[i], name);
            add_profile(groups[language_group(name)], ids[i], name);
        }
    }
    add_profile(catalogue, "plain-text", "Plain text");
    add_profile(groups[language_group("Plain text")], "plain-text", "Plain text");

    chooser.dialog = GTK_DIALOG(gtk_dialog_new_with_buttons("Select a Language", parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_USE_HEADER_BAR,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Select", GTK_RESPONSE_ACCEPT, NULL));
    GtkWidget *dialog = GTK_WIDGET(chooser.dialog);
    gtk_style_context_add_class(gtk_widget_get_style_context(dialog), "tarbo-profile-dialog");
    gtk_window_set_default_size(GTK_WINDOW(dialog), 600, 470);
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(chooser.dialog)), content, TRUE, TRUE, 0);
    GtkWidget *search = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search all languages");
    atk_object_set_name(gtk_widget_get_accessible(search), "Search all languages");
    gtk_box_pack_start(GTK_BOX(content), search, FALSE, FALSE, 0);
    chooser.stack = GTK_STACK(gtk_stack_new());
    gtk_box_pack_start(GTK_BOX(content), GTK_WIDGET(chooser.stack), TRUE, TRUE, 0);

    chooser.tabs = GTK_NOTEBOOK(gtk_notebook_new());
    gtk_notebook_set_scrollable(chooser.tabs, TRUE);
    gtk_stack_add_named(chooser.stack, GTK_WIDGET(chooser.tabs), "groups");
    for (guint i = 0; i < G_N_ELEMENTS(groups); ++i) {
        GtkWidget *page = build_list(&chooser, GTK_TREE_MODEL(groups[i]), &chooser.lists[i]);
        gtk_notebook_append_page(chooser.tabs, page, gtk_label_new(ranges[i].label));
        g_object_unref(groups[i]);
    }

    g_autoptr(GtkTreeModel) filtered = gtk_tree_model_filter_new(GTK_TREE_MODEL(catalogue), NULL);
    chooser.filter = GTK_TREE_MODEL_FILTER(filtered);
    gtk_tree_model_filter_set_visible_func(chooser.filter, profile_matches, &chooser, NULL);
    gtk_stack_add_named(chooser.stack, build_list(&chooser, filtered, &chooser.results), "results");
    gtk_stack_add_named(chooser.stack, gtk_label_new("No matching languages"), "empty");
    g_signal_connect_after(chooser.tabs, "switch-page", G_CALLBACK(tab_changed), &chooser);
    g_signal_connect(search, "changed", G_CALLBACK(search_changed), &chooser);
    g_signal_connect(search, "activate", G_CALLBACK(search_activated), &chooser);

    gtk_widget_show_all(dialog);
    gtk_stack_set_visible_child_name(chooser.stack, "groups");
    /* Start with the current language in view when the tab uses an explicit choice. */
    const char *name = current_id ? language_picker_name(manager, current_id) : NULL;
    if (name) {
        guint group = language_group(name);
        gtk_notebook_set_current_page(chooser.tabs, group);
        GtkTreeView *view = chooser.lists[group];
        GtkTreeModel *model = gtk_tree_view_get_model(view);
        GtkTreeIter iter;
        for (gboolean row = gtk_tree_model_get_iter_first(model, &iter); row;
             row = gtk_tree_model_iter_next(model, &iter)) {
            g_autofree char *id = NULL;
            gtk_tree_model_get(model, &iter, COL_ID, &id, -1);
            if (g_str_equal(id, current_id)) {
                g_autoptr(GtkTreePath) path = gtk_tree_model_get_path(model, &iter);
                gtk_tree_view_set_cursor(view, path, NULL, FALSE);
                break;
            }
        }
    }
    gtk_widget_grab_focus(search);
    update_accept(&chooser);
    char *id = gtk_dialog_run(chooser.dialog) == GTK_RESPONSE_ACCEPT ?
        selected_language(active_list(&chooser)) : NULL;
    g_signal_handlers_disconnect_by_data(chooser.tabs, &chooser);
    for (guint i = 0; i < G_N_ELEMENTS(chooser.lists); ++i)
        g_signal_handlers_disconnect_by_data(gtk_tree_view_get_selection(chooser.lists[i]), &chooser);
    g_signal_handlers_disconnect_by_data(gtk_tree_view_get_selection(chooser.results), &chooser);
    gtk_widget_destroy(dialog);
    g_free(chooser.query);
    return id;
}
