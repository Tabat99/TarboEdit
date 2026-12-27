/* Internal interface for session restoration and checkpoint lifecycle. */
#ifndef TARBOEDIT_SESSION_H
#define TARBOEDIT_SESSION_H

#include "editor-private.h"

void session_init(Editor *editor);
void session_offer_crash_recovery(Editor *editor);
void session_restore_previous(Editor *editor);
void session_remember_closed_tab(Document *doc);
void session_reopen_closed_tab(Editor *editor);
void session_stop_timer(Editor *editor);
void session_detach_window(Editor *editor);
void session_finish_window(Editor *editor);
void session_clear(Editor *editor);

/* Schedule a coalesced recovery checkpoint. */
void editor_schedule_session_checkpoint(Editor *editor);

#endif
