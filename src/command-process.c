/*
 * The editor controls a separate instance of this executable before GTK
 * initialization. Linux keeps the shell's PID reserved until the UI has
 * drained the output (or requests cancellation). Windows creates the shell
 * directly inside a job object before it can execute any command.
 */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#endif
#include "command-process.h"
#include <glib/gstdio.h>
#include <errno.h>
#include <string.h>
#ifdef G_OS_WIN32
#include <windows.h>
#ifndef PROC_THREAD_ATTRIBUTE_JOB_LIST
#define PROC_THREAD_ATTRIBUTE_JOB_LIST 0x0002000D
#endif
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#define CONTROL_FD 3
#define OUTPUT_DRAINED 'D'
#endif

struct _CommandProcess {
    GSubprocess *subprocess;
    gboolean settled;
#ifdef G_OS_WIN32
    HANDLE job;
#else
    int control;
#endif
};

#ifdef G_OS_WIN32
static void windows_error(GError **error, const char *message, DWORD code)
{
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s (Windows error %lu).",
                message, (unsigned long)code);
}

/* The job belongs to the editor, not the shell. No process can start outside
 * it while the editor is racing to attach the job. */
static gboolean create_job(CommandProcess *process, GSubprocessLauncher *launcher, GError **error)
{
    g_autofree char *uuid = g_uuid_string_random();
    g_autofree char *name = g_strconcat("Local\\TarboEdit-command-", uuid, NULL);
    g_autofree gunichar2 *wide = g_utf8_to_utf16(name, -1, NULL, NULL, error);
    if (!wide)
        return FALSE;
    SetLastError(ERROR_SUCCESS);
    process->job = CreateJobObjectW(NULL, (LPCWSTR)wide);
    DWORD code = GetLastError();
    if (!process->job || code == ERROR_ALREADY_EXISTS) {
        if (process->job) {
            CloseHandle(process->job);
            process->job = NULL;
        }
        windows_error(error, "Could not create a private command job", code);
        return FALSE;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(process->job, JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
        windows_error(error, "Could not configure the command job", GetLastError());
        return FALSE;
    }
    g_subprocess_launcher_setenv(launcher, "TARBOEDIT_INTERNAL_JOB", name, TRUE);
    return TRUE;
}

static char *own_executable(GError **error)
{
    g_autofree gunichar2 *path = g_new(gunichar2, 32768);
    DWORD length = GetModuleFileNameW(NULL, (LPWSTR)path, 32768);
    if (!length || length >= 32768) {
        windows_error(error, "Could not locate the command host", GetLastError());
        return NULL;
    }
    return g_utf16_to_utf8(path, length, NULL, NULL, error);
}
#else
static char *own_executable(GError **error)
{
    /* Exec the running image, not the pathname reported by readlink: a
     * build command may already have replaced the installed executable. */
    (void)error;
    return g_strdup("/proc/self/exe");
}

static void close_control(CommandProcess *process)
{
    if (process->control >= 0) {
        close(process->control);
        process->control = -1;
    }
}
#endif

CommandProcess *command_process_spawn(GSubprocessLauncher *launcher, const char *script, GError **error)
{
    g_autofree char *self = own_executable(error);
    if (!self)
        return NULL;
    g_autoptr(CommandProcess) process = g_new0(CommandProcess, 1);
#ifdef G_OS_WIN32
    (void)script;
    if (!create_job(process, launcher, error))
        return NULL;
    process->subprocess = g_subprocess_launcher_spawn(launcher, error, self, COMMAND_HOST_OPTION, NULL);
#else
    process->control = -1;
    g_autofree char *bash = g_find_program_in_path("bash");
    if (!bash) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "Bash could not be located.");
        return NULL;
    }
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                    "Could not create the command control channel: %s", g_strerror(errno));
        return NULL;
    }
    process->control = sockets[0];
    /* The launcher owns the other endpoint and passes only that one to the host. */
    g_subprocess_launcher_take_fd(launcher, sockets[1], CONTROL_FD);
    process->subprocess = g_subprocess_launcher_spawn(launcher, error, self, COMMAND_HOST_OPTION,
                                                       bash, script, NULL);
#endif
    if (!process->subprocess)
        return NULL;
    return g_steal_pointer(&process);
}

GSubprocess *command_process_subprocess(CommandProcess *process)
{
    return process->subprocess;
}

void command_process_output_done(CommandProcess *process)
{
#ifndef G_OS_WIN32
    if (!process->settled && process->control >= 0) {
        const char drained = OUTPUT_DRAINED;
        ssize_t sent;
        do {
            sent = send(process->control, &drained, 1, MSG_NOSIGNAL);
        } while (sent < 0 && errno == EINTR);
        if (sent != 1)
            close_control(process);
    }
#else
    (void)process;
#endif
}

