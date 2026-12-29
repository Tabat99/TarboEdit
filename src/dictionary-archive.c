/* ZIP containers contain data only. Never pass archive paths to an extractor. */
#include "dictionary-archive.h"
#include "dictionary-lock.h"
#include "dictionary-changes.h"
#include "spell-dictionary.h"
#include "bounded-file.h"
#include <archive.h>
#include <archive_entry.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <string.h>

enum { ZIP_LIMIT = 24 * 1024 * 1024, ENTRY_LIMIT = 8 * 1024 * 1024,
       TOTAL_LIMIT = 32 * 1024 * 1024, MAX_ENTRIES = 128 };

static gboolean invalid(GError **error, const char *message)
{
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, message);
    return FALSE;
}
static gboolean system_error(GError **error, const char *message)
{
    g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), "%s: %s", message, g_strerror(errno));
    return FALSE;
}
static gboolean archive_error(struct archive *a, GError **error)
{
    return invalid(error, archive_error_string(a) ? archive_error_string(a) : "Invalid ZIP archive.");
}
static GHashTable *files_new(void)
{
    return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_bytes_unref);
}

/* Flat, portable basenames for recognised files; reject unsafe paths even
 * for entries we would otherwise ignore. Never use an archive name as a path. */
static gboolean safe_path(const char *path)
{
    if (!path || !*path || strlen(path) > 512 || path[0] == '/' ||
        strchr(path, '\\') || strchr(path, ':'))
        return FALSE;
    g_auto(GStrv) parts = g_strsplit(path, "/", -1);
    for (guint i = 0; parts[i]; ++i) {
        if (g_str_equal(parts[i], "..") ||
            (!*parts[i] && parts[i+1]))
            return FALSE;
        for (const unsigned char *p = (const unsigned char *)parts[i]; *p; ++p)
            if (*p < 32 || *p == 127)
                return FALSE;
    }
    return TRUE;
}
static gboolean portable_filename(const char *name)
{
    if (!name || !*name || strlen(name) > 100 || name[0] == '.' ||
        name[strlen(name)-1] == '.' || name[strlen(name)-1] == ' ')
        return FALSE;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_' && *p != '.' && *p != ' ')
            return FALSE;
    return TRUE;
}
static gboolean notice(const char *name)
{
    if (!portable_filename(name))
        return FALSE;
    g_autofree char *lower = g_ascii_strdown(name, -1);
    const char *extension = strrchr(lower, '.');
    if (extension && !g_str_equal(extension, ".txt") && !g_str_equal(extension, ".md") &&
        !g_str_equal(extension, ".rst") && !g_str_equal(extension, ".html") &&
        !g_str_equal(extension, ".htm") && !g_str_equal(extension, ".license") &&
        !g_str_has_prefix(extension, ".en_"))
        return FALSE;
    const char *prefixes[] = {"license", "licence", "readme", "copying", "copyright", "notice", "authors", "changelog"};
    for (guint i = 0; i < G_N_ELEMENTS(prefixes); ++i)
        if (g_str_has_prefix(lower, prefixes[i]))
            return TRUE;
    return FALSE;
}
static gboolean overlay(const char *name)
{
    return g_str_equal(name, "accepted.txt") || g_str_equal(name, "rejected.txt") ||
           g_str_equal(name, "replacements.txt");
}
static gboolean recognised(const char *name)
{
    return portable_filename(name) &&
        (g_str_has_suffix(name, ".aff") || g_str_has_suffix(name, ".dic") ||
         overlay(name) || notice(name) || g_str_equal(name, "pack.ini") || g_str_equal(name, "changes.ini"));
}

