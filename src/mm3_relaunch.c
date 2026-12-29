/* Back to the launcher: this port's stand-in for the Xbox dashboard, which the
 * game restarts into to make an Xbox Live account or set up the network.
 *
 * The launcher sets this process's environment from the saved settings, so the
 * new one gets the environment this process began with, or it would take those
 * settings for a script's and skip its window. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mm3_relaunch.h"

#define NETWORK_TAB "MM3_LAUNCHER_TAB=3"

static int s_scripted = 1;      /* started without the launcher: never open one */

#if defined(_WIN32)
#include <windows.h>
static WCHAR *s_env;

void mm3_relaunch_remember(int scripted)
{
    s_scripted = scripted;
    s_env = GetEnvironmentStringsW();
}

static int start_launcher(void)
{
    static const WCHAR tab[] = L"" NETWORK_TAB;
    WCHAR exe[MAX_PATH], *env;
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    size_t size = 0, extra = sizeof tab / sizeof *tab;
    if (!s_env || !n || n >= MAX_PATH) return 0;
    while (s_env[size]) size += wcslen(s_env + size) + 1;
    env = malloc((extra + size + 1) * sizeof *env);
    if (!env) return 0;
    memcpy(env, tab, extra * sizeof *env);
    memcpy(env + extra, s_env, (size + 1) * sizeof *env);
    BOOL ok = CreateProcessW(exe, NULL, NULL, NULL, FALSE, CREATE_UNICODE_ENVIRONMENT, env, NULL, &si, &pi);
    free(env);
    if (!ok) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}
#else
#include <unistd.h>
extern char **environ;
static char **s_env;

void mm3_relaunch_remember(int scripted)
{
    int n = 0;
    s_scripted = scripted;
    while (environ[n]) n++;
    s_env = calloc((size_t)n + 2, sizeof *s_env);
    if (!s_env) return;
    s_env[0] = NETWORK_TAB;
    for (int i = 0; i < n; i++) s_env[i + 1] = strdup(environ[i]);
}

static int start_launcher(void)
{
    char exe[4096], *argv[2] = {exe, NULL};
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (!s_env || n <= 0) return 0;
    exe[n] = 0;
    pid_t child = fork();
    if (child == 0) {
        for (int fd = 3; fd < 256; fd++) close(fd);
        execve(exe, argv, s_env);
        _exit(127);
    }
    return child > 0;
}
#endif

int mm3_relaunch(void)
{
    fprintf(stderr, "[MM3_LAUNCHER] %s\n", s_scripted ? "asked for, not opened: the launcher did not start this game"
                                                      : "leaving the game for the launcher");
    fflush(stderr);
    return !s_scripted && start_launcher();
}
