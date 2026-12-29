#include "dictionary-manager.h"
#include "dictionary-archive.h"
#include "dictionary-changes.h"
#include "dictionary-lock.h"
#include "spell-dictionary.h"
#include "dialog-chrome.h"
#include <glib/gstdio.h>
#include <string.h>

enum { IMPORT_PACK = 1, EXPORT_PACK, DELETE_PACK, IMPORT_CHANGES, EXPORT_CHANGES,
       EDIT_CHANGES, RESET_CHANGES, OPEN_FOLDER, RESCAN, SHORTCUTS };

static gboolean confirm(GtkWindow *parent, const char *title, const char *detail)
{
    GtkWidget *dialog = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL, "%s", title);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", detail);
    g_object_ref_sink(dialog);
    style_dialog(dialog);
    gboolean yes = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK;
    gtk_widget_destroy(dialog);
    g_object_unref(dialog);
    return yes;
}
static char *choose_zip(GtkWindow *parent, gboolean save, const char *id, gboolean changes)
{
    GtkWidget *dialog = gtk_file_chooser_dialog_new(save ? "Export ZIP" : "Import ZIP", parent,
        save ? GTK_FILE_CHOOSER_ACTION_SAVE : GTK_FILE_CHOOSER_ACTION_OPEN,
        "Cancel", GTK_RESPONSE_CANCEL, save ? "Export" : "Import", GTK_RESPONSE_ACCEPT, NULL);
    g_object_ref_sink(dialog);
    style_dialog(dialog);
    GtkFileChooser *chooser = GTK_FILE_CHOOSER(dialog);
    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "ZIP archives");
    gtk_file_filter_add_pattern(filter, "*.zip");
    gtk_file_filter_add_pattern(filter, "*.ZIP");
    gtk_file_chooser_add_filter(chooser, filter);
    if (save) {
        g_autofree char *name = g_strdup_printf("TarboEdit-%s-%s.zip", id, changes ? "Changes" : "Dictionary");
        gtk_file_chooser_set_current_name(chooser, name);
        gtk_file_chooser_set_do_overwrite_confirmation(chooser, TRUE);
    }
    char *path = gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT ?
                 gtk_file_chooser_get_filename(chooser) : NULL;
    gtk_widget_destroy(dialog);
    g_object_unref(dialog);
    return path;
}

static GHashTable *load(Editor *editor, const char *id, GError **error)
{
    return dictionary_changes_load(editor->config_dir, id, preferences_key_file(editor->preferences), error);
}

static gboolean edit_changes(Editor *editor, GtkWindow *parent, const char *id, GError **error)
{
    g_autoptr(GHashTable) rules = load(editor, id, error);
    if (!rules)
        return FALSE;
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Manage User Dictionary Changes", parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "Cancel", GTK_RESPONSE_CANCEL,
        "Save", GTK_RESPONSE_ACCEPT, NULL);
    g_object_ref_sink(dialog);
    style_dialog(dialog);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 530, 400);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    g_autofree char *instructions = g_strdup_printf("%s: one word per line; use word=replacement for preferred spellings.", id);
    GtkWidget *label = gtk_label_new(instructions);
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_box_pack_start(GTK_BOX(content), label, FALSE, FALSE, 8);
    GtkWidget *tabs = gtk_notebook_new();
    gtk_box_pack_start(GTK_BOX(content), tabs, TRUE, TRUE, 0);
    const char *titles[] = {"Accepted words", "Rejected words", "Replacements"};
    const char *kinds[] = {DICTIONARY_ACCEPT, DICTIONARY_REJECT, DICTIONARY_REPLACE};
    GtkTextBuffer *buffers[3];
    GString *lists[] = {g_string_new(NULL), g_string_new(NULL), g_string_new(NULL)};
    GHashTableIter iter;
    gpointer word, value;
    g_hash_table_iter_init(&iter, rules);
    while (g_hash_table_iter_next(&iter, &word, &value)) {
        const char *rule = value;
        if (g_str_equal(rule, DICTIONARY_ACCEPT))
            g_string_append_printf(lists[0], "%s\n", (char *)word);
        else if (g_str_equal(rule, DICTIONARY_REJECT))
            g_string_append_printf(lists[1], "%s\n", (char *)word);
        else
            g_string_append_printf(lists[2], "%s=%s\n", (char *)word, rule + strlen(DICTIONARY_REPLACE));
    }
    for (guint i = 0; i < G_N_ELEMENTS(titles); ++i) {
        GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
        GtkWidget *view = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
        buffers[i] = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        gtk_text_buffer_set_text(buffers[i], lists[i]->str, -1);
        g_string_free(lists[i], TRUE);
        gtk_container_add(GTK_CONTAINER(scroll), view);
        gtk_notebook_append_page(GTK_NOTEBOOK(tabs), scroll, gtk_label_new(titles[i]));
    }
    gtk_widget_show_all(content);
    while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT && editor->window) {
        g_autoptr(GHashTable) edited = dictionary_changes_new();
        g_autoptr(GError) local = NULL;
        gboolean valid = TRUE;
        for (guint i = 0; i < G_N_ELEMENTS(titles); ++i) {
            GtkTextIter a, b;
            gtk_text_buffer_get_bounds(buffers[i], &a, &b);
            g_autofree char *text = gtk_text_buffer_get_text(buffers[i], &a, &b, TRUE);
            if (!dictionary_changes_parse(edited, text, strlen(text), kinds[i], &local)) {
                valid = FALSE;
                break;
            }
        }
        g_autoptr(GHashTable) saved = valid ? dictionary_changes_update(editor->config_dir, id,
            preferences_key_file(editor->preferences), rules, edited, DICTIONARY_CHANGES_REPLACE, &local) : NULL;
        if (saved)
            break;
        editor_show_error(editor, "Could not save changes", local ? local->message : "Invalid rules.");
        if (!editor->window)
            break;
    }
    gtk_widget_destroy(dialog);
    g_object_unref(dialog);
    return TRUE;
}