/* Both on-disk imports and the embedded ZIPs use the same bounded parser. */
static GHashTable *read_zip_data(const void *data, gsize size, GError **error)
{
    if (!data || !size || size > ZIP_LIMIT) {
        invalid(error, "ZIP is empty or exceeds the size limit.");
        return NULL;
    }
    struct archive *a = archive_read_new();
    archive_read_support_format_zip(a);
    if (archive_read_open_memory(a, data, size) != ARCHIVE_OK) {
        archive_error(a, error);
        archive_read_free(a);
        return NULL;
    }
    g_autoptr(GHashTable) files = files_new();
    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    guint entries = 0;
    gsize total = 0;
    struct archive_entry *entry;
    int result;
    while ((result = archive_read_next_header(a, &entry)) == ARCHIVE_OK) {
        const char *name = archive_entry_pathname(entry);
        unsigned int type = archive_entry_filetype(entry);
        if (++entries > MAX_ENTRIES || !safe_path(name) ||
            archive_entry_symlink(entry) || archive_entry_hardlink(entry) ||
            archive_entry_is_encrypted(entry) > 0 || (type != AE_IFREG && type != AE_IFDIR)) {
            invalid(error, "ZIP contains unsafe paths, links, encrypted entries or too many files.");
            goto fail;
        }
        if (type == AE_IFDIR) {
            if (archive_read_data_skip(a) != ARCHIVE_OK) { archive_error(a, error); goto fail; }
            continue;
        }
        const char *base = strrchr(name, '/');
        base = base ? base + 1 : name;
        gboolean keep = recognised(base);
        g_autofree char *lower = g_ascii_strdown(base, -1);
        if (keep && !g_hash_table_add(seen, g_steal_pointer(&lower))) {
            invalid(error, "ZIP contains duplicate dictionary or metadata filenames.");
            goto fail;
        }
        if (archive_entry_size(entry) < 0 || archive_entry_size(entry) > ENTRY_LIMIT) {
            invalid(error, "ZIP entry exceeds the size limit."); goto fail;
        }
        g_autoptr(GByteArray) bytes = g_byte_array_new();
        char chunk[16384];
        la_ssize_t n;
        gsize count = 0;
        while ((n = archive_read_data(a, chunk, sizeof chunk)) > 0) {
            if ((gsize)n > ENTRY_LIMIT - count || (gsize)n > TOTAL_LIMIT - total) {
                invalid(error, "ZIP uncompressed data exceeds the size limit."); goto fail;
            }
            count += (gsize)n; total += (gsize)n;
            if (keep)
                g_byte_array_append(bytes, (const guint8 *)chunk, (guint)n);
        }
        if (n < 0 || count != (gsize)archive_entry_size(entry)) {
            invalid(error, "ZIP entry could not be read completely."); goto fail;
        }
        if (keep)
            g_hash_table_insert(files, g_strdup(base), g_byte_array_free_to_bytes(g_steal_pointer(&bytes)));
    }
    if (result != ARCHIVE_EOF || archive_read_close(a) != ARCHIVE_OK) {
        archive_error(a, error);
        goto fail;
    }
    archive_read_free(a);
    return g_steal_pointer(&files);
fail:
    archive_read_free(a);
    return NULL;
}

static GHashTable *read_zip(const char *path, GError **error)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    gsize size = 0;
    g_autofree char *data = bounded_file_read(file, ZIP_LIMIT, &size, NULL, NULL, error);
    return data ? read_zip_data(data, size, error) : NULL;
}

static gboolean meta(GHashTable *files, const char *name, const char *type, const char *id,
                     gboolean required, GError **error)
{
    GBytes *b = g_hash_table_lookup(files, name);
    if (!b)
        return !required || invalid(error, "Required TarboEdit archive metadata is missing.");
    gsize n;
    const char *data = g_bytes_get_data(b, &n);
    g_autoptr(GKeyFile) key = g_key_file_new();
    if (!n || n > 65536 || memchr(data, 0, n) || !g_utf8_validate(data, n, NULL) ||
        !g_key_file_load_from_data(key, data, n, G_KEY_FILE_NONE, NULL))
        return invalid(error, "Invalid archive metadata.");
    g_autofree char *language = g_key_file_get_string(key, "TarboEdit", "Language", NULL);
    g_autofree char *kind = g_key_file_get_string(key, "TarboEdit", "Type", NULL);
    if (g_key_file_get_integer(key, "TarboEdit", "Format", NULL) != 1 ||
        g_strcmp0(language, id) || g_strcmp0(kind, type))
        return invalid(error, "The ZIP type, format or language does not match the selected operation.");
    return TRUE;
}
static void add_meta(GHashTable *files, const char *name, const char *type, const char *id)
{
    char *text = g_strdup_printf("[TarboEdit]\nFormat=1\nType=%s\nLanguage=%s\n", type, id);
    gsize size = strlen(text);
    g_hash_table_replace(files, g_strdup(name), g_bytes_new_take(text, size));
}