/* Closing the Linux control channel requests cancellation even if the shell
 * has exited. The supervisor can still safely target its unreaped group. */
void command_process_stop(CommandProcess *process)
{
    if (process->settled)
        return;
    process->settled = TRUE;
#ifdef G_OS_WIN32
    if (process->job) {
        TerminateJobObject(process->job, 1);
        CloseHandle(process->job);
        process->job = NULL;
    }
    if (process->subprocess)
        g_subprocess_force_exit(process->subprocess);
#else
    close_control(process);
#endif
}

gboolean command_process_finish(CommandProcess *process, GError **error)
{
    if (process->settled)
        return TRUE;
#ifdef G_OS_WIN32
    /* Normal completion deliberately permits separately redirected programs
     * to keep running, as documented for launching another TarboEdit. */
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    if (process->job &&
        !SetInformationJobObject(process->job, JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
        windows_error(error, "Could not release the completed command job", GetLastError());
        command_process_stop(process);
        return FALSE;
    }
    if (process->job) {
        CloseHandle(process->job);
        process->job = NULL;
    }
#else
    (void)error;
    close_control(process);
#endif
    process->settled = TRUE;
    return TRUE;
}

void command_process_free(CommandProcess *process)
{
    if (!process)
        return;
    command_process_stop(process);
    g_clear_object(&process->subprocess);
    g_free(process);
}

#ifdef G_OS_WIN32
/* Start cmd.exe atomically inside the editor-owned job. Inheriting only the
 * three standard handles prevents leaking unrelated handles to commands. */
int command_process_host_main(int argc, char **argv)
{
    (void)argv;
    if (argc != 2)
        return 125;
    const char *name = g_getenv("TARBOEDIT_INTERNAL_JOB");
    g_autofree gunichar2 *wide = name ? g_utf8_to_utf16(name, -1, NULL, NULL, NULL) : NULL;
    HANDLE job = wide ? OpenJobObjectW(JOB_OBJECT_ALL_ACCESS, FALSE, (LPCWSTR)wide) : NULL;
    if (!job) {
        g_printerr("Could not open the command job (Windows error %lu).\n", (unsigned long)GetLastError());
        return 125;
    }
    g_unsetenv("TARBOEDIT_INTERNAL_JOB");
    HANDLE handles[3] = {NULL, NULL, NULL};
    const DWORD standard[] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    STARTUPINFOEXW startup = {0};
    SIZE_T attributes_size = 0;
    LPPROC_THREAD_ATTRIBUTE_LIST attributes = NULL;
    gboolean initialized = FALSE;
    PROCESS_INFORMATION child = {0};
    DWORD failure = ERROR_SUCCESS;
    DWORD status = 125;

    for (guint i = 0; i < G_N_ELEMENTS(handles); ++i) {
        if (!DuplicateHandle(GetCurrentProcess(), GetStdHandle(standard[i]), GetCurrentProcess(),
                             &handles[i], 0, TRUE, DUPLICATE_SAME_ACCESS)) {
            failure = GetLastError();
            goto cleanup;
        }
    }
    InitializeProcThreadAttributeList(NULL, 2, 0, &attributes_size);
    if (!attributes_size) {
        failure = GetLastError();
        goto cleanup;
    }
    attributes = g_malloc0(attributes_size);
    if (!InitializeProcThreadAttributeList(attributes, 2, 0, &attributes_size)) {
        failure = GetLastError();
        goto cleanup;
    }
    initialized = TRUE;
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                   &job, sizeof job, NULL, NULL) ||
        !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   handles, sizeof handles, NULL, NULL)) {
        failure = GetLastError();
        goto cleanup;
    }
    WCHAR application[MAX_PATH + 16];
    UINT length = GetSystemDirectoryW(application, MAX_PATH);
    if (!length || length >= MAX_PATH) {
        failure = ERROR_PATH_NOT_FOUND;
        goto cleanup;
    }
    /* Never search the document directory (or PATH) for our own chcp.
     * Supply the system path to the batch file, overriding inherited values. */
    lstrcatW(application, L"\\chcp.com");
    if (!SetEnvironmentVariableW(L"TARBOEDIT_SYSTEM_CHCP", application)) {
        failure = GetLastError();
        goto cleanup;
    }
    application[length] = L'\0';
    lstrcatW(application, L"\\cmd.exe");
    WCHAR line[] = L"cmd.exe /D /Q /V:OFF /C %TARBOEDIT_COMMAND_SCRIPT%";
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = handles[0];
    startup.StartupInfo.hStdOutput = handles[1];
    startup.StartupInfo.hStdError = handles[2];
    startup.lpAttributeList = attributes;
    if (!CreateProcessW(application, line, NULL, NULL, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                        NULL, NULL, &startup.StartupInfo, &child)) {
        failure = GetLastError();
        goto cleanup;
    }