static gboolean import_changes(Editor *editor, GtkWindow *parent, const char *id, const char *zip, GError **error)
{
    g_autoptr(GHashTable) incoming = dictionary_archive_import_changes(id, zip, error);
    if (!incoming)
        return FALSE;
    g_autoptr(GHashTable) old = load(editor, id, error);
    if (!old)
        return FALSE;
    g_autoptr(GString) details = g_string_new(NULL);
    guint conflicts = 0;
    GHashTableIter iter;
    gpointer word, value;
    g_hash_table_iter_init(&iter, incoming);
    while (g_hash_table_iter_next(&iter, &word, &value)) {
        const char *previous = g_hash_table_lookup(old, word);
        if (previous && !g_str_equal(previous, value)) {
            if (++conflicts <= 20)
                g_string_append_printf(details, "%s: %s → %s\n", (char *)word, previous, (char *)value);
        }
    }
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Import User Dictionary Changes", parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "Cancel", GTK_RESPONSE_CANCEL,
        "Merge (Keep Existing)", 1, "Merge (Use Imported)", 2, "Replace All", 3, NULL);
    g_object_ref_sink(dialog);
    style_dialog(dialog);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    g_autofree char *summary = g_strdup_printf("%u imported rules; %u conflicting rules.\n"
        "Replace All removes existing rules not included in the archive.",
        g_hash_table_size(incoming), conflicts);
    GtkWidget *label = gtk_label_new(summary);
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_box_pack_start(GTK_BOX(content), label, FALSE, FALSE, 10);
    if (conflicts) {
        if (conflicts > 20)
            g_string_append_printf(details, "… and %u more conflicts.", conflicts - 20);
        GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
        gtk_widget_set_size_request(scroll, 400, 180);
        GtkWidget *view = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), details->str, -1);
        gtk_container_add(GTK_CONTAINER(scroll), view);
        gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 6);
    }
    gtk_widget_show_all(content);
    int response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    g_object_unref(dialog);
    if (!editor->window || response < 1 || response > 3)
        return TRUE;
    if (response == 3 && !confirm(parent, "Replace all user changes?", "Existing changes for this language will be replaced."))
        return TRUE;
    DictionaryChangesMode mode = response == 3 ? DICTIONARY_CHANGES_REPLACE :
        (response == 2 ? DICTIONARY_CHANGES_MERGE_IMPORTED : DICTIONARY_CHANGES_MERGE_EXISTING);
    g_autoptr(GHashTable) merged = dictionary_changes_update(editor->config_dir, id,
        preferences_key_file(editor->preferences), old, incoming, mode, error);
    return merged != NULL;
}