static la_ssize_t write_callback(struct archive *a, void *client, const void *data, size_t size)
{
    GByteArray *out = client;
    if (size > ZIP_LIMIT - out->len) {
        archive_set_error(a, EFBIG, "ZIP output exceeds size limit");
        return -1;
    }
    g_byte_array_append(out, data, (guint)size);
    return (la_ssize_t)size;
}
static gboolean write_zip(GHashTable *files, const char *path, GError **error)
{
    g_autoptr(GByteArray) out = g_byte_array_new();
    struct archive *a = archive_write_new();
    if (archive_write_set_format_zip(a) != ARCHIVE_OK ||
        archive_write_open(a, out, NULL, write_callback, NULL) != ARCHIVE_OK) {
        archive_error(a, error); archive_write_free(a); return FALSE;
    }
    GHashTableIter it;
    gpointer name, value;
    gboolean ok = TRUE;
    g_hash_table_iter_init(&it, files);
    while (ok && g_hash_table_iter_next(&it, &name, &value)) {
        struct archive_entry *entry = archive_entry_new();
        gsize size;
        const void *bytes = g_bytes_get_data(value, &size);
        archive_entry_set_pathname(entry, name);
        archive_entry_set_filetype(entry, AE_IFREG);
        archive_entry_set_perm(entry, 0600);
        archive_entry_set_size(entry, (la_int64_t)size);
        ok = archive_write_header(a, entry) == ARCHIVE_OK &&
             (!size || archive_write_data(a, bytes, size) == (la_ssize_t)size) &&
             archive_write_finish_entry(a) == ARCHIVE_OK;
        archive_entry_free(entry);
    }
    if (!ok || archive_write_close(a) != ARCHIVE_OK) {
        archive_error(a, error); archive_write_free(a); return FALSE;
    }
    archive_write_free(a);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    return g_file_replace_contents(file, (const char *)out->data, out->len, NULL, FALSE,
        G_FILE_CREATE_PRIVATE | G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, error);
}

/* Only remove a directory managed by TarboEdit, never follow a link. */
static gboolean remove_tree_at(const char *path, guint depth)
{
    if (depth > 16)
        return FALSE;
    g_autoptr(GFile) file = g_file_new_for_path(path);
    if (g_file_query_file_type(file, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) != G_FILE_TYPE_DIRECTORY)
        return g_file_delete(file, NULL, NULL);
    g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
    if (!dir)
        return FALSE;
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *child = g_build_filename(path, name, NULL);
        if (!remove_tree_at(child, depth + 1))
            return FALSE;
    }
    g_clear_pointer(&dir, g_dir_close);
    return g_rmdir(path) == 0;
}
static gboolean remove_tree(const char *path) { return remove_tree_at(path, 0); }
static gboolean write_pack_file(const char *folder, const char *name, GBytes *b, GError **error)
{
    g_autofree char *path = g_build_filename(folder, name, NULL);
    gsize size;
    const char *data = g_bytes_get_data(b, &size);
    return g_file_set_contents(path, data ? data : "", size, error);
}

struct DictionaryPackImport {
    char *id; /* Validated canonical locale identifier. */
    char *stage, *candidate, *target, *backup;
    gboolean preserve, committed;
};

void dictionary_archive_prepared_free(DictionaryPackImport *pack)
{
    if (!pack)
        return;
    if (pack->stage && !pack->preserve && !remove_tree(pack->stage))
        g_warning("Dictionary staging files remain in %s", pack->stage);
    g_free(pack->id);
    g_free(pack->stage);
    g_free(pack->candidate);
    g_free(pack->target);
    g_free(pack->backup);
    g_free(pack);
}

