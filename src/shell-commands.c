/*
 * User-defined shell commands for F5–F9. Command sets are stored as INI data.
 * Editing or importing a command set never executes its contents. The runner
 * passes the active file through environment variables and captures a bounded
 * amount of output while draining the subprocess pipe asynchronously.
 */

#include "dialog-chrome.h"
#include "shell-commands.h"
#include "bounded-file.h"
#include "command-process.h"

#include <glib/gstdio.h>
#include <string.h>

#ifdef G_OS_WIN32
#define SHELL_GROUP "Cmd"
#define SHELL_LABEL "Windows Command Prompt (cmd.exe)"
#else
#define SHELL_GROUP "Bash"
#define SHELL_LABEL "Bash"
#endif

#define COMMAND_LIMIT (32u * 1024)
#define CONFIG_LIMIT (8u * COMMAND_LIMIT)
#define OUTPUT_LIMIT (256u * 1024)

static const char *const command_keys[] = {"F5", "F6", "F7", "F8", "F9"};

/* Display an error associated with a command or its configuration. */
static void command_error(GtkWindow *parent, const char *title, const char *detail)
{
    GtkWidget *dialog = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", title);
    style_dialog(dialog);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", detail);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

/* Dismiss a launch failure on the next key press. */
static gboolean dismiss_launch_error(GtkWidget *dialog, GdkEventKey *event, gpointer data)
{
    (void)event;
    (void)data;
    gtk_dialog_response(GTK_DIALOG(dialog), GTK_RESPONSE_CLOSE);
    return GDK_EVENT_STOP;
}

/* Wait for acknowledgment before returning from a failed command launch. */
static void command_launch_error(GtkWindow *parent, const char *detail)
{
    GtkWidget *dialog = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "Could not start shell commands");
    style_dialog(dialog);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s\n\nPress any key to return to the editor.", detail);
    g_signal_connect(dialog, "key-press-event", G_CALLBACK(dismiss_launch_error), NULL);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

/* Read a bounded INI command set and verify that it has a usable platform group. */
static GKeyFile *read_command_set(GFile *file, GError **error)
{
    gsize length;
    g_autofree char *contents = bounded_file_read(file, CONFIG_LIMIT, &length, NULL, NULL, error);
    if (!contents)
        return NULL;
    if (!g_utf8_validate(contents, length, NULL)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Expected a UTF-8 command file.");
        return NULL;
    }
    g_autoptr(GKeyFile) config = g_key_file_new();
    if (!g_key_file_load_from_data(config, contents, length, G_KEY_FILE_NONE, error))
        return NULL;
    if (!g_key_file_has_group(config, SHELL_GROUP)) {
        g_set_error(error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_GROUP_NOT_FOUND,
                    "The command file has no [%s] section for this platform.", SHELL_GROUP);
        return NULL;
    }
    for (guint i = 0; i < G_N_ELEMENTS(command_keys); ++i) {
        if (!g_key_file_has_key(config, SHELL_GROUP, command_keys[i], NULL))
            continue;
        g_autofree char *command = g_key_file_get_string(config, SHELL_GROUP, command_keys[i], error);
        if (!command)
            return NULL;
        if (strlen(command) > COMMAND_LIMIT) {
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s exceeds the 32 KiB command limit.", command_keys[i]);
            return NULL;
        }
    }
    return g_steal_pointer(&config);
}

/* Atomically save the command set with private permissions on new files. */
static gboolean write_command_set(GKeyFile *config, GFile *file, GError **error)
{
    gsize size;
    g_autofree char *text = g_key_file_to_data(config, &size, NULL);
    if (size > CONFIG_LIMIT) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "The command set exceeds 256 KiB.");
        return FALSE;
    }
    return g_file_replace_contents(file, text, size, NULL, FALSE,
        G_FILE_CREATE_PRIVATE | G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, error);
}