static void append_locale(GtkComboBoxText *combo, const char *root, const char *id)
{
    g_autofree char *name = spell_pack_display_name(id);
    g_autofree char *label = spell_pack_present(root, id) ? g_strdup(name) :
        g_strdup_printf("%s (not installed)", name);
    gtk_combo_box_text_append(combo, id, label);
}

static void shortcut_dialog(Editor *editor, GtkWindow *parent, const char *root,
                            GPtrArray *locales)
{
    GKeyFile *prefs = preferences_key_file(editor->preferences);
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Dictionary Shortcuts", parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "Cancel", GTK_RESPONSE_CANCEL,
        "Save", GTK_RESPONSE_ACCEPT, NULL);
    g_object_ref_sink(dialog);
    style_dialog(dialog);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
    gtk_box_pack_start(GTK_BOX(content), grid, FALSE, FALSE, 6);
    GtkWidget *fixed = gtk_label_new("English (UK) — fixed");
    gtk_label_set_xalign(GTK_LABEL(fixed), 0);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("F1"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), fixed, 1, 0, 1, 1);
    GtkComboBoxText *combos[3];
    for (guint i = 0; i < G_N_ELEMENTS(combos); ++i) {
        g_autofree char *key = g_strdup_printf("F%u", i + 2);
        g_autofree char *assigned = spell_pack_shortcut(prefs, i + 2);
        combos[i] = GTK_COMBO_BOX_TEXT(gtk_combo_box_text_new());
        gtk_combo_box_text_append(combos[i], "none", "Unassigned");
        for (guint j = 0; j < locales->len; ++j)
            append_locale(combos[i], root, g_ptr_array_index(locales, j));
        if (spell_pack_known(assigned) &&
            !g_ptr_array_find_with_equal_func(locales, assigned, g_str_equal, NULL))
            append_locale(combos[i], root, assigned);
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(combos[i]), assigned);
        gtk_grid_attach(GTK_GRID(grid), gtk_label_new(key), 0, i + 1, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), GTK_WIDGET(combos[i]), 1, i + 1, 1, 1);
        gtk_widget_set_hexpand(GTK_WIDGET(combos[i]), TRUE);
    }
    gtk_widget_show_all(content);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT && editor->window) {
        char *old[3] = {NULL};
        for (guint i = 0; i < G_N_ELEMENTS(combos); ++i) {
            const char *key = spell_pack_shortcut_key(i + 2);
            old[i] = g_key_file_get_value(prefs, "Spelling", key, NULL);
            const char *id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(combos[i]));
            if (id) g_key_file_set_string(prefs, "Spelling", key, id);
        }
        if (!editor_save_preferences(editor))
            for (guint i = 0; i < G_N_ELEMENTS(combos); ++i) {
                const char *key = spell_pack_shortcut_key(i + 2);
                if (old[i]) g_key_file_set_value(prefs, "Spelling", key, old[i]);
                else g_key_file_remove_key(prefs, "Spelling", key, NULL);
            }
        for (guint i = 0; i < G_N_ELEMENTS(combos); ++i)
            g_free(old[i]);
    }
    gtk_widget_destroy(dialog);
    g_object_unref(dialog);
}

typedef struct {
    const char *root;
    GtkComboBox *locale;
    GtkWidget *dialog, *status;
    GtkWidget **buttons;
} Manager;
static void update_status(GtkComboBox *combo, gpointer data)
{
    Manager *m = data;
    const char *id = gtk_combo_box_get_active_id(combo);
    if (!id)
        return;
    gboolean installed = spell_pack_present(m->root, id);
    g_autofree char *folder = g_build_filename(m->root, id, NULL);
    gtk_label_set_text(GTK_LABEL(m->status), !spell_dictionary_supported() ?
        "Hunspell support not built" : installed ? "Installed" : "Not installed");
    gtk_widget_set_sensitive(m->buttons[IMPORT_PACK-1], spell_dictionary_supported());
    gtk_widget_set_sensitive(m->buttons[EXPORT_PACK-1], installed);
    gtk_widget_set_sensitive(m->buttons[DELETE_PACK-1],
        g_file_test(folder, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK));
}

static void dictionary_manager_button(GtkWidget *button, gpointer data)
{
    int response = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "dictionary-response"));
    gtk_dialog_response(GTK_DIALOG(data), response);
}

