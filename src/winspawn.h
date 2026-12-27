/* winspawn.h: child processes for the compiler and the holder. */
#ifndef CB_WINSPAWN_H
#define CB_WINSPAWN_H

#include "cbang.h"
#include "winfs.h"
#include <windows.h>

/* Closing the last handle stops every process in the job, including any
 * subprocesses (gcc, for example, starts cc1, as, collect2 and ld). */
static inline HANDLE cb_job(void) {
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (!job) return NULL;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = { 0 };
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits)) return job;
    CloseHandle(job);
    return NULL;
}

/* Quote one argument as the Windows C runtime reads it. Backslashes count
 * twice in front of a quote, including the closing one. No shell. */
static inline void cb_win_arg(Buf *line, const char *arg) {
    if (line->n) buf_puts(line, " ");
    buf_puts(line, "\"");
    for (const char *s = arg; ; s++) {
        size_t n = strspn(s, "\\");
        buf_putn(line, s, n);
        if (!s[n] || s[n] == '"') buf_putn(line, s, n);
        s += n;
        if (!*s) break;
        if (*s == '"') buf_puts(line, "\\");
        buf_putn(line, s, 1);
    }
    buf_puts(line, "\"");
}

static inline HANDLE cb_child_stream(HANDLE h, DWORD mode) {
    if (h) {
        HANDLE copy = NULL, self = GetCurrentProcess();
        return DuplicateHandle(self, h, self, &copy, 0, TRUE, DUPLICATE_SAME_ACCESS) ? copy : NULL;
    }
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE nul = CreateFileW(L"NUL", mode, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    return nul == INVALID_HANDLE_VALUE ? NULL : nul;
}

/* UTF-8 absolute executable path, argv including argv[0]. NULL cwd inherits
 * the current directory. NULL streams go to NUL. Only the three standard
 * streams may be inherited, even when two threads spawn at once. The caller
 * keeps its own handles and closes the returned process handle (NULL on error). */
static inline HANDLE cb_spawn(const char *exe, const char *const argv[], const char *cwd,
                              HANDLE output, HANDLE errors, HANDLE job) {
    Buf line = { 0 };
    for (int i = 0; argv[i]; i++) cb_win_arg(&line, argv[i]);
    wchar_t *app = cb_wide(exe), *cmd = cb_wide(line.p), *dir = cwd ? cb_wide(cwd) : NULL;
    PROCESS_INFORMATION pi = { 0 };
    STARTUPINFOEXW si = { 0 };
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    HANDLE streams[] = { cb_child_stream(NULL, GENERIC_READ), cb_child_stream(output, GENERIC_WRITE),
                         cb_child_stream(errors, GENERIC_WRITE) };
    si.StartupInfo.hStdInput = streams[0];
    si.StartupInfo.hStdOutput = streams[1];
    si.StartupInfo.hStdError = streams[2];
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    si.lpAttributeList = xalloc(size);
    if (InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) {
        DWORD flags = CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | (job ? CREATE_SUSPENDED : 0);
        if (app && cmd && (!cwd || dir) && streams[0] && streams[1] && streams[2] &&
            UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, streams, sizeof streams, NULL, NULL) &&
            CreateProcessW(app, cmd, NULL, NULL, TRUE, flags, NULL, dir, &si.StartupInfo, &pi)) {
            if (job && (!AssignProcessToJobObject(job, pi.hProcess) || ResumeThread(pi.hThread) == (DWORD)-1)) {
                TerminateProcess(pi.hProcess, 1);
                CloseHandle(pi.hProcess);
                pi.hProcess = NULL;
            }
            CloseHandle(pi.hThread);
        }
        DeleteProcThreadAttributeList(si.lpAttributeList);
    }
    for (int i = 0; i < 3; i++) if (streams[i]) CloseHandle(streams[i]);
    free(si.lpAttributeList);
    free(app);
    free(cmd);
    free(dir);
    free(line.p);
    return pi.hProcess;
}

#endif