/* Return the per-user file used when a function key is pressed. */
static GFile *active_command_file(const char *config_dir)
{
    g_autofree char *path = g_build_filename(config_dir, "shell-commands.ini", NULL);
    return g_file_new_for_path(path);
}

/* Choose a local command set for import or export. */
static GFile *choose_command_set(GtkWindow *parent, gboolean save)
{
    GtkWidget *chooser = gtk_file_chooser_dialog_new(save ? "Export Shell Commands" : "Import Shell Commands",
        parent, save ? GTK_FILE_CHOOSER_ACTION_SAVE : GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL, save ? "_Export" : "_Import", GTK_RESPONSE_ACCEPT, NULL);
    style_dialog(chooser);
    gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(chooser), TRUE);
    if (save) {
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser), "tarboedit-commands.ini");
        gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(chooser), TRUE);
    }
    GFile *file = gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT ?
        gtk_file_chooser_get_file(GTK_FILE_CHOOSER(chooser)) : NULL;
    gtk_widget_destroy(chooser);
    return file;
}

/* Populate the draft text buffers from an imported or active command set. */
static void fill_command_buffers(GtkTextBuffer **buffers, GKeyFile *config)
{
    for (guint i = 0; i < G_N_ELEMENTS(command_keys); ++i) {
        g_autofree char *command = config ? g_key_file_get_string(config, SHELL_GROUP, command_keys[i], NULL) : NULL;
        gtk_text_buffer_set_text(buffers[i], command ? command : "", -1);
    }
}

/* Set up a monospaced, scrollable command editor or output pane. */
static GtkWidget *command_text_view(GtkTextBuffer **buffer, gboolean editable)
{
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    GtkWidget *view = gtk_text_view_new();
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), editable);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view), editable);
    if (editable) {
        gtk_style_context_add_class(gtk_widget_get_style_context(scroll), "tarbo-command-pane");
        gtk_style_context_add_class(gtk_widget_get_style_context(view), "tarbo-command-editor");
    }
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 8);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 8);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    return scroll;
}

/* Give the selected command pane keyboard focus when switching keys. */
static void focus_command_page(GtkNotebook *tabs, GtkWidget *page, guint index, gpointer data)
{
    (void)tabs;
    (void)index;
    (void)data;
    gtk_widget_grab_focus(gtk_bin_get_child(GTK_BIN(page)));
}