void dictionary_manager_show(Editor *editor, const char *root, const char *selected, gboolean changes_only)
{
    g_autofree char *owned_root = g_strdup(root);
    g_autofree char *selection = g_strdup(spell_pack_known(selected) ? selected : "en_GB");
    g_autofree char *changes_root = g_build_filename(editor->config_dir, "dictionary-changes", NULL);
    if (changes_only) {
        g_autoptr(GError) error = NULL;
        if (!edit_changes(editor, window(editor), selection, &error))
            editor_show_error(editor, "Could not load user changes", error->message);
        return;
    }
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Dictionary Manager", window(editor),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "Close", GTK_RESPONSE_CLOSE, NULL);
    g_object_ref_sink(dialog);
    style_dialog(dialog);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 620, 260);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    GtkWidget *locale = gtk_combo_box_text_new();
    gtk_box_pack_start(GTK_BOX(content), locale, FALSE, FALSE, 6);
    GtkWidget *status = gtk_label_new(NULL);
    gtk_box_pack_start(GTK_BOX(content), status, FALSE, FALSE, 6);
    GtkWidget *overview = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(overview), 0);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scroll, -1, 105);
    gtk_container_add(GTK_CONTAINER(scroll), overview);
    gtk_box_pack_start(GTK_BOX(content), scroll, TRUE, TRUE, 6);

    /* Response buttons in the content area, grouped by operation. */
    const char *labels[] = {"Import ZIP…", "Export ZIP…", "Delete…", "Import Changes…",
        "Export Changes…", "Manage Changes…", "Reset Changes…", "Open Folder", "Rescan", "Keyboard Shortcuts…"};
    /* A grid avoids an oversized action area on small displays. */
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_box_pack_start(GTK_BOX(content), grid, FALSE, FALSE, 8);
    GtkWidget *buttons[G_N_ELEMENTS(labels)];
    for (guint i = 0; i < G_N_ELEMENTS(labels); ++i) {
        GtkWidget *b = gtk_button_new_with_label(labels[i]);
        buttons[i] = b;
        g_object_set_data(G_OBJECT(b), "dictionary-response", GINT_TO_POINTER((int)i + 1));
        gtk_widget_set_hexpand(b, TRUE);
        gtk_grid_attach(GTK_GRID(grid), b, i % 3, i / 3, 1, 1);
    }
    gtk_widget_show_all(content);
    /* Button callbacks use a response trampoline, connected below. */
    for (guint i = 0; i < G_N_ELEMENTS(labels); ++i)
        g_signal_connect(buttons[i], "clicked", G_CALLBACK(dictionary_manager_button), dialog);
    Manager m = {owned_root, GTK_COMBO_BOX(locale), dialog, status, buttons};
    g_signal_connect(locale, "changed", G_CALLBACK(update_status), &m);
    int response;
    do {
        g_autoptr(GPtrArray) locales = spell_pack_list(owned_root, changes_root);
        gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(locale));
        g_autoptr(GString) summary = g_string_new(NULL);
        for (guint i = 0; i < locales->len; ++i) {
            const char *id = g_ptr_array_index(locales, i);
            append_locale(GTK_COMBO_BOX_TEXT(locale), owned_root, id);
            g_autofree char *name = spell_pack_display_name(id);
            g_string_append_printf(summary, "%s: %s\n", name,
                spell_pack_present(owned_root, id) ? "Installed" : "Not installed");
        }
        if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(locale), selection))
            gtk_combo_box_set_active(GTK_COMBO_BOX(locale), 0);
        gtk_label_set_text(GTK_LABEL(overview), summary->str);
        update_status(GTK_COMBO_BOX(locale), &m);
        response = gtk_dialog_run(GTK_DIALOG(dialog));
        if (!editor->window || response < IMPORT_PACK || response > SHORTCUTS)
            break;
        const char *active = gtk_combo_box_get_active_id(GTK_COMBO_BOX(locale));
        if (!active)
            continue;
        g_free(selection);
        selection = g_strdup(active);
        const char *id = selection;
        if (response == SHORTCUTS) {
            shortcut_dialog(editor, GTK_WINDOW(dialog), owned_root, locales);
            continue;
        }
        g_autoptr(GError) error = NULL;
        gboolean ok = TRUE;
        if (response == IMPORT_PACK || response == EXPORT_PACK ||
            response == IMPORT_CHANGES || response == EXPORT_CHANGES) {
            gboolean save = response == EXPORT_PACK || response == EXPORT_CHANGES;
            gboolean changes = response == IMPORT_CHANGES || response == EXPORT_CHANGES;
            g_autofree char *zip = choose_zip(GTK_WINDOW(dialog), save, id, changes);
            if (!editor->window)
                break;
            if (!zip)
                continue;
            if (save && !g_str_has_suffix(zip, ".zip") && !g_str_has_suffix(zip, ".ZIP")) {
                editor_show_error(editor, "ZIP filename required", "Choose a filename ending in .zip.");
                continue;
            }
            if (response == IMPORT_PACK) {
                /* The dropdown is for existing packs and user changes. An import
                 * uses the actual language of the validated ZIP snapshot. */
                g_autoptr(DictionaryPackImport) pack = dictionary_archive_prepare_pack(owned_root, zip, &error);
                if (!pack) {
                    ok = FALSE;
                } else {
                    const char *detected = dictionary_archive_prepared_language(pack);
                    gboolean replace = FALSE;
                    ok = dictionary_archive_pack_has_files(owned_root, detected, &replace, &error);
                    if (ok && replace) {
                        g_autofree char *name = spell_pack_display_name(detected);
                        g_autofree char *title = g_strdup_printf("Replace %s dictionary pack?", name);
                        if (!confirm(GTK_WINDOW(dialog), title,
                            "The existing files for this language will be replaced. User changes remain separate."))
                            continue;
                    }
                    if (!editor->window)
                        break;
                    if (ok) {
                        ok = dictionary_archive_commit_pack(pack, replace, &error);
                        if (ok) {
                            g_free(selection);
                            selection = g_strdup(detected);
                        }
                    }
                }
            } else if (response == EXPORT_PACK) {
                ok = dictionary_archive_export_pack(owned_root, id, zip, &error);
            } else if (response == IMPORT_CHANGES) {
                ok = import_changes(editor, GTK_WINDOW(dialog), id, zip, &error);
            } else {
                g_autoptr(GHashTable) rules = load(editor, id, &error);
                ok = rules && dictionary_archive_export_changes(id, rules, zip, &error);
            }
        } else if (response == DELETE_PACK) {
            if (confirm(GTK_WINDOW(dialog), "Delete selected dictionary?", "The installed dictionary pack will be removed. Personal changes will be retained."))
                ok = dictionary_archive_delete_pack(owned_root, id, &error);
        } else if (response == EDIT_CHANGES) {
            ok = edit_changes(editor, GTK_WINDOW(dialog), id, &error);
        } else if (response == RESET_CHANGES) {
            g_autoptr(GHashTable) before = load(editor, id, &error);
            if (!before)
                ok = FALSE;
            else if (confirm(GTK_WINDOW(dialog), "Reset user dictionary changes?", "All personal rules for this language will be removed, but the base dictionary will remain.")) {
                g_autoptr(GHashTable) empty = dictionary_changes_new();
                g_autoptr(GHashTable) saved = dictionary_changes_update(editor->config_dir, id,
                    preferences_key_file(editor->preferences), before, empty, DICTIONARY_CHANGES_REPLACE, &error);
                ok = saved != NULL;
            }
        } else if (response == OPEN_FOLDER) {
            g_autoptr(DictionaryLock) lock = dictionary_lock_acquire(owned_root, ".dictionary-packs.lock", &error);
            if (!lock) {
                ok = FALSE;
            } else {
                for (guint i = 0; i < SPELL_PACK_COUNT; ++i) {
                    g_autofree char *folder = g_build_filename(owned_root, spell_pack_id(i), NULL);
                    if (g_mkdir_with_parents(folder, 0700) != 0) {
                        g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not create locale folder.");
                        ok = FALSE; break;
                    }
                }
                g_clear_pointer(&lock, dictionary_lock_release);
                if (ok) {
                    g_autofree char *uri = g_filename_to_uri(owned_root, NULL, &error);
                    ok = uri && gtk_show_uri_on_window(GTK_WINDOW(dialog), uri, GDK_CURRENT_TIME, &error);
                }
            }
        }
        if (!ok && editor->window)
            editor_show_error(editor, "Dictionary Manager", error ? error->message : "Operation failed.");
    } while (editor->window);
    gtk_widget_destroy(dialog);
    g_object_unref(dialog);
}
