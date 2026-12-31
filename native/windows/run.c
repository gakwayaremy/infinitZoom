#include "win.h"
#include <stdlib.h>
#include <string.h>

static const double LONGEST_RUN = 30, LONGEST_PATIENT_RUN = 900, REPORT_EVERY = 0.15;
static const size_t MOST_OUTPUT = 262144, MOST_PATIENT_OUTPUT = 8388608;
enum { ENDED_LATE = -1, ENDED_LOUD = -2, ENDED_STOPPED = -3, NOT_STARTED = 126 };

typedef struct Run {
    struct Run *next;
    uint64_t item, token;
    char *file, *script, *code;
    HANDLE job;
    volatile LONG stopped;
    bool patient;
} Run;

static IZLock *g_lock;
static Run *g_runs;

static void hold(void) {
    if (!g_lock) g_lock = iz_lock_new();
    iz_lock(g_lock);
}

static void leave(Run *run) {
    hold();
    Run **at = &g_runs;
    while (*at && *at != run) at = &(*at)->next;
    if (*at) *at = run->next;
    iz_unlock(g_lock);
    free(run->file);
    free(run->script);
    free(run->code);
    free(run);
}

void iz_run_stop(uint64_t item) {
    hold();
    for (Run *run = g_runs; run; run = run->next) {
        if (run->item == item) InterlockedExchange(&run->stopped, 1);
    }
    iz_unlock(g_lock);
}

void iz_runs_close(void) {
    hold();
    for (Run *run = g_runs; run; run = run->next) {
        InterlockedExchange(&run->stopped, 1);
        if (run->job) TerminateJobObject(run->job, 1);
    }
    iz_unlock(g_lock);
}

static void add_wide(wchar_t **all, size_t *len, const wchar_t *entry) {
    size_t more = wcslen(entry) + 1;
    *all = realloc(*all, (*len + more + 1) * sizeof(wchar_t));
    memcpy(*all + *len, entry, more * sizeof(wchar_t));
    *len += more;
    (*all)[*len] = 0;
}

static bool is_named(const wchar_t *entry, const wchar_t *name) {
    size_t len = wcslen(name);
    return _wcsnicmp(entry, name, len) == 0 && entry[len] == L'=';
}

static wchar_t *environment(void) {
    static const wchar_t *const fixed[] = {L"NO_COLOR=1", L"TERM=dumb", L"PYTHONDONTWRITEBYTECODE=1", L"PYTHONUTF8=1", L"DOTNET_NOLOGO=1"};
    static const wchar_t *const replaced[] = {L"NO_COLOR", L"TERM", L"PYTHONDONTWRITEBYTECODE", L"PYTHONUTF8", L"DOTNET_NOLOGO"};
    wchar_t *ours = GetEnvironmentStringsW(), *all = NULL, home[MAX_PATH] = {0};
    size_t len = 0;
    GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
    for (const wchar_t *entry = ours; *entry; entry += wcslen(entry) + 1) {
        bool skip = _wcsnicmp(entry, L"INFINITZOOM_", 12) == 0;
        for (size_t i = 0; i < sizeof(replaced) / sizeof(*replaced); i++) skip = skip || is_named(entry, replaced[i]);
        if (skip) continue;
        if (is_named(entry, L"PATH")) {
            size_t room = wcslen(entry) + wcslen(home) * 2 + 64;
            wchar_t *longer = calloc(room, sizeof(wchar_t));
            _snwprintf(longer, room - 1, L"%ls;%ls\\.blood\\bin;%ls\\.cargo\\bin", entry, home, home);
            add_wide(&all, &len, longer);
            free(longer);
        } else {
            add_wide(&all, &len, entry);
        }
    }
    for (size_t i = 0; i < sizeof(fixed) / sizeof(*fixed); i++) add_wide(&all, &len, fixed[i]);
    FreeEnvironmentStringsW(ours);
    return all;
}

