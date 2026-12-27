/*
 * Add TarboEdit to the user's MIME defaults while keeping the prior handlers
 * as ordered fallbacks. Removing the installed desktop entry lets the desktop
 * use those fallbacks without a package script editing the user's files.
 */
#include "file-defaults.h"
#include "bounded-file.h"

#include <gio/gdesktopappinfo.h>
#include <string.h>

#define MIME_SETTINGS_LIMIT (4u * 1024 * 1024)
#define DESKTOP_ID "org.tarboedit.TarboEdit.desktop"
#define DEFAULTS "Default Applications"
#define ADDED "Added Associations"
#define REMOVED "Removed Associations"

/* Check for a desktop entry that can still launch TarboEdit after this run. */
gboolean file_defaults_available(void)
{
    if (g_getenv("APPIMAGE") || g_getenv("TARBOEDIT_APPIMAGE"))
        return FALSE;
    g_autoptr(GDesktopAppInfo) app = g_desktop_app_info_new(DESKTOP_ID);
    return app != NULL;
}

/* Keep recognised text and source MIME types and exclude generic binary types. */
static void add_text_type(GHashTable *types, const char *type)
{
    if (!type || !*type)
        return;
    if (g_str_has_prefix(type, "text/") || g_content_type_is_a(type, "text/plain") ||
        g_content_type_is_a(type, "application/json") || g_content_type_is_a(type, "application/xml"))
        g_hash_table_add(types, g_strdup(type));
}

/* Collect MIME types from installed languages and concrete filename patterns. */
static GHashTable *supported_types(GtkSourceLanguageManager *languages)
{
    GHashTable *types = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    add_text_type(types, "text/plain");

    const char *const *ids = gtk_source_language_manager_get_language_ids(languages);
    for (guint i = 0; ids && ids[i]; ++i) {
        GtkSourceLanguage *language = gtk_source_language_manager_get_language(languages, ids[i]);
        if (!language)
            continue;
        g_auto(GStrv) mime_types = gtk_source_language_get_mime_types(language);
        for (guint j = 0; mime_types && mime_types[j]; ++j) {
            g_autofree char *type = g_content_type_from_mime_type(mime_types[j]);
            add_text_type(types, type);
        }
        g_auto(GStrv) patterns = gtk_source_language_get_globs(language);
        for (guint j = 0; patterns && patterns[j]; ++j) {
            const char *pattern = patterns[j][0] == '*' ? patterns[j] + 1 : patterns[j];
            if (!*pattern || strpbrk(pattern, "*?[]"))
                continue;
            g_autofree char *name = patterns[j][0] == '*' ?
                g_strconcat("sample", pattern, NULL) : g_strdup(pattern);
            gboolean uncertain;
            g_autofree char *type = g_content_type_guess(name, NULL, 0, &uncertain);
            if (!uncertain)
                add_text_type(types, type);
        }
    }
    return types;
}

/* Copy a desktop ID into a handler list if it is useful and new. */
static void append_handler(GPtrArray *handlers, const char *id)
{
    if (!id || !*id)
        return;
    for (guint i = 0; i < handlers->len; ++i) {
        if (g_str_equal(g_ptr_array_index(handlers, i), id))
            return;
    }
    g_ptr_array_add(handlers, g_strdup(id));
}

/* Prepend TarboEdit, preserving the resolved previous default and fallback list. */
static void set_handlers(GKeyFile *settings, const char *group, const char *type, const char *previous)
{
    g_auto(GStrv) existing = g_key_file_get_string_list(settings, group, type, NULL, NULL);
    g_autoptr(GPtrArray) handlers = g_ptr_array_new_with_free_func(g_free);
    append_handler(handlers, DESKTOP_ID);
    append_handler(handlers, previous);
    for (guint i = 0; existing && existing[i]; ++i)
        append_handler(handlers, existing[i]);
    g_key_file_set_string_list(settings, group, type, (const char *const *)handlers->pdata, handlers->len);
}

/* Undo a prior explicit exclusion of TarboEdit for a type the user chose to associate. */
static void remove_exclusion(GKeyFile *settings, const char *type)
{
    g_auto(GStrv) existing = g_key_file_get_string_list(settings, REMOVED, type, NULL, NULL);
    if (!existing)
        return;
    g_autoptr(GPtrArray) remaining = g_ptr_array_new();
    for (guint i = 0; existing[i]; ++i) {
        if (!g_str_equal(existing[i], DESKTOP_ID))
            g_ptr_array_add(remaining, existing[i]);
    }
    if (remaining->len)
        g_key_file_set_string_list(settings, REMOVED, type, (const char *const *)remaining->pdata, remaining->len);
    else
        g_key_file_remove_key(settings, REMOVED, type, NULL);
}

/* Atomically update the standard per-user association file. */
gboolean file_defaults_set(GtkSourceLanguageManager *languages, guint *count, GError **error)
{
    if (!file_defaults_available()) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Install the Linux desktop package before setting file defaults.");
        return FALSE;
    }

    g_autoptr(GFile) dir = g_file_new_for_path(g_get_user_config_dir());
    g_autoptr(GError) local_error = NULL;
    if (!g_file_make_directory_with_parents(dir, NULL, &local_error) &&
        !g_error_matches(local_error, G_IO_ERROR, G_IO_ERROR_EXISTS)) {
        g_propagate_error(error, g_steal_pointer(&local_error));
        return FALSE;
    }
    g_clear_error(&local_error);
    g_autoptr(GFile) file = g_file_get_child(dir, "mimeapps.list");
    g_autofree char *etag = NULL;
    gsize size;
    g_autofree char *contents = bounded_file_read(file, MIME_SETTINGS_LIMIT, &size,
                                                  &etag, NULL, &local_error);
    g_autoptr(GKeyFile) settings = g_key_file_new();
    if (contents) {
        if (!etag || !*etag) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG, "Could not verify the existing MIME settings file.");
            return FALSE;
        }
        if (!g_utf8_validate(contents, size, NULL)) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "The MIME settings must be valid UTF-8.");
            return FALSE;
        }
        if (!g_key_file_load_from_data(settings, contents, size, G_KEY_FILE_KEEP_COMMENTS, error))
            return FALSE;
    } else if (!g_error_matches(local_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
        g_propagate_error(error, g_steal_pointer(&local_error));
        return FALSE;
    }

    g_autoptr(GHashTable) types = supported_types(languages);
    g_autoptr(GList) keys = g_hash_table_get_keys(types);
    keys = g_list_sort(g_steal_pointer(&keys), (GCompareFunc)g_strcmp0);
    for (GList *item = keys; item; item = item->next) {
        const char *type = item->data;
        g_autoptr(GAppInfo) previous = g_app_info_get_default_for_type(type, FALSE);
        set_handlers(settings, DEFAULTS, type, previous ? g_app_info_get_id(previous) : NULL);
        set_handlers(settings, ADDED, type, NULL);
        remove_exclusion(settings, type);
    }

    g_autofree char *updated = g_key_file_to_data(settings, &size, error);
    if (!updated)
        return FALSE;
    if (size > MIME_SETTINGS_LIMIT) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The MIME settings exceed 4 MiB.");
        return FALSE;
    }
    if (!g_file_replace_contents(file, updated, size, etag, FALSE,
                                             G_FILE_CREATE_PRIVATE, NULL, NULL, error))
        return FALSE;
    *count = g_hash_table_size(types);
    return TRUE;
}
