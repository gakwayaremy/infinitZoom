#include "win.h"
#include <shellapi.h>
#include <shlobj.h>
#include <process.h>
#include <stdlib.h>
#include <string.h>

struct IZLock {
    SRWLOCK lock;
};

IZLock *iz_lock_new(void) {
    IZLock *made = malloc(sizeof(IZLock));
    InitializeSRWLock(&made->lock);
    return made;
}

void iz_lock(IZLock *lock) { AcquireSRWLockExclusive(&lock->lock); }
void iz_unlock(IZLock *lock) { ReleaseSRWLockExclusive(&lock->lock); }

double iz_now(void) {
    LARGE_INTEGER now, rate;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&rate);
    return (double)now.QuadPart / (double)rate.QuadPart;
}

typedef struct {
    void (*work)(void *);
    void *with;
} Job;

static unsigned __stdcall do_job(void *given) {
    Job job = *(Job *)given;
    free(given);
    HRESULT ready = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    job.work(job.with);
    if (SUCCEEDED(ready)) CoUninitialize();
    return 0;
}

void iz_in_background(void (*work)(void *), void *with) {
    Job *job = malloc(sizeof(Job));
    *job = (Job){work, with};
    HANDLE thread = (HANDLE)_beginthreadex(NULL, 0, do_job, job, 0, NULL);
    if (thread) CloseHandle(thread);
    else do_job(job);
}

wchar_t *iz_wide(const char *text) {
    int count = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    wchar_t *wide = calloc((size_t)count + 1, sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, count);
    return wide;
}

char *iz_narrow(const wchar_t *text) {
    int count = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    char *narrow = calloc((size_t)count + 1, 1);
    WideCharToMultiByte(CP_UTF8, 0, text, -1, narrow, count, NULL, NULL);
    return narrow;
}

wchar_t *iz_wide_path(const char *path) {
    wchar_t *plain = iz_wide(path);
    for (wchar_t *c = plain; *c; c++) {
        if (*c == L'/') *c = L'\\';
    }
    if (wcslen(plain) < MAX_PATH - 12) return plain;
    DWORD room = GetFullPathNameW(plain, 0, NULL, NULL);
    wchar_t *full = calloc((size_t)room + 8, sizeof(wchar_t));
    bool share = plain[0] == L'\\';
    if (!share) wcscpy(full, L"\\\\?\\");
    GetFullPathNameW(plain, room, full + (share ? 0 : 4), NULL);
    free(plain);
    return full;
}

FILE *iz_open_file(const char *path, const char *mode) {
    wchar_t *place = iz_wide_path(path), *how = iz_wide(mode);
    FILE *file = _wfopen(place, how);
    free(place);
    free(how);
    return file;
}

static DWORD traits_of(const char *path) {
    wchar_t *place = iz_wide_path(path);
    DWORD traits = GetFileAttributesW(place);
    free(place);
    return traits;
}

bool iz_is_file(const char *path) {
    DWORD traits = traits_of(path);
    return traits != INVALID_FILE_ATTRIBUTES && !(traits & FILE_ATTRIBUTE_DIRECTORY);
}

bool iz_is_folder(const char *path) {
    DWORD traits = traits_of(path);
    return traits != INVALID_FILE_ATTRIBUTES && (traits & FILE_ATTRIBUTE_DIRECTORY);
}