static char *fresh_folder(void) {
    wchar_t temp[MAX_PATH + 1], full[32768];
    GetTempPathW(MAX_PATH, temp);
    if (!GetLongPathNameW(temp, full, 32768)) wcscpy(full, temp);
    static volatile LONG count;
    char *root = iz_narrow(full);
    char *folder = iz_format("%sinfinitZoom-run-%lu-%ld-%llu", root, GetCurrentProcessId(), InterlockedIncrement(&count), (unsigned long long)GetTickCount64());
    free(root);
    iz_make_folders(folder);
    return folder;
}

static void remove_folder(const wchar_t *folder) {
    wchar_t *pattern = calloc(wcslen(folder) + 3, sizeof(wchar_t));
    wcscpy(pattern, folder);
    wcscat(pattern, L"\\*");
    WIN32_FIND_DATAW found;
    HANDLE all = FindFirstFileW(pattern, &found);
    free(pattern);
    if (all != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(found.cFileName, L".") == 0 || wcscmp(found.cFileName, L"..") == 0) continue;
            wchar_t *place = calloc(wcslen(folder) + wcslen(found.cFileName) + 2, sizeof(wchar_t));
            wcscpy(place, folder);
            wcscat(place, L"\\");
            wcscat(place, found.cFileName);
            bool link = found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT;
            bool inner = found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
            SetFileAttributesW(place, FILE_ATTRIBUTE_NORMAL);
            if (inner && !link) remove_folder(place);
            else if (inner) RemoveDirectoryW(place);
            else DeleteFileW(place);
            free(place);
        } while (FindNextFileW(all, &found));
        FindClose(all);
    }
    RemoveDirectoryW(folder);
}

static char *batch_from(const char *script) {
    IZString all = {0};
    iz_add_text(&all, "@echo off\r\nchcp 65001 >nul\r\n");
    for (const char *c = script; *c; c++) {
        if (*c == '\n' && (c == script || c[-1] != '\r')) iz_add_text(&all, "\r");
        iz_add(&all, c, 1);
    }
    iz_add_text(&all, "\r\n");
    return all.bytes;
}

static HANDLE launch(Run *run, const char *folder, HANDLE *reader) {
    SECURITY_ATTRIBUTES shared = {.nLength = sizeof(shared), .bInheritHandle = TRUE};
    HANDLE writer = NULL, nothing;
    if (!CreatePipe(reader, &writer, &shared, 1 << 20)) return NULL;
    SetHandleInformation(*reader, HANDLE_FLAG_INHERIT, 0);
    nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &shared, OPEN_EXISTING, 0, NULL);
    HANDLE lent[2] = {nothing, writer};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    LPPROC_THREAD_ATTRIBUTE_LIST traits = malloc(size);
    InitializeProcThreadAttributeList(traits, 1, 0, &size);
    UpdateProcThreadAttribute(traits, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, lent, sizeof(lent), NULL, NULL);
    STARTUPINFOEXW how = {.StartupInfo = {.cb = sizeof(how), .dwFlags = STARTF_USESTDHANDLES, .hStdInput = nothing, .hStdOutput = writer, .hStdError = writer}, .lpAttributeList = traits};
    PROCESS_INFORMATION child = {0};
    wchar_t order[] = L"cmd.exe /d /c infinitzoom-run.cmd", *where = iz_wide_path(folder), *names = environment(), shell[MAX_PATH + 16];
    UINT len = GetSystemDirectoryW(shell, MAX_PATH);
    wcscpy(shell + len, L"\\cmd.exe");
    DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
    bool started = CreateProcessW(shell, order, NULL, NULL, TRUE, flags, names, where, &how.StartupInfo, &child);
    DeleteProcThreadAttributeList(traits);
    free(traits);
    free(where);
    free(names);
    CloseHandle(writer);
    CloseHandle(nothing);
    if (started && !AssignProcessToJobObject(run->job, child.hProcess)) {
        TerminateProcess(child.hProcess, 1);
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
        started = false;
    }
    if (!started) {
        CloseHandle(*reader);
        return NULL;
    }
    ResumeThread(child.hThread);
    CloseHandle(child.hThread);
    return child.hProcess;
}

