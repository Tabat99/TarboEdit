/* Internal interface for the tab strip and document lifecycle. */
#ifndef TARBOEDIT_TABS_H
#define TARBOEDIT_TABS_H

#include "editor-private.h"

void tabs_build_area(Editor *editor, GtkWidget *layout);
void tabs_clear_window(Editor *editor);
gboolean tabs_confirm_close(Document *doc);
void tabs_close_document(Document *doc);
void tabs_close_group(Editor *editor, const char *command);
void tabs_refresh_line_ending(Document *doc);

/* Verify a retained page is still in a live editor window. */
gboolean tabs_page_is_open(Editor *editor, GtkWidget *page);

/* Document lifecycle and presentation services shared with file and session operations. */
void editor_apply_language(Document *doc);
gboolean editor_document_modified(Document *doc);
void editor_refresh_document(Document *doc);
Document *editor_find_document(Editor *editor, GFile *file);
void editor_select_document(Document *doc);
Document *editor_new_document(Editor *editor);
gboolean editor_is_pristine_blank(Document *doc);

#endif