const char *dictionary_archive_prepared_language(const DictionaryPackImport *pack)
{
    return pack ? pack->id : NULL;
}

/* An empty locale directory is not an installed pack. A nonempty directory,
 * incomplete pack, symlink or other existing object must never be removed
 * without a replacement decision. Do not follow links. */
static gboolean path_contents(const char *path, gboolean *exists, gboolean *has_files, GError **error)
{
    *exists = *has_files = FALSE;
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GError) local = NULL;
    g_autoptr(GFileInfo) info = g_file_query_info(file, G_FILE_ATTRIBUTE_STANDARD_TYPE,
        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, &local);
    if (!info) {
        if (g_error_matches(local, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
            return TRUE;
        g_propagate_error(error, g_steal_pointer(&local));
        return FALSE;
    }
    *exists = TRUE;
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_DIRECTORY) {
        *has_files = TRUE;
        return TRUE;
    }
    g_autoptr(GDir) dir = g_dir_open(path, 0, error);
    if (!dir)
        return FALSE;
    *has_files = g_dir_read_name(dir) != NULL;
    return TRUE;
}

static gboolean pack_has_files_unlocked(const char *root, const char *id, gboolean *has_files, GError **error)
{
    if (!spell_pack_known(id))
        return invalid(error, "Unknown dictionary language.");
    g_autofree char *target = g_build_filename(root, id, NULL);
    gboolean exists;
    return path_contents(target, &exists, has_files, error);
}

gboolean dictionary_archive_pack_has_files(const char *root, const char *id, gboolean *has_files, GError **error)
{
    g_autoptr(DictionaryLock) lock = dictionary_lock_acquire(root, ".dictionary-packs.lock", error);
    return lock && pack_has_files_unlocked(root, id, has_files, error);
}

/* Detect a complete, correctly named pair rather than the file name of the
 * ZIP or the current menu selection. UK -ise is an alias, not another language. */
static const char *pack_pair(GHashTable *files, const char *id)
{
    const char *stems[] = {id, g_str_equal(id, "en_GB") ? "en_GB-ise" : NULL, NULL};
    for (guint i = 0; stems[i]; ++i) {
        g_autofree char *aff = g_strconcat(stems[i], ".aff", NULL);
        g_autofree char *dic = g_strconcat(stems[i], ".dic", NULL);
        if (g_hash_table_contains(files, aff) && g_hash_table_contains(files, dic))
            return stems[i];
    }
    return NULL;
}

static DictionaryPackImport *prepare_pack_files(const char *root, GHashTable *files, GError **error)
{
    if (g_hash_table_contains(files, "changes.ini")) {
        invalid(error, "This is a change archive, not a dictionary pack.");
        return NULL;
    }

    g_autofree char *id = NULL;
    GHashTableIter scan;
    gpointer name_key;
    g_hash_table_iter_init(&scan, files);
    while (g_hash_table_iter_next(&scan, &name_key, NULL)) {
        const char *name = name_key;
        if (!g_str_has_suffix(name, ".aff"))
            continue;
        g_autofree char *candidate = g_strndup(name, strlen(name) - 4);
        if (g_str_equal(candidate, "en_GB-ise")) {
            g_free(candidate);
            candidate = g_strdup("en_GB");
        }
        if (!spell_pack_known(candidate) || !pack_pair(files, candidate))
            continue;
        if (id && !g_str_equal(id, candidate)) {
            invalid(error, "The ZIP contains more than one dictionary language. Import one language per ZIP.");
            return NULL;
        }
        if (!id) id = g_steal_pointer(&candidate);
    }
    if (!id) {
        invalid(error, "ZIP must contain a matching UTF-8 .aff and .dic pair named for a language (e.g. fr or de_DE).");
        return NULL;
    }
    const char *stem = pack_pair(files, id);
    if (!meta(files, "pack.ini", "Dictionary", id, FALSE, error))
        return NULL;

    g_autofree char *an = g_strconcat(stem, ".aff", NULL);
    g_autofree char *dn = g_strconcat(stem, ".dic", NULL);
    if (g_mkdir_with_parents(root, 0700) != 0) {
        system_error(error, "Could not create dictionary folder");
        return NULL;
    }
    g_autofree char *stage = g_build_filename(root, ".import-XXXXXX", NULL);
    if (!g_mkdtemp(stage)) {
        system_error(error, "Could not create dictionary staging directory");
        return NULL;
    }
    g_autoptr(DictionaryPackImport) pack = g_new0(DictionaryPackImport, 1);
    pack->id = g_strdup(id);
    pack->stage = g_steal_pointer(&stage);
    pack->candidate = g_build_filename(pack->stage, id, NULL);
    pack->target = g_build_filename(root, id, NULL);
    pack->backup = g_build_filename(pack->stage, "previous", NULL);
    if (g_mkdir(pack->candidate, 0700) != 0) {
        system_error(error, "Could not create staging folder");
        return NULL;
    }
    add_meta(files, "pack.ini", "Dictionary", id);
    GHashTableIter it;
    gpointer name, value;
    g_hash_table_iter_init(&it, files);
    while (g_hash_table_iter_next(&it, &name, &value))
        if (g_str_equal(name, an) || g_str_equal(name, dn) || overlay(name) || notice(name) ||
            g_str_equal(name, "pack.ini"))
            if (!write_pack_file(pack->candidate, name, value, error))
                return NULL;
    SpellDictionary *dict = spell_dictionary_open(pack->stage, id, error);
    if (!dict)
        return NULL;
    spell_dictionary_free(dict);
    return g_steal_pointer(&pack);
}