static size_t room_for(const Run *run) { return run->patient ? MOST_PATIENT_OUTPUT : MOST_OUTPUT; }

static bool drain(HANDLE reader, IZString *output, size_t room) {
    bool found = false;
    DWORD waiting = 0, got = 0;
    char block[16384];
    while (output->len < room && PeekNamedPipe(reader, NULL, 0, NULL, &waiting, NULL) && waiting) {
        if (!ReadFile(reader, block, waiting < sizeof(block) ? waiting : sizeof(block), &got, NULL) || !got) break;
        iz_add(output, block, got);
        found = true;
    }
    return found;
}

static void report(Run *run, const IZString *output, const char *folder) {
    char *text = iz_readable_output(output->bytes, output->len, folder);
    iz_emit_at(IZ_RAN, run->item, (double)run->token, 1, 0, text);
    free(text);
}

static int follow(Run *run, HANDLE process, HANDLE reader, IZString *output, const char *folder) {
    double start = iz_now(), told = 0;
    bool news = false;
    int code = 0;
    for (;;) {
        bool over = WaitForSingleObject(process, 25) == WAIT_OBJECT_0;
        news = drain(reader, output, room_for(run)) || news;
        if (over) {
            DWORD ended = 0;
            GetExitCodeProcess(process, &ended);
            code = output->len >= room_for(run) ? ENDED_LOUD : (int)ended < 0 && (int)ended >= ENDED_STOPPED ? 255 : (int)ended;
            break;
        }
        if (news && iz_now() - told > REPORT_EVERY) {
            report(run, output, folder);
            told = iz_now();
            news = false;
        }
        code = run->stopped ? ENDED_STOPPED : output->len >= room_for(run) ? ENDED_LOUD : iz_now() - start > (run->patient ? LONGEST_PATIENT_RUN : LONGEST_RUN) ? ENDED_LATE : 0;
        if (code) break;
    }
    TerminateJobObject(run->job, 1);
    WaitForSingleObject(process, 2000);
    return code;
}

static HANDLE new_job(void) {
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {.BasicLimitInformation = {.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION}};
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    return job;
}

static void perform(void *with) {
    Run *run = with;
    char *folder = fresh_folder(), *source = iz_format("%s\\%s", folder, run->file), *order = iz_format("%s\\infinitzoom-run.cmd", folder), *batch = batch_from(run->script);
    iz_write_file(source, run->code);
    iz_write_file(order, batch);
    IZString output = {0};
    iz_add(&output, "", 0);
    HANDLE job = new_job(), reader = NULL;
    hold();
    run->job = job;
    iz_unlock(g_lock);
    double start = iz_now();
    int code = ENDED_STOPPED;
    if (!run->stopped) {
        HANDLE process = launch(run, folder, &reader);
        code = process ? follow(run, process, reader, &output, folder) : NOT_STARTED;
        if (process) {
            CloseHandle(process);
            CloseHandle(reader);
        }
    }
    char *text = iz_readable_output(output.bytes, output.len, folder), *ending = iz_format("%f\n%s", iz_now() - start, text);
    iz_emit_at(IZ_RAN, run->item, (double)run->token, 0, code, ending);
    hold();
    run->job = NULL;
    iz_unlock(g_lock);
    CloseHandle(job);
    wchar_t *place = iz_wide_path(folder);
    remove_folder(place);
    free(place);
    free(ending);
    free(text);
    free(output.bytes);
    free(folder);
    free(source);
    free(order);
    free(batch);
    leave(run);
}

void iz_run(uint64_t item, uint64_t token, uint64_t patient, const uint8_t *name, size_t name_len, const uint8_t *script, size_t script_len, const uint8_t *code, size_t len) {
    iz_run_stop(item);
    Run *run = calloc(1, sizeof(Run));
    *run = (Run){.item = item, .token = token, .file = iz_text(name, name_len), .script = iz_text(script, script_len), .code = iz_text(code, len), .patient = patient != 0};
    hold();
    run->next = g_runs;
    g_runs = run;
    iz_unlock(g_lock);
    iz_in_background(perform, run);
}
