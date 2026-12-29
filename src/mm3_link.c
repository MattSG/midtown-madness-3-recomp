/* Play with friends by code (MM3_LINK=host|join, MM3_LINK_CODE): starts the
 * mm3_link helper (link/), which carries the network tunnel without anyone
 * forwarding a port, and points the runtime's network settings at it. The
 * helper stops when its stdin closes, so it cannot outlive the game. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE     /* popen, readlink under -std=c11 */
#endif
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#include "../tools/xboxrecomp/src/platform/win32_compat.h"
#endif
#include "mm3_link.h"

#if defined(_WIN32)
static int start_helper(const char *mode, const char *code, unsigned port)
{
    char exe[MAX_PATH], cmd[MAX_PATH + 128];
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    STARTUPINFOA si = {sizeof si};
    PROCESS_INFORMATION pi;
    HANDLE in, keep;
    DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
    char *slash = n && n < sizeof exe ? strrchr(exe, '\\') : NULL;
    if (!slash || (size_t)(slash + 1 - exe) + sizeof "mm3_link.exe" > sizeof exe)
        return 0;
    strcpy(slash + 1, "mm3_link.exe");
    snprintf(cmd, sizeof cmd, "\"%s\" %s %s %u --child", exe, mode, code, port);
    if (!CreatePipe(&in, &keep, &inherit, 0))
        return 0;
    SetHandleInformation(keep, HANDLE_FLAG_INHERIT, 0);   /* the write end is ours alone */
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    DuplicateHandle(GetCurrentProcess(), GetStdHandle(STD_ERROR_HANDLE), GetCurrentProcess(),
                    &si.hStdError, 0, TRUE, DUPLICATE_SAME_ACCESS);
    BOOL ok = CreateProcessA(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(in);
    if (si.hStdError)
        CloseHandle(si.hStdError);
    if (!ok) {
        CloseHandle(keep);
        return 0;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;                /* keep stays open until this process ends */
}
#else
static int start_helper(const char *mode, const char *code, unsigned port)
{
    char exe[4096], cmd[4200];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 16);
    if (n <= 0)
        return 0;
    exe[n] = 0;
    char *slash = strrchr(exe, '/');
    if (!slash || strchr(exe, '\''))
        return 0;
    strcpy(slash + 1, "mm3_link");
    if (access(exe, X_OK))
        return 0;
    snprintf(cmd, sizeof cmd, "exec '%s' %s %s %u --child", exe, mode, code, port);
    return popen(cmd, "w") != NULL;
}
#endif

int mm3_link_code(char *out, size_t size, const char *typed)
{
    size_t n = 0;
    for (; typed && *typed; typed++)
        if (isalnum((unsigned char)*typed) && (unsigned char)*typed < 128) {
            if (n + 1 >= size)
                return 0;
            out[n++] = (char)toupper((unsigned char)*typed);
        }
    out[n] = 0;
    return n >= 12;
}

const char *mm3_link_start(void)
{
    const char *mode = getenv("MM3_LINK"), *text = getenv("RECOMP_NET_PORT");
    int host = mode && !strcmp(mode, "host");
    int port = text && *text ? atoi(text) : 3075;
    char code[65], peer[32];
    if (!mode || (!host && strcmp(mode, "join")))
        return NULL;
    if (!mm3_link_code(code, sizeof code, getenv("MM3_LINK_CODE")))
        return "The friend code is not complete. Ask the host for it again.";
    if (port < 1 || port > 55535)
        port = 3075;
    /* A joining game keeps its own port; the helper listens 10000 above it. */
    if (!start_helper(mode, code, (unsigned)(host ? port : port + 10000)))
        return "mm3_link, which connects you to friends, is missing from the game's folder.";
    snprintf(peer, sizeof peer, "127.0.0.1:%d", port + 10000);
    _putenv_s("RECOMP_NET", "nat");
    _putenv_s("RECOMP_NET_HOST", host ? "1" : "");
    _putenv_s("RECOMP_NET_PEERS", host ? "" : peer);
    _putenv_s("RECOMP_NET_ROOM", "");
    return NULL;
}
