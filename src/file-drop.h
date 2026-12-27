/* Internal interface for URI drops on the window and source views. */
#ifndef TARBOEDIT_FILE_DROP_H
#define TARBOEDIT_FILE_DROP_H

#include "editor-private.h"

void file_drop_attach_view(Document *doc);
void file_drop_attach_window(Editor *editor);

#endif
