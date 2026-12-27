/* Internal interface for document file operations. */
#ifndef TARBOEDIT_FILE_IO_H
#define TARBOEDIT_FILE_IO_H

#include "editor-private.h"

gboolean file_io_save_document(Document *doc, gboolean save_as);
void file_io_open_file(Editor *editor, GFile *file, gboolean new_tab, TextEncoding requested);
void file_io_choose_files(Editor *editor);
void file_io_change_document_encoding(Document *doc, gboolean reopen);
char *file_io_read_with_cancel(Editor *editor, GFile *file, gsize limit,
                               TextEncoding requested, TextEncoding *encoding,
                               char **revision, GError **error);

/* The page owns the document; cancel monitoring before destroying it. */
void file_io_watch_document(Document *doc);
void file_io_stop_monitoring(Document *doc);
void file_io_connect_notice(Document *doc);
void file_io_init_recent_menu(Editor *editor);

#endif
