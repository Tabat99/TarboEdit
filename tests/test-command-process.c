/* Exercise the production command host, without initializing GTK. */
#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif
#include "command-process.h"
#include <glib/gstdio.h>
#include <string.h>
#include <stdio.h>
#ifdef G_OS_WIN32
#include <windows.h>
#else
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#endif

#ifndef G_OS_WIN32
static CommandProcess *start(const char *script)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
        G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE);
    CommandProcess *process = command_process_spawn(launcher, script, &error);
    g_assert_no_error(error);
    g_assert_nonnull(process);
    return process;
}

static char *read_line(CommandProcess *process)
{
    GInputStream *stream = g_subprocess_get_stdout_pipe(command_process_subprocess(process));
    g_autoptr(GError) error = NULL;
    GString *line = g_string_new(NULL);
    char byte;
    gssize count;
    while ((count = g_input_stream_read(stream, &byte, 1, NULL, &error)) == 1 && byte != '\n')
        g_string_append_c(line, byte);
    g_assert_no_error(error);
    g_assert_cmpint(count, ==, 1);
    return g_string_free(line, FALSE);
}

static void drain(CommandProcess *process)
{
    GInputStream *stream = g_subprocess_get_stdout_pipe(command_process_subprocess(process));
    g_autoptr(GError) error = NULL;
    char buffer[128];
    gssize count;
    while ((count = g_input_stream_read(stream, buffer, sizeof buffer, NULL, &error)) > 0) {}
    g_assert_no_error(error);
    g_assert_cmpint(count, ==, 0);
    command_process_output_done(process);
}

static void wait_for_process(CommandProcess *process)
{
    g_autoptr(GError) error = NULL;
    g_assert_true(g_subprocess_wait(command_process_subprocess(process), NULL, &error));
    g_assert_no_error(error);
}

/* Treat a zombie as terminated even if the system's init hasn't reaped it. */
static gboolean child_running(pid_t child)
{
    g_autofree char *path = g_strdup_printf("/proc/%ld/stat", (long)child);
    g_autofree char *stat = NULL;
    if (!g_file_get_contents(path, &stat, NULL, NULL))
        return FALSE;
    char *end = strrchr(stat, ')');
    return end && end[1] == ' ' && end[2] != 'Z' && end[2] != 'X';
}

static void assert_child_stopped(pid_t child)
{
    for (int i = 0; i < 100 && child_running(child); ++i)
        g_usleep(10000);
    g_assert_false(child_running(child));
}

static void normal_completion(void)
{
    g_autoptr(CommandProcess) process = start("read -r value; printf '%s\\n' \"$value\"; exit 7");
    g_autoptr(GError) error = NULL;
    GOutputStream *input = g_subprocess_get_stdin_pipe(command_process_subprocess(process));
    g_assert_true(g_output_stream_write_all(input, "hello\n", 6, NULL, NULL, &error));
    g_assert_no_error(error);
    g_assert_true(g_output_stream_close(input, NULL, &error));
    g_assert_no_error(error);
    g_autofree char *line = read_line(process);
    g_assert_cmpstr(line, ==, "hello");
    drain(process);
    wait_for_process(process);
    g_assert_cmpint(g_subprocess_get_exit_status(command_process_subprocess(process)), ==, 7);
    g_assert_true(command_process_finish(process, &error));
    g_assert_no_error(error);
}

static void immediate_stop(void)
{
    g_autoptr(CommandProcess) process = start("sleep 30");
    command_process_stop(process);
    drain(process);
    wait_for_process(process);
}

static void stop_tree(void)
{
    g_autoptr(CommandProcess) process = start("sleep 30 & child=$!; printf '%s\\n' \"$child\"; wait");
    g_autofree char *line = read_line(process);
    pid_t child = (pid_t)g_ascii_strtoull(line, NULL, 10);
    g_assert_cmpint(child, >, 1);
    g_assert_true(child_running(child));
    command_process_stop(process);
    drain(process);
    wait_for_process(process);
    assert_child_stopped(child);
}

static void stop_after_shell_exit(void)
{
    g_autoptr(CommandProcess) process = start("sleep 30 & printf '%s\\n' \"$!\"; exit 0");
    g_autofree char *line = read_line(process);
    pid_t child = (pid_t)g_ascii_strtoull(line, NULL, 10);
    g_assert_cmpint(child, >, 1);
    g_usleep(200000);
    g_assert_true(child_running(child));
    command_process_stop(process);
    drain(process);
    wait_for_process(process);
    assert_child_stopped(child);
}

static void normal_background(void)
{
    g_autoptr(CommandProcess) process = start("sleep 30 </dev/null >/dev/null 2>&1 & printf '%s\\n' \"$!\"; exit 0");
    g_autofree char *line = read_line(process);
    pid_t child = (pid_t)g_ascii_strtoull(line, NULL, 10);
    g_assert_cmpint(child, >, 1);
    drain(process);
    wait_for_process(process);
    g_autoptr(GError) error = NULL;
    g_assert_true(command_process_finish(process, &error));
    g_assert_no_error(error);
    gboolean running = child_running(child);
    /* Clean up this test's own background process before asserting. */
    if (running)
        (void)kill(child, SIGKILL);
    g_assert_true(running);
    assert_child_stopped(child);
}

static void early_output_eof(void)
{
    g_autoptr(CommandProcess) process = start("sleep 30 </dev/null >/dev/null 2>&1 & child=$!; printf '%s\\n' \"$child\"; exec >/dev/null 2>&1; wait");
    g_autofree char *line = read_line(process);
    pid_t child = (pid_t)g_ascii_strtoull(line, NULL, 10);
    g_assert_cmpint(child, >, 1);
    drain(process);
    g_assert_true(child_running(child));
    command_process_stop(process);
    wait_for_process(process);
    assert_child_stopped(child);
}
#else
/* On Windows the host should launch the batch file with pipe I/O and return
 * the shell's exit status. Job assignment must succeed before it runs. */