DictionaryPackImport *dictionary_archive_prepare_pack(const char *root, const char *zip, GError **error)
{
    g_autoptr(GHashTable) files = read_zip(zip, error);
    return files ? prepare_pack_files(root, files, error) : NULL;
}

static void restore_pack(DictionaryPackImport *pack, GError **error)
{
    if (g_rename(pack->backup, pack->target) != 0) {
        pack->preserve = TRUE;
        g_prefix_error(error, "Previous dictionary retained in %s. ", pack->backup);
    }
}

static gboolean commit_unlocked(DictionaryPackImport *pack, gboolean allow_replace, GError **error)
{
    if (!pack || pack->committed || pack->preserve)
        return invalid(error, "No validated dictionary ready to install.");
    gboolean exists, has_files;
    if (!path_contents(pack->target, &exists, &has_files, error))
        return FALSE;
    if (has_files && !allow_replace)
        return invalid(error, "Dictionary files appeared before installation. Import again to confirm replacement.");

    if (exists) {
        if (g_rename(pack->target, pack->backup) != 0)
            return system_error(error, "Could not move existing dictionary aside");
        /* Recheck the displaced object, so an unconfirmed first-time import
         * cannot discard a pack that appeared between the check and rename. */
        if (!allow_replace) {
            gboolean moved, populated;
            if (!path_contents(pack->backup, &moved, &populated, error)) {
                restore_pack(pack, error);
                return FALSE;
            }
            if (!moved || populated) {
                invalid(error, "Dictionary files changed before installation. Import again to confirm replacement.");
                restore_pack(pack, error);
                return FALSE;
            }
        }
    }
    if (g_rename(pack->candidate, pack->target) != 0) {
        system_error(error, "Could not install dictionary");
        if (exists)
            restore_pack(pack, error);
        return FALSE;
    }
    pack->committed = TRUE;
    return TRUE;
}

gboolean dictionary_archive_commit_pack(DictionaryPackImport *pack, gboolean allow_replace, GError **error)
{
    if (!pack)
        return invalid(error, "No validated dictionary ready to install.");
    g_autofree char *root = g_path_get_dirname(pack->target);
    g_autoptr(DictionaryLock) lock = dictionary_lock_acquire(root, ".dictionary-packs.lock", error);
    return lock && commit_unlocked(pack, allow_replace, error);
}

