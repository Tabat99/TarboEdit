/* GTK-independent process containment for user-assigned shell commands. */
#ifndef TARBOEDIT_COMMAND_PROCESS_H
#define TARBOEDIT_COMMAND_PROCESS_H

#include <gio/gio.h>

#define COMMAND_HOST_OPTION "--tarboedit-command-host"
/* The command host supplies this trusted, absolute system executable path. */
#define COMMAND_WINDOWS_PREAMBLE "@\"%TARBOEDIT_SYSTEM_CHCP%\" 65001 >nul\r\n@echo off\r\n"
typedef struct _CommandProcess CommandProcess;

/* The launcher must provide stdin and merged stdout/stderr pipes.
 * On Windows the batch file is provided via TARBOEDIT_COMMAND_SCRIPT. */
CommandProcess *command_process_spawn(GSubprocessLauncher *launcher, const char *script, GError **error);
GSubprocess *command_process_subprocess(CommandProcess *process);
void command_process_output_done(CommandProcess *process);
void command_process_stop(CommandProcess *process);
/* Release containment only after successful waiting AND output EOF. */
gboolean command_process_finish(CommandProcess *process, GError **error);
void command_process_free(CommandProcess *process);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CommandProcess, command_process_free)

/* Internal entry point, called before GTK initialization. */
int command_process_host_main(int argc, char **argv);

#endif