/* Configure the five assignments. Applying enables them, while import only edits the draft. */
void shell_commands_configure(GtkWindow *parent, const char *config_dir, const char *key)
{
    enum { RESPONSE_IMPORT = 1, RESPONSE_EXPORT };
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Shell Commands", parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_USE_HEADER_BAR,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_APPLY, NULL);
    style_dialog(dialog);

    gtk_window_set_default_size(GTK_WINDOW(dialog), 650, 380);
    GtkBox *content = GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog)));
    GtkWidget *notice = gtk_label_new("Runs through " SHELL_LABEL
        "\nF5–F9 run commands in the active file’s folder. Import only fills the editor."
        "\nUse %f% for the filename, %p% for its folder, or %s% for the full path.");
    gtk_label_set_line_wrap(GTK_LABEL(notice), TRUE);
    gtk_label_set_xalign(GTK_LABEL(notice), 0);
    gtk_box_pack_start(content, notice, FALSE, FALSE, 8);
    /* These are dialog actions even when the title bar is used for Apply and Cancel. */
    gtk_dialog_add_button(GTK_DIALOG(dialog), "_Import…", RESPONSE_IMPORT);
    gtk_dialog_add_button(GTK_DIALOG(dialog), "_Export…", RESPONSE_EXPORT);
    GtkNotebook *tabs = GTK_NOTEBOOK(gtk_notebook_new());
    gtk_box_pack_start(content, GTK_WIDGET(tabs), TRUE, TRUE, 0);
    GtkTextBuffer *buffers[G_N_ELEMENTS(command_keys)];
    int page = 0;
    for (guint i = 0; i < G_N_ELEMENTS(command_keys); ++i) {
        GtkWidget *scroll = command_text_view(&buffers[i], TRUE);
        gtk_notebook_append_page(tabs, scroll, gtk_label_new(command_keys[i]));
        if (g_strcmp0(key, command_keys[i]) == 0)
            page = i;
    }

    g_autoptr(GFile) active = active_command_file(config_dir);
    g_autoptr(GError) error = NULL;
    g_autoptr(GKeyFile) config = read_command_set(active, &error);
    fill_command_buffers(buffers, config);
    if (!config && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
        command_error(parent, "Could not load active commands", error->message);
    g_clear_error(&error);
    gtk_widget_show_all(dialog);
    gtk_notebook_set_current_page(tabs, page);
    g_signal_connect_after(tabs, "switch-page", G_CALLBACK(focus_command_page), NULL);

    for (;;) {
        int active_page = gtk_notebook_get_current_page(tabs);
        focus_command_page(tabs, gtk_notebook_get_nth_page(tabs, active_page), active_page, NULL);
        int response = gtk_dialog_run(GTK_DIALOG(dialog));
        if (response == RESPONSE_IMPORT) {
            g_autoptr(GFile) file = choose_command_set(GTK_WINDOW(dialog), FALSE);
            if (!file)
                continue;
            g_autoptr(GKeyFile) imported = read_command_set(file, &error);
            if (imported)
                fill_command_buffers(buffers, imported);
            else
                command_error(GTK_WINDOW(dialog), "Could not import commands", error->message);
            g_clear_error(&error);
            continue;
        }
        if (response != RESPONSE_EXPORT && response != GTK_RESPONSE_APPLY)
            break;

        g_autoptr(GKeyFile) draft = g_key_file_new();
        gboolean valid = TRUE;
        for (guint i = 0; i < G_N_ELEMENTS(command_keys); ++i) {
            GtkTextIter start, end;
            gtk_text_buffer_get_bounds(buffers[i], &start, &end);
            g_autofree char *text = gtk_text_buffer_get_text(buffers[i], &start, &end, TRUE);
            if (strlen(text) > COMMAND_LIMIT) {
                command_error(GTK_WINDOW(dialog), "Command too long", "Each key supports up to 32 KiB of command text.");
                gtk_notebook_set_current_page(tabs, i);
                valid = FALSE;
                break;
            }
            g_key_file_set_string(draft, SHELL_GROUP, command_keys[i], text);
        }
        if (!valid)
            continue;
        g_autoptr(GFile) target = response == RESPONSE_EXPORT ?
            choose_command_set(GTK_WINDOW(dialog), TRUE) : g_object_ref(active);
        if (!target)
            continue;
        if (!write_command_set(draft, target, &error)) {
            command_error(GTK_WINDOW(dialog), "Could not save commands", error->message);
            g_clear_error(&error);
        } else if (response == GTK_RESPONSE_APPLY) {
            break;
        }
    }
    gtk_widget_destroy(dialog);
}

typedef struct {
    grefcount refs;
    CommandProcess *process;
    GCancellable *reader;
    GtkWidget *input_row;
    GtkEntry *input;
    char *pending_input;
    gsize displayed;
    gboolean finished;
    gboolean output_done;
    gboolean process_done;
    gboolean waited;
    char *read_error;
    char *wait_error;
    GByteArray *output;
    GWeakRef dialog;
    GtkTextBuffer *buffer;
    GtkLabel *status;
    gboolean truncated;
    gboolean stopping;
#ifdef G_OS_WIN32
    char *script;
    char *directory;
#endif
} CommandRun;

