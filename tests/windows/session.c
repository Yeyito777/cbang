/* What a packaged game saves as its user signs out, or shuts Windows down.
 * Windows ends a process as soon as its window has answered WM_ENDSESSION.
 * On Linux, from the repository root:
 *   make && make windows WIN_APP=tests/windows/app.c WIN_EXE=build/windows/SessionTest.exe
 *   mkdir -p build/windows/session && cp -R tests/windows/session/changeable build/windows/session/
 *   ./cbang build-windows build/windows/session
 *   cp build/windows/{SessionTest.exe,SDL2.dll} build/windows/session/
 *   x86_64-w64-mingw32-gcc -municode -static tests/windows/session.c -luser32 -o build/windows/session/check.exe
 * Then run check.exe there, on Windows or under xvfb-run with Wine. It leaves
 * nothing behind in LocalAppData. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define check(e) do { if (!(e)) { fprintf(stderr, "line %d: %s (Win32 %lu)\n", __LINE__, #e, GetLastError()); \
    if (game.hProcess) { TerminateProcess(game.hProcess, 1); } \
    exit(1); } } while (0)
static PROCESS_INFORMATION game;
static HWND window;
static wchar_t dir[MAX_PATH], path[MAX_PATH + 32];

static wchar_t *at(const wchar_t *name) {
    swprintf(path, MAX_PATH + 32, L"%ls%ls", dir, name);
    return path;
}

static BOOL CALLBACK look(HWND h, LPARAM arg) {
    DWORD pid;
    (void)arg;
    GetWindowThreadProcessId(h, &pid);
    /* An NVIDIA driver window can be first in Z order and have a title too. */
    if (pid == game.dwProcessId && IsWindowVisible(h) && GetWindowTextLengthW(h) && !GetWindow(h, GW_OWNER)) { window = h; return FALSE; }
    return TRUE;
}

static LONGLONG size(const wchar_t *name) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(at(name), GetFileExInfoStandard, &a)) return -1;
    return ((LONGLONG)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}

int wmain(void) {
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    check(n && n < MAX_PATH - 32);
    wcscat(dir, L"\\SessionTest\\");
    check(GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES);
    wchar_t cmd[] = L"SessionTest.exe";
    STARTUPINFOW si = { .cb = sizeof si };
    check(CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &game));
    ULONGLONG end = GetTickCount64() + 30000;
    while (size(L"data\\ready") < 0 || (EnumWindows(look, 0), !window)) {
        check(GetTickCount64() < end && WaitForSingleObject(game.hProcess, 20) == WAIT_TIMEOUT);
    }
    /* Another program may still say no: the game goes on. */
    check(SendMessageW(window, WM_QUERYENDSESSION, 0, 0));
    SendMessageW(window, WM_ENDSESSION, FALSE, 0);
    check(WaitForSingleObject(game.hProcess, 300) == WAIT_TIMEOUT && size(L"data\\last") < 0);
    DWORD_PTR answer;
    check(SendMessageTimeoutW(window, WM_ENDSESSION, TRUE, 0, SMTO_BLOCK, 40000, &answer));
    TerminateProcess(game.hProcess, 99);
    WaitForSingleObject(game.hProcess, 5000);
    LONGLONG world = size(L"data\\world"), last = size(L"data\\last");
    const wchar_t *files[] = { L"data\\ready", L"data\\world", L"data\\last", L"last.log" };
    for (int i = 0; i < 4; i++) DeleteFileW(at(files[i]));
    WIN32_FIND_DATAW left;
    HANDLE find = FindFirstFileW(at(L"data\\.cb-*"), &left);
    if (find != INVALID_HANDLE_VALUE) {
        do { wchar_t name[MAX_PATH]; swprintf(name, MAX_PATH, L"data\\%ls", left.cFileName); DeleteFileW(at(name)); }
        while (FindNextFileW(find, &left));
        FindClose(find);
    }
    RemoveDirectoryW(at(L"data"));
    RemoveDirectoryW(at(L""));
    if (world != 8000000 || last != 5) { fprintf(stderr, "lost: world %lld, last %lld\n", world, last); return 1; }
    puts("Windows session passed");
    return 0;
}
