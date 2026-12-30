#include "win.h"
#include "../shared/term.h"
#include "../shared/term_common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Output the page has not drawn yet before the reader stops to wait. */
static const LONG MOST_UNDRAWN = 262144;

struct IZTerm {
    uint64_t item, serial;
    int cols, rows;
    HPCON console;
    HANDLE input, output, shell, ending, waiter;
    /* Guards `console`, which the waiter closes while the main thread may resize it. */
    CRITICAL_SECTION lock;
    volatile LONG undrawn, closing, ended, held;
};

static volatile LONG g_serial;

static void let_go(IZTerm *term) {
    if (InterlockedDecrement(&term->held)) return;
    CloseHandle(term->input);
    CloseHandle(term->ending);
    DeleteCriticalSection(&term->lock);
    free(term);
}

/* The output pipe stays open after the shell leaves until the console is closed,
   and closing can wait for the reader, so it has a thread of its own. */
static DWORD WINAPI wait_for_end(void *with) {
    IZTerm *term = with;
    HANDLE either[] = {term->shell, term->ending};
    WaitForMultipleObjects(2, either, FALSE, INFINITE);
    EnterCriticalSection(&term->lock);
    HPCON console = term->console;
    term->console = NULL;
    LeaveCriticalSection(&term->lock);
    ClosePseudoConsole(console);
    return 0;
}

static DWORD WINAPI read_shell(void *with) {
    IZTerm *term = with;
    unsigned char block[16384];
    DWORD got = 0;
    while (ReadFile(term->output, block, sizeof(block), &got, NULL) && got) {
        if (term->closing) continue;
        InterlockedExchangeAdd(&term->undrawn, (LONG)got);
        char *script = iz_term_output(block, got);
        if (script) iz_term_post(term->item, term->serial, script);
        while (term->undrawn > MOST_UNDRAWN && !term->closing) Sleep(5);
    }
    SetEvent(term->ending);
    WaitForSingleObject(term->waiter, INFINITE);
    CloseHandle(term->waiter);
    CloseHandle(term->output);
    CloseHandle(term->shell);
    InterlockedExchange(&term->ended, 1);
    if (!term->closing) iz_term_post(term->item, term->serial, _strdup("izExit()"));
    let_go(term);
    return 0;
}

static bool find_shell(wchar_t *path, DWORD size) {
    if (SearchPathW(NULL, L"pwsh.exe", NULL, size, path, NULL)) return true;
    wchar_t system[MAX_PATH];
    if (GetSystemDirectoryW(system, MAX_PATH)) {
        _snwprintf_s(path, size, _TRUNCATE, L"%ls\\WindowsPowerShell\\v1.0\\powershell.exe", system);
        if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return true;
    }
    DWORD len = GetEnvironmentVariableW(L"ComSpec", path, size);
    return len > 0 && len < size;
}

static bool launch(HPCON console, HANDLE *shell) {
    wchar_t path[MAX_PATH * 2], command[MAX_PATH * 2 + 16], home[MAX_PATH];
    if (!find_shell(path, MAX_PATH * 2)) return false;
    _snwprintf_s(command, MAX_PATH * 2 + 16, _TRUNCATE, L"\"%ls\"", path);
    DWORD len = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
    bool has_home = len > 0 && len < MAX_PATH;

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    STARTUPINFOEXW start = {0};
    start.StartupInfo.cb = sizeof(start);
    /* Empty handles stop the shell borrowing the app's own, when it was started with its output redirected. */
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.lpAttributeList = malloc(size);
    bool made = false;
    if (start.lpAttributeList && InitializeProcThreadAttributeList(start.lpAttributeList, 1, 0, &size)) {
        PROCESS_INFORMATION child = {0};
        made = UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, console, sizeof(console), NULL, NULL) &&
               CreateProcessW(path, command, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT, NULL, has_home ? home : NULL, &start.StartupInfo, &child);
        if (made) {
            CloseHandle(child.hThread);
            *shell = child.hProcess;
        }
        DeleteProcThreadAttributeList(start.lpAttributeList);
    }
    free(start.lpAttributeList);
    return made;
}