cleanup:
    if (initialized)
        DeleteProcThreadAttributeList(attributes);
    g_free(attributes);
    for (guint i = 0; i < G_N_ELEMENTS(handles); ++i) {
        if (handles[i])
            CloseHandle(handles[i]);
    }
    /* The editor keeps the only remaining job handle. If it has already
     * stopped, closing this final handle terminates an atomically assigned shell. */
    CloseHandle(job);
    if (failure) {
        g_printerr("Could not launch a contained Command Prompt (Windows error %lu).\n", (unsigned long)failure);
        return 125;
    }
    CloseHandle(child.hThread);
    if (WaitForSingleObject(child.hProcess, INFINITE) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(child.hProcess, &status))
        status = 125;
    CloseHandle(child.hProcess);
    return (int)status;
}
#else
/* Keep the shell as our unreaped child until the UI has observed EOF.
 * This prevents a recycled PID/group from being killed by a late Stop. */
int command_process_host_main(int argc, char **argv)
{
    if (argc != 4 || fcntl(CONTROL_FD, F_GETFD) < 0)
        return 125;
    /* Keep the control host separate from the editor's terminal process group
     * so an editor-side group signal does not also disable cancellation. */
    if (setpgid(0, 0) != 0)
        return 125;
    /* Ensure the host, rather than the kernel, reaps its shell child. */
    struct sigaction action = {0};
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGCHLD, &action, NULL) != 0)
        return 125;
    /* The editor may already have cancelled while the host was starting. */
    struct pollfd initial = {CONTROL_FD, POLLIN, 0};
    int ready;
    do {
        ready = poll(&initial, 1, 0);
    } while (ready < 0 && errno == EINTR);
    if (ready != 0)
        return 125;
    pid_t child = fork();
    if (child < 0) {
        g_printerr("Could not start Bash: %s\n", g_strerror(errno));
        return 125;
    }
    if (child == 0) {
        close(CONTROL_FD);
        if (setpgid(0, 0) != 0)
            _exit(125);
        char *const args[] = {argv[2], "-c", argv[3], NULL};
        execv(argv[2], args);
        const char message[] = "Could not execute Bash.\n";
        size_t offset = 0;
        while (offset < sizeof message - 1) {
            ssize_t count = write(STDERR_FILENO, message + offset, sizeof message - 1 - offset);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                break;
            offset += (size_t)count;
        }
        _exit(125);
    }

    /* Establish the group even if Stop arrives before the child is scheduled.
     * If the child already exec'd, its own successful setpgid established it. */
    (void)setpgid(child, child);
    close(STDIN_FILENO);
    close(STDOUT_FILENO);
    close(STDERR_FILENO);
    gboolean drained = FALSE, stop = FALSE;
    for (;;) {
        siginfo_t info = {0};
        if (waitid(P_PID, (id_t)child, &info, WEXITED | WNOHANG | WNOWAIT) != 0) {
            if (errno == EINTR)
                continue;
            /* If the child has already been reaped unexpectedly, its PID
             * is no longer reserved. Never target that numeric group. */
            if (errno == ECHILD) {
                close(CONTROL_FD);
                return 125;
            }
            stop = TRUE;
            break;
        }
        if (info.si_pid == child && drained) {
            /* A Stop queued just after the drain notification still wins. */
            struct pollfd pending = {CONTROL_FD, POLLIN, 0};
            if (poll(&pending, 1, 0) == 0)
                break;
        }
        struct pollfd control = {CONTROL_FD, POLLIN, 0};
        ready = poll(&control, 1, 50);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0) {
            stop = TRUE;
            break;
        }
        if (ready > 0) {
            char message;
            ssize_t count = read(CONTROL_FD, &message, 1);
            if (count < 0 && errno == EINTR)
                continue;
            if (count != 1 || message != OUTPUT_DRAINED) {
                stop = TRUE;
                break;
            }
            drained = TRUE;
            /* Cancellation takes priority over a previously queued EOF. */
            if (control.revents & (POLLHUP | POLLERR | POLLNVAL)) {
                stop = TRUE;
                break;
            }
        }
    }
    if (stop) {
        /* A child may have closed its output, but its unreaped PID still
         * reserves the group identifier until our final wait below. */
        (void)kill(-child, SIGKILL);
        (void)kill(child, SIGKILL);
    }
    close(CONTROL_FD);
    int status;
    pid_t result;
    do {
        result = waitpid(child, &status, 0);
    } while (result < 0 && errno == EINTR);
    if (result != child)
        return 125;
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 125;
}
#endif