bool iz_make_folders(const char *path) {
    if (!*path || iz_is_folder(path)) return true;
    char *above = iz_folder_of(path);
    if (*above && strlen(above) < strlen(path)) iz_make_folders(above);
    free(above);
    wchar_t *place = iz_wide_path(path);
    bool made = CreateDirectoryW(place, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
    free(place);
    return made;
}

bool iz_copy_file(const char *from, const char *to) {
    wchar_t *source = iz_wide_path(from), *target = iz_wide_path(to);
    bool done = CopyFileW(source, target, FALSE);
    free(source);
    free(target);
    return done;
}

bool iz_remove_file(const char *path) {
    wchar_t *place = iz_wide_path(path);
    SetFileAttributesW(place, FILE_ATTRIBUTE_NORMAL);
    bool gone = DeleteFileW(place);
    free(place);
    return gone;
}

char *iz_real_path(const char *path) {
    wchar_t *place = iz_wide_path(path);
    HANDLE file = CreateFileW(place, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(place);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    DWORD room = GetFinalPathNameByHandleW(file, NULL, 0, FILE_NAME_NORMALIZED);
    wchar_t *found = calloc((size_t)room + 2, sizeof(wchar_t));
    DWORD len = GetFinalPathNameByHandleW(file, found, room + 1, FILE_NAME_NORMALIZED);
    CloseHandle(file);
    if (!len) {
        free(found);
        return NULL;
    }
    char *narrow;
    if (wcsncmp(found, L"\\\\?\\UNC\\", 8) == 0) {
        found[6] = L'\\';
        narrow = iz_narrow(found + 6);
    } else {
        narrow = iz_narrow(wcsncmp(found, L"\\\\?\\", 4) == 0 ? found + 4 : found);
    }
    free(found);
    return narrow;
}

static char *program_path(void) {
    wchar_t place[32768];
    GetModuleFileNameW(NULL, place, 32768);
    return iz_narrow(place);
}

char *iz_program_folder(void) {
    char *program = program_path(), *folder = iz_folder_of(program);
    free(program);
    return folder;
}

/* Starts the app again, drawing with Windows' software renderer. Only tried once. */
uint64_t iz_retry_in_software(void) {
    if (GetEnvironmentVariableW(L"BLOOD_UI_FORCE_WARP", NULL, 0)) return 0;
    wchar_t program[32768];
    DWORD len = GetModuleFileNameW(NULL, program, 32768);
    if (!len || len >= 32768) return 0;
    SetEnvironmentVariableW(L"BLOOD_UI_FORCE_WARP", L"1");
    STARTUPINFOW start = {.cb = sizeof(start)};
    PROCESS_INFORMATION again = {0};
    if (!CreateProcessW(program, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &start, &again)) return 0;
    CloseHandle(again.hThread);
    CloseHandle(again.hProcess);
    return 1;
}

char *iz_font_folder(void) {
    char *folder = iz_program_folder(), *fonts = iz_format("%s\\fonts", folder);
    free(folder);
    if (iz_is_folder(fonts)) return fonts;
    free(fonts);
    wchar_t here[32768];
    GetCurrentDirectoryW(32768, here);
    char *current = iz_narrow(here), *local = iz_format("%s\\assets\\fonts", current);
    free(current);
    return local;
}

uint64_t iz_program(uint8_t *out, size_t cap) {
    char *program = program_path(), *dot = strrchr(program, '.');
    if (dot && _stricmp(dot, ".exe") == 0) {
        char *console = iz_format("%.*s.com", (int)(dot - program), program);
        if (iz_is_file(console)) {
            free(program);
            program = console;
        } else {
            free(console);
        }
    }
    uint64_t len = iz_hand_over(program, out, cap);
    free(program);
    return len;
}

uint64_t iz_clock(uint8_t *out, size_t cap) {
    SYSTEMTIME now;
    TIME_ZONE_INFORMATION zone;
    GetLocalTime(&now);
    DWORD season = GetTimeZoneInformation(&zone);
    long behind = zone.Bias + (season == TIME_ZONE_ID_DAYLIGHT ? zone.DaylightBias : season == TIME_ZONE_ID_STANDARD ? zone.StandardBias : 0);
    long ahead = behind > 0 ? behind : -behind;
    char *text = iz_format("%04d-%02d-%02dT%02d:%02d:%02d%c%02ld:%02ld", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
                           behind > 0 ? '-' : '+', ahead / 60, ahead % 60);
    uint64_t len = iz_hand_over(text, out, cap);
    free(text);
    return len;
}

uint64_t iz_trash(const uint8_t *path, size_t len) {
    char *asked = iz_text(path, len);
    wchar_t *place = iz_wide(asked), full[32768] = {0};
    for (wchar_t *c = place; *c; c++) {
        if (*c == L'/') *c = L'\\';
    }
    GetFullPathNameW(place, 32766, full, NULL);
    SHFILEOPSTRUCTW order = {.wFunc = FO_DELETE, .pFrom = full, .fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_WANTNUKEWARNING};
    bool gone = SHFileOperationW(&order) == 0 && !order.fAnyOperationsAborted && !iz_is_folder(asked) && !iz_is_file(asked);
    free(place);
    free(asked);
    return gone;
}

static void reveal(void *with) {
    wchar_t *place = with;
    LPITEMIDLIST item = NULL;
    if (SUCCEEDED(SHParseDisplayName(place, NULL, &item, 0, NULL)) && item) {
        SHOpenFolderAndSelectItems(item, 0, NULL, 0);
        CoTaskMemFree(item);
    }
    free(place);
}

void iz_reveal(const uint8_t *path, size_t len) {
    char *asked = iz_text(path, len);
    wchar_t *place = iz_wide(asked);
    for (wchar_t *c = place; *c; c++) {
        if (*c == L'/') *c = L'\\';
    }
    free(asked);
    iz_on_main(reveal, place);
}

void iz_copy(const uint8_t *text, size_t len) {
    char *narrow = iz_text(text, len);
    wchar_t *wide = iz_wide(narrow);
    size_t size = (wcslen(wide) + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
    memcpy(GlobalLock(memory), wide, size);
    GlobalUnlock(memory);
    free(narrow);
    free(wide);
    bool kept = false;
    if (OpenClipboard(iz_board())) {
        EmptyClipboard();
        kept = SetClipboardData(CF_UNICODETEXT, memory) != NULL;
        CloseClipboard();
    }
    if (!kept) GlobalFree(memory);
}

static char *videos_folder(void) {
    wchar_t *place = NULL;
    char *folder = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Videos, 0, NULL, &place))) folder = iz_narrow(place);
    CoTaskMemFree(place);
    return folder ? folder : iz_program_folder();
}

uint64_t iz_recording_path(const uint8_t *name, size_t len, uint8_t *out, size_t cap) {
    wchar_t chosen[32768];
    char *folder;
    if (GetEnvironmentVariableW(L"INFINITZOOM_RECORDINGS", chosen, 32768)) {
        folder = iz_narrow(chosen);
    } else {
        char *videos = videos_folder();
        folder = iz_format("%s\\infinitZoom", videos);
        free(videos);
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    char *asked = iz_text(name, len), *clean = iz_clean_name(asked);
    char *path = iz_format("%s\\%s %04d-%02d-%02d %02d.%02d.%02d.mp4", folder, clean, now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    uint64_t size = iz_hand_over(path, out, cap);
    free(asked);
    free(clean);
    free(folder);
    free(path);
    return size;
}

void iz_captions(const uint8_t *path, size_t len, uint64_t token) {
    (void)path;
    (void)len;
    iz_emit_at(IZ_WORDS, token, 0, 0, -1, "Captions from your voice are made on a Mac only.");
}