static IZTerm *start(uint64_t item, int cols, int rows) {
    HANDLE in_read = NULL, in_write = NULL, out_read = NULL, out_write = NULL;
    HPCON console = NULL;
    HANDLE shell = NULL;
    COORD size = {(SHORT)cols, (SHORT)rows};
    bool made = CreatePipe(&in_read, &in_write, NULL, 1 << 16) && CreatePipe(&out_read, &out_write, NULL, 0) &&
                SUCCEEDED(CreatePseudoConsole(size, in_read, out_write, 0, &console)) && launch(console, &shell);
    if (in_read) CloseHandle(in_read);
    if (out_write) CloseHandle(out_write);
    if (!made) {
        if (out_read) CloseHandle(out_read);
        if (in_write) CloseHandle(in_write);
        if (console) ClosePseudoConsole(console);
        return NULL;
    }
    /* A program that has stopped reading must not freeze the app. */
    DWORD mode = PIPE_NOWAIT;
    SetNamedPipeHandleState(in_write, &mode, NULL, NULL);
    IZTerm *term = calloc(1, sizeof(IZTerm));
    *term = (IZTerm){.item = item, .serial = (uint64_t)InterlockedIncrement(&g_serial), .cols = cols, .rows = rows,
                     .console = console, .input = in_write, .output = out_read, .shell = shell, .held = 2};
    term->ending = CreateEventW(NULL, TRUE, FALSE, NULL);
    InitializeCriticalSection(&term->lock);
    term->waiter = CreateThread(NULL, 0, wait_for_end, term, 0, NULL);
    HANDLE reader = CreateThread(NULL, 0, read_shell, term, 0, NULL);
    if (reader) CloseHandle(reader);
    return term;
}

static void type_into(IZTerm *term, const char *coded) {
    size_t len = 0;
    unsigned char *bytes = iz_term_decode(coded, &len);
    for (size_t done = 0, waits = 0; done < len && waits < 100;) {
        DWORD part = (DWORD)(len - done > 4096 ? 4096 : len - done), sent = 0;
        if (!WriteFile(term->input, bytes + done, part, &sent, NULL)) break;
        if (sent) {
            done += sent;
        } else {
            Sleep(10);
            waits++;
        }
    }
    free(bytes);
}

void iz_term_message(IZTerm **term, uint64_t item, const char *message) {
    int cols = 0, rows = 0;
    if (message[0] == 'r' && sscanf_s(message + 1, "%d,%d", &cols, &rows) == 2) {
        if (cols < 2 || rows < 1 || cols > 1000 || rows > 1000) return;
        if (!*term) {
            *term = start(item, cols, rows);
            if (!*term) iz_term_post(item, 0, _strdup("izExit()"));
            return;
        }
        if (cols == (*term)->cols && rows == (*term)->rows) return;
        (*term)->cols = cols;
        (*term)->rows = rows;
        EnterCriticalSection(&(*term)->lock);
        if ((*term)->console) ResizePseudoConsole((*term)->console, (COORD){(SHORT)cols, (SHORT)rows});
        LeaveCriticalSection(&(*term)->lock);
    } else if (message[0] == 'n' && *term && (*term)->ended) {
        cols = (*term)->cols;
        rows = (*term)->rows;
        iz_term_close(term);
        *term = start(item, cols, rows);
    } else if (*term && message[0] == 'd') {
        type_into(*term, message + 1);
    } else if (*term && message[0] == 'a') {
        InterlockedExchangeAdd(&(*term)->undrawn, -(LONG)strtol(message + 1, NULL, 10));
    }
}

void iz_term_close(IZTerm **term) {
    if (!*term) return;
    InterlockedExchange(&(*term)->closing, 1);
    SetEvent((*term)->ending);
    let_go(*term);
    *term = NULL;
}

uint64_t iz_term_serial(const IZTerm *term) { return term ? term->serial : 0; }
