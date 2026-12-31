/*
 * Private application state shared by TarboEdit's implementation modules.
 * This header is not an installed/public API. The application still owns
 * the Editor; each notebook page still owns its Document.
 */
#ifndef TARBOEDIT_EDITOR_PRIVATE_H
#define TARBOEDIT_EDITOR_PRIVATE_H

#include <gtksourceview/gtksource.h>
#include "about.h"
#include "preferences.h"
#include "search.h"
#include "textfile.h"

#define TARBOEDIT_WINDOW_TITLE TARBOEDIT_NAME " " TARBOEDIT_VERSION

typedef enum {
    TOOLBAR_FILE,
    TOOLBAR_EDIT,
    TOOLBAR_VIEW,
    TOOLBAR_LANGUAGES,
    TOOLBAR_TOOLS,
    TOOLBAR_SPELLING,
    TOOLBAR_HELP,
    TOOLBAR_MENU_COUNT
} ToolbarMenu;

typedef struct {
    GtkApplication *application;
    GtkWidget *window;
    GtkHeaderBar *header;
    GtkNotebook *notebook;
    GtkFlowBox *tab_strip;
    GtkScrolledWindow *tab_scroll;
    guint tab_layout_idle;
    gboolean tab_fullscreen_requested;
    GtkMenuButton *language_picker;
    GtkLabel *language_label;
    GtkComboBoxText *scheme_picker;
    GtkWidget *toolbar;
    GtkWidget *toolbar_buttons[TOOLBAR_MENU_COUNT];
    GtkWidget *toolbar_separators[TOOLBAR_MENU_COUNT];
    GtkWidget *toolbar_picker_separator;
    GtkWidget *status;
    GtkLabel *document_status;
    GtkLabel *language_status;
    GtkWidget *line_ending_button;
    GtkCssProvider *css;
    GtkCssProvider *zoom_css;
    guint festive_clock;
    GKeyFile *festive_config;
    FestiveTheme festive_test_mode;
    gboolean festive_testing; /* Set only by --festivetesting in this process. */
    int zoom_index;
    double zoom_scroll;
    GtkSourceLanguageManager *languages;
    GtkSourceStyleSchemeManager *schemes;
    Preferences *preferences;
    gpointer spelling; /* Owned by spell-check.c. */
    char *recovery_name;
    char *recovered_name;
    GMenu *recent_files;
    GQueue closed_tabs;
    guint session_checkpoint;
    GCancellable *session_write;
    gboolean session_ready;
    gboolean restoring_session;
    char *config_dir;
    char *language_dir;
    char *scheme_dir;
    char *generated_profiles;
    char *font_dir;
    char *font_file;
    gboolean mode7_available;
    gboolean updating_scheme;
    SearchPreferences search;
} Editor;

typedef struct {
    Editor *editor;
    GtkWidget *page;
    GtkWidget *label;
    GtkFlowBoxChild *tab;
    GtkInfoBar *file_notice;
    GtkLabel *file_notice_text;
    GtkSourceView *view;
    GtkCssProvider *scheme_css;
    GtkSourceBuffer *buffer; /* Owned reference; disconnect callbacks at page destruction. */
    gpointer spelling; /* Owned by spell-check.c. */
    GFile *file;
    GFileMonitor *monitor;
    GCancellable *file_check;
    guint file_check_timeout;
    gboolean file_check_pending;
    gboolean external_change;
    char *revision;
    char *language;
    TextEncoding encoding;
    TextEncoding disk_encoding;
    guint line_ending_update;
    const char *line_ending;
} Document;

/* Return the document associated with a notebook page index. */
static inline Document *document_at(Editor *editor, int index)
{
    GtkWidget *page = editor->notebook && index >= 0 ? gtk_notebook_get_nth_page(editor->notebook, index) : NULL;
    return page ? g_object_get_data(G_OBJECT(page), "document") : NULL;
}

/* Return the selected document, or NULL when no page is selected. */
static inline Document *current_document(Editor *editor)
{
    return editor->notebook ? document_at(editor, gtk_notebook_get_current_page(editor->notebook)) : NULL;
}

/* Get the application window as a GtkWindow for dialog and window APIs. */
static inline GtkWindow *window(Editor *editor)
{
    return GTK_WINDOW(editor->window);
}

/* Read an appearance flag, using the supplied default when the key is absent. */
static inline gboolean preference_enabled(Editor *editor, const char *key, gboolean fallback)
{
    return preferences_appearance_enabled(editor->preferences, key, fallback);
}

/* UI services supplied by the application coordinator. */
void editor_show_error(Editor *editor, const char *title, const char *detail);
gboolean editor_save_preferences(Editor *editor);

#endif