/* Release subprocess resources once its wait has completed. */
static void command_run_free(CommandRun *run)
{
    if (!g_ref_count_dec(&run->refs))
        return;
    g_free(run->pending_input);
    g_weak_ref_clear(&run->dialog);
    command_process_free(run->process);
    g_free(run->read_error);
    g_free(run->wait_error);
    g_clear_object(&run->reader);
    g_clear_object(&run->buffer);
    g_byte_array_unref(run->output);
#ifdef G_OS_WIN32
    if (run->script)
        g_unlink(run->script);
    if (run->directory)
        g_rmdir(run->directory);
    g_free(run->script);
    g_free(run->directory);
#endif
    g_free(run);
}

/* Stop the managed process tree and interrupt outstanding I/O. */
static void request_stop(CommandRun *run)
{
    if (!run->stopping && !run->finished) {
        run->stopping = TRUE;
        command_process_stop(run->process);
        g_cancellable_cancel(run->reader);
    }
}

static void stop_command(GtkWidget *dialog, gpointer data)
{
    (void)dialog;
    CommandRun *run = data;
    g_weak_ref_set(&run->dialog, NULL);
    request_stop(run);
}

/* Display completed UTF-8 sequences, retaining an incomplete tail until the next read. */
static void display_command_output(CommandRun *run, gboolean complete)
{
    gsize end = run->output->len;
    if (!complete && end > run->displayed) {
        gsize tail = end - 1;
        while (tail > run->displayed && (run->output->data[tail] & 0xc0) == 0x80)
            --tail;
        if (g_utf8_get_char_validated((const char *)run->output->data + tail, end - tail) == (gunichar)-2)
            end = tail;
    }
    if (end == run->displayed)
        return;
    g_autofree char *text = g_utf8_make_valid((const char *)run->output->data + run->displayed,
                                              end - run->displayed);
    GtkTextIter iter;
    gtk_text_buffer_get_end_iter(run->buffer, &iter);
    gtk_text_buffer_insert(run->buffer, &iter, text, -1);
    run->displayed = end;
}

/* Complete one asynchronous write and release its hold on the running command. */
static void command_input_written(GObject *stream, GAsyncResult *result, gpointer data)
{
    CommandRun *run = data;
    g_autoptr(GError) error = NULL;
    gboolean written = g_output_stream_write_all_finish(G_OUTPUT_STREAM(stream), result, NULL, &error);
    g_clear_pointer(&run->pending_input, g_free);
    g_autoptr(GtkWidget) dialog = g_weak_ref_get(&run->dialog);
    if (dialog && !run->finished && !run->stopping) {
        gtk_widget_set_sensitive(run->input_row, written);
        if (written)
            gtk_widget_grab_focus(GTK_WIDGET(run->input));
        else
            gtk_label_set_text(run->status, error->message);
    }
    command_run_free(run);
}

/* Send the entered line without blocking the GTK thread on a full pipe. */
static void send_command_input(GtkWidget *widget, gpointer data)
{
    (void)widget;
    CommandRun *run = data;
    if (run->finished || run->stopping || !gtk_widget_get_sensitive(run->input_row))
        return;
#ifdef G_OS_WIN32
    const char *newline = "\r\n";
#else
    const char *newline = "\n";
#endif
    run->pending_input = g_strconcat(gtk_entry_get_text(run->input), newline, NULL);
    gtk_entry_set_text(run->input, "");
    gtk_widget_set_sensitive(run->input_row, FALSE);
    g_ref_count_inc(&run->refs);
    g_output_stream_write_all_async(g_subprocess_get_stdin_pipe(command_process_subprocess(run->process)),
        run->pending_input, strlen(run->pending_input), G_PRIORITY_DEFAULT, run->reader,
        command_input_written, run);
}

/* Signal end of input for commands that read until EOF. */
static void close_command_input(GtkButton *button, gpointer data)
{
    (void)button;
    CommandRun *run = data;
    if (run->finished || run->stopping || !gtk_widget_get_sensitive(run->input_row))
        return;
    gtk_widget_set_sensitive(run->input_row, FALSE);
    g_output_stream_close_async(g_subprocess_get_stdin_pipe(command_process_subprocess(run->process)), G_PRIORITY_DEFAULT,
                                run->reader, NULL, NULL);
}