gboolean dictionary_archive_import_pack(const char *root, const char *id, const char *zip, GError **error)
{
    if (!spell_pack_known(id))
        return invalid(error, "Unknown dictionary language.");
    g_autoptr(DictionaryPackImport) pack = dictionary_archive_prepare_pack(root, zip, error);
    if (!pack)
        return FALSE;
    if (!g_str_equal(pack->id, id))
        return invalid(error, "Dictionary language does not match the requested language.");
    return dictionary_archive_commit_pack(pack, TRUE, error);
}

/* A per-language marker is kept beside (not inside) its pack directory:
 * deleting a dictionary deliberately does not remove its provisioning history.
 * A failed import leaves the marker absent, so a later launch can retry. */
gboolean dictionary_archive_provision_pack(const char *root, const char *id,
                                           GBytes *zip, GError **error)
{
    if (!spell_pack_known(id) || !zip)
        return invalid(error, "Invalid bundled dictionary.");
    if (!spell_dictionary_supported())
        return TRUE;

    g_autoptr(DictionaryLock) lock = dictionary_lock_acquire(root, ".dictionary-packs.lock", error);
    if (!lock)
        return FALSE;
    g_autofree char *marker_name = g_strdup_printf(".bundled-%s", id);
    g_autofree char *marker_path = g_build_filename(root, marker_name, NULL);
    gboolean exists, has_files;
    if (!path_contents(marker_path, &exists, &has_files, error))
        return FALSE;
    if (exists)
        return TRUE;

    /* Preserve any existing pack, even a partial or customised one. */
    if (!pack_has_files_unlocked(root, id, &has_files, error))
        return FALSE;
    if (!has_files) {
        gsize size;
        const void *data = g_bytes_get_data(zip, &size);
        g_autoptr(GHashTable) files = read_zip_data(data, size, error);
        if (!files)
            return FALSE;
        g_autoptr(DictionaryPackImport) pack = prepare_pack_files(root, files, error);
        if (!pack)
            return FALSE;
        if (!g_str_equal(pack->id, id))
            return invalid(error, "Bundled dictionary language mismatch.");
        /* No replacement is ever authorised by automatic provisioning. */
        if (!commit_unlocked(pack, FALSE, error))
            return FALSE;
    }
    g_autoptr(GFile) marker = g_file_new_for_path(marker_path);
    return g_file_replace_contents(marker, "1\n", 2, NULL, FALSE,
        G_FILE_CREATE_PRIVATE | G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, error);
}

static gboolean add_disk(GHashTable *files, const char *path, const char *name, GError **error)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    gsize size;
    char *data = bounded_file_read(file, ENTRY_LIMIT, &size, NULL, NULL, error);
    if (!data)
        return FALSE;
    g_hash_table_replace(files, g_strdup(name), g_bytes_new_take(data, size));
    return TRUE;
}
gboolean dictionary_archive_export_pack(const char *root, const char *id, const char *zip, GError **error)
{
    g_autoptr(DictionaryLock) lock = dictionary_lock_acquire(root, ".dictionary-packs.lock", error);
    if (!lock)
        return FALSE;
    g_autofree char *aff = NULL, *dic = NULL;
    if (!spell_pack_paths(root, id, &aff, &dic))
        return invalid(error, "Dictionary is not installed.");
    g_autoptr(GHashTable) files = files_new();
    g_autofree char *an = g_path_get_basename(aff), *dn = g_path_get_basename(dic);
    if (!add_disk(files, aff, an, error) || !add_disk(files, dic, dn, error))
        return FALSE;
    g_autofree char *folder = g_build_filename(root, id, NULL);
    g_autoptr(GDir) dir = g_dir_open(folder, 0, error);
    if (!dir)
        return FALSE;
    const char *name;
    gsize total = g_bytes_get_size(g_hash_table_lookup(files, an)) +
                  g_bytes_get_size(g_hash_table_lookup(files, dn));
    while ((name = g_dir_read_name(dir))) {
        if (!overlay(name) && !notice(name))
            continue;
        g_autofree char *path = g_build_filename(folder, name, NULL);
        if (!g_file_test(path, G_FILE_TEST_IS_REGULAR) || g_file_test(path, G_FILE_TEST_IS_SYMLINK))
            continue;
        if (g_hash_table_size(files) >= MAX_ENTRIES - 1 || !add_disk(files, path, name, error)) {
            if (!error || !*error) invalid(error, "Too many dictionary pack files.");
            return FALSE;
        }
        total += g_bytes_get_size(g_hash_table_lookup(files, name));
        if (total > TOTAL_LIMIT)
            return invalid(error, "Dictionary pack exceeds export size limit.");
    }
    add_meta(files, "pack.ini", "Dictionary", id);
    return write_zip(files, zip, error);
}