static void windows_normal(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-command-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *script = g_build_filename(dir, "test.cmd", NULL);
    g_autofree char *shadow = g_build_filename(dir, "chcp.cmd", NULL);
    g_autofree char *marker = g_build_filename(dir, "chcp-ran.txt", NULL);
    g_assert_true(g_file_set_contents(shadow, "@echo unexpected >chcp-ran.txt\r\n", -1, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(script, COMMAND_WINDOWS_PREAMBLE "@echo hello\r\n@exit /b 7\r\n", -1, &error));
    g_assert_no_error(error);
    g_autofree char *quoted = g_strdup_printf("\"%s\"", script);
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
        G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE);
    g_subprocess_launcher_set_cwd(launcher, dir);
    g_subprocess_launcher_setenv(launcher, "TARBOEDIT_SYSTEM_CHCP", shadow, TRUE);
    g_subprocess_launcher_setenv(launcher, "TARBOEDIT_COMMAND_SCRIPT", quoted, TRUE);
    g_autoptr(CommandProcess) process = command_process_spawn(launcher, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(process);
    g_autofree char *output = NULL;
    g_assert_true(g_subprocess_communicate_utf8(command_process_subprocess(process), "", NULL, &output, NULL, &error));
    g_assert_no_error(error);
    command_process_output_done(process);
    g_assert_cmpint(g_subprocess_get_exit_status(command_process_subprocess(process)), ==, 7);
    g_assert_nonnull(strstr(output, "hello"));
    g_assert_false(g_file_test(marker, G_FILE_TEST_EXISTS));
    g_assert_cmpint(g_unlink(shadow), ==, 0);
    g_assert_true(command_process_finish(process, &error));
    g_assert_no_error(error);
    g_assert_cmpint(g_unlink(script), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}
/* The batch shell can finish before a background child releases stdout.
 * Stop must still terminate the contained child, not just cmd.exe. */
static void windows_stop_tree(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("tarboedit-command-test-XXXXXX", &error);
    g_assert_no_error(error);
    g_autofree char *script = g_build_filename(dir, "test.cmd", NULL);
    gunichar2 module[32768];
    DWORD length = GetModuleFileNameW(NULL, (LPWSTR)module, G_N_ELEMENTS(module));
    g_assert_cmpuint(length, >, 0);
    g_assert_cmpuint(length, <, G_N_ELEMENTS(module));
    g_autofree char *self = g_utf16_to_utf8(module, length, NULL, NULL, &error);
    g_assert_no_error(error);
    g_autofree char *batch = g_strdup_printf(
        "%sstart \"\" /b \"%s\" --tarboedit-test-child\r\nexit /b 0\r\n", COMMAND_WINDOWS_PREAMBLE, self);
    g_assert_true(g_file_set_contents(script, batch, -1, &error));
    g_assert_no_error(error);
    g_autofree char *quoted = g_strdup_printf("\"%s\"", script);
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(
        G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE);
    g_subprocess_launcher_setenv(launcher, "TARBOEDIT_COMMAND_SCRIPT", quoted, TRUE);
    g_autoptr(CommandProcess) process = command_process_spawn(launcher, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(process);
    GInputStream *stream = g_subprocess_get_stdout_pipe(command_process_subprocess(process));
    g_autoptr(GDataInputStream) input = g_data_input_stream_new(stream);
    g_autofree char *line = g_data_input_stream_read_line(input, NULL, NULL, &error);
    g_assert_no_error(error);
    g_assert_nonnull(line);
    g_assert_true(g_str_has_prefix(line, "child:"));
    DWORD pid = (DWORD)g_ascii_strtoull(line + 6, NULL, 10);
    g_assert_cmpuint(pid, >, 0);
    HANDLE child = OpenProcess(SYNCHRONIZE, FALSE, pid);
    g_assert_nonnull(child);
    command_process_stop(process);
    DWORD stopped = WaitForSingleObject(child, 5000);
    CloseHandle(child);
    g_assert_cmpuint(stopped, ==, WAIT_OBJECT_0);
    g_assert_true(g_subprocess_wait(command_process_subprocess(process), NULL, &error));
    g_assert_no_error(error);
    g_assert_cmpint(g_unlink(script), ==, 0);
    g_assert_cmpint(g_rmdir(dir), ==, 0);
}

#endif

int main(int argc, char **argv)
{
    if (argc > 1 && g_str_equal(argv[1], COMMAND_HOST_OPTION))
        return command_process_host_main(argc, argv);
#ifdef G_OS_WIN32
    if (argc == 2 && g_str_equal(argv[1], "--tarboedit-test-child")) {
        printf("child:%lu\n", (unsigned long)GetCurrentProcessId());
        fflush(stdout);
        Sleep(30000);
        return 0;
    }
#endif
    g_test_init(&argc, &argv, NULL);
#ifndef G_OS_WIN32
    g_test_add_func("/command-process/normal", normal_completion);
    g_test_add_func("/command-process/immediate-stop", immediate_stop);
    g_test_add_func("/command-process/stop-tree", stop_tree);
    g_test_add_func("/command-process/stop-after-shell-exit", stop_after_shell_exit);
    g_test_add_func("/command-process/normal-background", normal_background);
    g_test_add_func("/command-process/early-output-eof", early_output_eof);
#else
    g_test_add_func("/command-process/windows-normal", windows_normal);
    g_test_add_func("/command-process/windows-stop-tree", windows_stop_tree);
#endif
    return g_test_run();
}