/* Wait and output draining run independently. Finalize only after both
 * complete, keeping the process containment alive while descendants hold
 * the output pipe. The input callback owns its own separate reference. */
static void finish_command_if_ready(CommandRun *run)
{
    if (run->finished || !run->process_done || !run->output_done)
        return;
    run->finished = TRUE;
    g_autoptr(GError) error = NULL;
    if (!run->stopping && run->waited)
        command_process_finish(run->process, &error);
    else
        command_process_stop(run->process);
    g_cancellable_cancel(run->reader);

    GSubprocess *process = command_process_subprocess(run->process);
    g_autoptr(GtkWidget) dialog = g_weak_ref_get(&run->dialog);
    if (!dialog)
        return;
    g_signal_handlers_disconnect_by_data(dialog, run);
    g_autofree char *status = error ? g_strdup(error->message) :
        run->read_error ? g_strdup(run->read_error) :
        run->wait_error ? g_strdup(run->wait_error) :
        run->stopping ? g_strdup("Command stopped.") :
        g_subprocess_get_if_exited(process) ?
            g_strdup_printf("Exit status: %d", g_subprocess_get_exit_status(process)) :
            g_strdup("The shell was terminated.");
    gtk_label_set_text(run->status, status);
    gtk_widget_set_sensitive(run->input_row, FALSE);
    g_autoptr(GList) inputs = gtk_container_get_children(GTK_CONTAINER(run->input_row));
    for (GList *item = inputs; item; item = item->next)
        g_signal_handlers_disconnect_by_data(item->data, run);
    display_command_output(run, TRUE);
    if (run->truncated) {
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(run->buffer, &end);
        gtk_text_buffer_insert(run->buffer, &end, "\n[Output truncated at 256 KiB]\n", -1);
    }
    GtkWidget *button = gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_CLOSE);
    gtk_button_set_label(GTK_BUTTON(button), "_Close");
}

static void command_exited(GObject *process, GAsyncResult *result, gpointer data)
{
    CommandRun *run = data;
    g_autoptr(GError) error = NULL;
    run->waited = g_subprocess_wait_finish(G_SUBPROCESS(process), result, &error);
    run->process_done = TRUE;
    if (!run->waited) {
        run->wait_error = g_strdup(error->message);
        request_stop(run);
    }
    finish_command_if_ready(run);
    command_run_free(run);
}

/* Drain the merged output pipe, retaining at most 256 KiB. Treat a real
 * read failure as a stop rather than waiting on a process with a broken pipe. */
static void command_output_ready(GObject *stream, GAsyncResult *result, gpointer data)
{
    CommandRun *run = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(GBytes) chunk = g_input_stream_read_bytes_finish(G_INPUT_STREAM(stream), result, &error);
    gsize size = 0;
    const guint8 *bytes = chunk ? g_bytes_get_data(chunk, &size) : NULL;
    if (!size || run->stopping) {
        run->output_done = TRUE;
        if (error && !run->stopping) {
            run->read_error = g_strdup(error->message);
            request_stop(run);
        } else if (!run->stopping) {
            command_process_output_done(run->process);
        }
        finish_command_if_ready(run);
        command_run_free(run);
        return;
    }
    gsize take = MIN(size, OUTPUT_LIMIT - run->output->len);
    if (take)
        g_byte_array_append(run->output, bytes, take);
    run->truncated |= take < size;
    if (take)
        display_command_output(run, FALSE);
    g_input_stream_read_bytes_async(G_INPUT_STREAM(stream), 8192, G_PRIORITY_DEFAULT,
                                    run->reader, command_output_ready, run);
}