gboolean dictionary_archive_delete_pack(const char *root, const char *id, GError **error)
{
    if (!spell_pack_known(id))
        return invalid(error, "Unknown dictionary language.");
    g_autoptr(DictionaryLock) lock = dictionary_lock_acquire(root, ".dictionary-packs.lock", error);
    if (!lock)
        return FALSE;
    g_autofree char *target = g_build_filename(root, id, NULL);
    if (!g_file_test(target, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK))
        return TRUE;
    g_autofree char *stage = g_build_filename(root, ".deleted-XXXXXX", NULL);
    if (!g_mkdtemp(stage))
        return system_error(error, "Could not create dictionary removal folder");
    g_autofree char *backup = g_build_filename(stage, "pack", NULL);
    if (g_rename(target, backup) != 0) {
        g_rmdir(stage);
        return system_error(error, "Could not remove dictionary");
    }
    if (!remove_tree(stage))
        g_warning("Deleted dictionary files remain in %s", stage);
    return TRUE;
}

GHashTable *dictionary_archive_import_changes(const char *id, const char *zip, GError **error)
{
    if (!spell_pack_known(id)) {
        invalid(error, "Unknown dictionary language."); return NULL;
    }
    g_autoptr(GHashTable) files = read_zip(zip, error);
    if (!files || !meta(files, "changes.ini", "Changes", id, TRUE, error))
        return NULL;
    if (g_hash_table_contains(files, "pack.ini")) {
        invalid(error, "Dictionary pack and change archives must be separate."); return NULL;
    }
    g_autoptr(GHashTable) rules = dictionary_changes_new();
    const char *names[] = {"accepted.txt", "rejected.txt", "replacements.txt"};
    const char *kinds[] = {DICTIONARY_ACCEPT, DICTIONARY_REJECT, DICTIONARY_REPLACE};
    for (guint i = 0; i < G_N_ELEMENTS(names); ++i) {
        GBytes *bytes = g_hash_table_lookup(files, names[i]);
        if (!bytes)
            continue;
        gsize n;
        const char *data = g_bytes_get_data(bytes, &n);
        if (!dictionary_changes_parse(rules, data ? data : "", n, kinds[i], error))
            return NULL;
    }
    return g_steal_pointer(&rules);
}

gboolean dictionary_archive_export_changes(const char *id, GHashTable *rules, const char *zip, GError **error)
{
    if (!spell_pack_known(id))
        return invalid(error, "Unknown dictionary language.");
    g_autoptr(GHashTable) files = files_new();
    add_meta(files, "changes.ini", "Changes", id);
    GString *lists[] = {g_string_new(NULL), g_string_new(NULL), g_string_new(NULL)};
    GHashTableIter iter;
    gpointer key, value;
    g_hash_table_iter_init(&iter, rules);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
        const char *rule = value;
        if (g_str_equal(rule, DICTIONARY_ACCEPT))
            g_string_append_printf(lists[0], "%s\n", (char *)key);
        else if (g_str_equal(rule, DICTIONARY_REJECT))
            g_string_append_printf(lists[1], "%s\n", (char *)key);
        else
            g_string_append_printf(lists[2], "%s=%s\n", (char *)key, rule + strlen(DICTIONARY_REPLACE));
    }
    const char *names[] = {"accepted.txt", "rejected.txt", "replacements.txt"};
    for (guint i = 0; i < G_N_ELEMENTS(names); ++i) {
        gsize n = lists[i]->len;
        g_hash_table_insert(files, g_strdup(names[i]), g_bytes_new_take(g_string_free(lists[i], FALSE), n));
    }
    return write_zip(files, zip, error);
}