#ifndef G_OS_WIN32
/* Translate placeholders to Bash variables without injecting path text into the script. */
static char *bash_command_text(const char *command)
{
    GString *script = g_string_new(NULL);
    for (const char *p = command; *p; ++p) {
        const char *replacement = NULL;
        if (g_str_has_prefix(p, "%f%"))
            replacement = "${TARBOEDIT_FILENAME}";
        else if (g_str_has_prefix(p, "%p%"))
            replacement = "${TARBOEDIT_DIR}";
        else if (g_str_has_prefix(p, "%s%"))
            replacement = "${TARBOEDIT_FILE}";
        if (replacement) {
            g_string_append(script, replacement);
            p += 2;
        } else {
            g_string_append_c(script, *p);
        }
    }
    return g_string_free(script, FALSE);
}
#endif

#ifdef G_OS_WIN32
/* Reject paths cmd.exe could interpret again when expanding a variable. */
static gboolean command_path_is_safe(const char *path)
{
    return strpbrk(path, "&|<>^()%!\"\r\n") == NULL;
}
#endif

/* Spawn the platform shell without interpolating document paths into user commands. */
static CommandProcess *spawn_command(CommandRun *run, GFile *file, const char *command, GError **error)
{
    g_autoptr(GFile) directory = file ? g_file_get_parent(file) : NULL;
    g_autofree char *cwd = directory ? g_file_get_path(directory) : NULL;
    g_autofree char *path = file ? g_file_get_path(file) : NULL;
    if (!path || !cwd) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Open or save a local file before running this command.");
        return NULL;
    }
#ifdef G_OS_WIN32
    /* cmd.exe cannot use a UNC path as its working directory. */
    if (g_str_has_prefix(cwd, "\\\\") || g_str_has_prefix(cwd, "//")) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Command Prompt requires a local or mapped-drive folder.");
        return NULL;
    }
    if (!command_path_is_safe(path) || !command_path_is_safe(cwd)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                            "This file or folder contains characters Command Prompt may interpret as "
                            "shell syntax. Move or rename it before running a shell command.");
        return NULL;
    }
#endif
    if (!g_file_test(cwd, G_FILE_TEST_IS_DIR)) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_DIRECTORY,
                    "The active file's folder is unavailable: %s", cwd);
        return NULL;
    }
    g_autofree char *filename = g_path_get_basename(path);
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
        G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE);
    g_subprocess_launcher_set_cwd(launcher, cwd);
    g_subprocess_launcher_setenv(launcher, "TARBOEDIT_FILENAME", filename, TRUE);
    g_subprocess_launcher_setenv(launcher, "TARBOEDIT_FILE", path, TRUE);
    g_subprocess_launcher_setenv(launcher, "TARBOEDIT_DIR", cwd, TRUE);
#ifdef G_OS_WIN32
    g_subprocess_launcher_setenv(launcher, "f", filename, TRUE);
    g_subprocess_launcher_setenv(launcher, "p", cwd, TRUE);
    g_subprocess_launcher_setenv(launcher, "s", path, TRUE);
    /* cmd executes a batch file so variables and control flow span the whole assignment. */
    run->directory = g_dir_make_tmp("tarboedit-cmd-XXXXXX", error);
    if (!run->directory)
        return NULL;
    run->script = g_build_filename(run->directory, "commands.cmd", NULL);
    g_autoptr(GString) script = g_string_new("@chcp 65001 >nul\r\n@echo off\r\n");
    for (const char *p = command; *p; ++p) {
        if (*p == '\n' && (p == command || p[-1] != '\r'))
            g_string_append_c(script, '\r');
        g_string_append_c(script, *p);
    }
    g_string_append(script, "\r\n");
    if (!g_file_set_contents(run->script, script->str, script->len, error))
        return NULL;
    g_autofree char *quoted = g_strdup_printf("\"%s\"", run->script);
    g_subprocess_launcher_setenv(launcher, "TARBOEDIT_COMMAND_SCRIPT", quoted, TRUE);
    return command_process_spawn(launcher, NULL, error);
#else
    (void)run;
    g_autofree char *script = bash_command_text(command);
    return command_process_spawn(launcher, script, error);
#endif
}

/* Open the saved assignment and launch it explicitly for the selected key. */
void shell_commands_run(GtkWindow *parent, const char *config_dir, GFile *file, const char *key)
{
    g_autoptr(GFile) active = active_command_file(config_dir);
    g_autoptr(GError) error = NULL;
    g_autoptr(GKeyFile) config = read_command_set(active, &error);
    if (!config && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
        command_error(parent, "Could not read saved commands", error->message);
        return;
    }
    g_clear_error(&error);
    g_autofree char *command = config ? g_key_file_get_string(config, SHELL_GROUP, key, NULL) : NULL;
    if (!command || command[strspn(command, " \t\r\n")] == '\0') {
        shell_commands_configure(parent, config_dir, key);
        return;
    }

    CommandRun *run = g_new0(CommandRun, 1);
    g_ref_count_init(&run->refs);
    run->reader = g_cancellable_new();
    run->output = g_byte_array_new();
    g_weak_ref_init(&run->dialog, NULL);
    run->process = spawn_command(run, file, command, &error);
    if (!run->process) {
        command_launch_error(parent, error->message);
        command_run_free(run);
        return;
    }

    g_autofree char *title = g_strdup_printf("%s Shell Command", key);
    GtkWidget *dialog = gtk_dialog_new_with_buttons(title, parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_USE_HEADER_BAR,
        "_Stop", GTK_RESPONSE_CLOSE, NULL);
    style_dialog(dialog);

    gtk_window_set_default_size(GTK_WINDOW(dialog), 700, 420);
    GtkBox *box = GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog)));
    run->status = GTK_LABEL(gtk_label_new("Running…"));
    gtk_box_pack_start(box, GTK_WIDGET(run->status), FALSE, FALSE, 8);
    gtk_box_pack_start(box, command_text_view(&run->buffer, FALSE), TRUE, TRUE, 0);
    g_object_ref(run->buffer);
    run->input_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(run->input_row), 8);
    run->input = GTK_ENTRY(gtk_entry_new());
    gtk_entry_set_placeholder_text(run->input, "Command input");
    atk_object_set_name(gtk_widget_get_accessible(GTK_WIDGET(run->input)), "Command input");
    GtkWidget *send = gtk_button_new_with_mnemonic("_Send");
    GtkWidget *eof = gtk_button_new_with_mnemonic("Send _EOF");
    gtk_box_pack_start(GTK_BOX(run->input_row), GTK_WIDGET(run->input), TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(run->input_row), send, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(run->input_row), eof, FALSE, FALSE, 0);
    gtk_box_pack_start(box, run->input_row, FALSE, FALSE, 0);
    g_signal_connect(run->input, "activate", G_CALLBACK(send_command_input), run);
    g_signal_connect(send, "clicked", G_CALLBACK(send_command_input), run);
    g_signal_connect(eof, "clicked", G_CALLBACK(close_command_input), run);
    g_weak_ref_set(&run->dialog, dialog);
    g_signal_connect_swapped(dialog, "response", G_CALLBACK(gtk_widget_destroy), dialog);
    g_signal_connect(dialog, "destroy", G_CALLBACK(stop_command), run);
    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(GTK_WIDGET(run->input));
    /* Each asynchronous chain owns a reference until its last callback. */
    g_ref_count_inc(&run->refs);
    g_subprocess_wait_async(command_process_subprocess(run->process), NULL, command_exited, run);
    g_ref_count_inc(&run->refs);
    g_input_stream_read_bytes_async(g_subprocess_get_stdout_pipe(command_process_subprocess(run->process)), 8192,
        G_PRIORITY_DEFAULT, run->reader, command_output_ready, run);
    command_run_free(run);
}
