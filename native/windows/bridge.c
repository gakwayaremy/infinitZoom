#include "win.h"
#include <afunix.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>

static const size_t LONGEST_LINE = 4 * 1024 * 1024;
static const DWORD ANSWER_MILLISECONDS = 75000;

typedef struct Question {
    struct Question *next;
    uint64_t token;
    HANDLE answered;
    char *answer;
    size_t len;
} Question;

static IZLock *g_lock;
static Question *g_questions;
static uint64_t g_question_count;
static char *g_answer;
static size_t g_answer_len;

static bool sockets_ready(void) {
    static int ready;
    WSADATA about;
    if (!ready) ready = WSAStartup(MAKEWORD(2, 2), &about) == 0 ? 1 : -1;
    return ready > 0;
}

static bool fill_address(SOCKADDR_UN *address, const char *path) {
    if (strlen(path) >= sizeof(address->sun_path)) return false;
    memset(address, 0, sizeof(*address));
    address->sun_family = AF_UNIX;
    strcpy(address->sun_path, path);
    return true;
}

static SOCKET dial(const char *path) {
    SOCKADDR_UN address;
    if (!sockets_ready() || !fill_address(&address, path)) return INVALID_SOCKET;
    SOCKET s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) return s;
    if (connect(s, (struct sockaddr *)&address, sizeof(address)) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

static bool read_line(SOCKET s, IZString *line) {
    char chunk[16384];
    while (line->len < LONGEST_LINE) {
        int got = recv(s, chunk, sizeof(chunk), 0);
        if (got <= 0) return false;
        char *end = memchr(chunk, '\n', (size_t)got);
        iz_add(line, chunk, end ? (size_t)(end - chunk) : (size_t)got);
        if (end) return true;
    }
    return false;
}

static bool send_all(SOCKET s, const char *bytes, size_t left) {
    while (left > 0) {
        int sent = send(s, bytes, left > 1 << 20 ? 1 << 20 : (int)left, 0);
        if (sent <= 0) return false;
        bytes += sent;
        left -= (size_t)sent;
    }
    return true;
}

static bool write_line(SOCKET s, const char *line, size_t len) { return send_all(s, line, len) && send_all(s, "\n", 1); }

static TOKEN_USER *user_of(HANDLE process) {
    HANDLE token = NULL;
    DWORD size = 0;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return NULL;
    GetTokenInformation(token, TokenUser, NULL, 0, &size);
    TOKEN_USER *user = calloc(1, size ? size : 1);
    bool known = size && GetTokenInformation(token, TokenUser, user, size, &size);
    CloseHandle(token);
    if (known) return user;
    free(user);
    return NULL;
}

static bool is_same_user(SOCKET s) {
    DWORD pid = 0, got = 0;
    if (WSAIoctl(s, SIO_AF_UNIX_GETPEERPID, NULL, 0, &pid, sizeof(pid), &got, NULL, NULL) != 0) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    TOKEN_USER *theirs = user_of(process), *ours = user_of(GetCurrentProcess());
    bool same = theirs && ours && EqualSid(theirs->User.Sid, ours->User.Sid);
    CloseHandle(process);
    free(theirs);
    free(ours);
    return same;
}

static void forget(Question *q) {
    iz_lock(g_lock);
    Question **at = &g_questions;
    while (*at && *at != q) at = &(*at)->next;
    if (*at) *at = q->next;
    iz_unlock(g_lock);
}

static void answer_caller(void *with) {
    SOCKET s = (SOCKET)(uintptr_t)with;
    IZString line = {0};
    if (is_same_user(s) && read_line(s, &line) && line.len) {
        Question q = {.answered = CreateEventW(NULL, TRUE, FALSE, NULL)};
        iz_lock(g_lock);
        q.token = ++g_question_count;
        q.next = g_questions;
        g_questions = &q;
        iz_unlock(g_lock);
        iz_emit_at(IZ_ASKED, q.token, 0, 0, 0, line.bytes);
        WaitForSingleObject(q.answered, ANSWER_MILLISECONDS);
        forget(&q);
        if (q.answer) write_line(s, q.answer, q.len);
        CloseHandle(q.answered);
        free(q.answer);
    }
    free(line.bytes);
    closesocket(s);
}

static void take_callers(void *with) {
    SOCKET listener = (SOCKET)(uintptr_t)with;
    for (;;) {
        SOCKET caller = accept(listener, NULL, NULL);
        if (caller == INVALID_SOCKET) {
            if (WSAGetLastError() == WSAENOTSOCK || WSAGetLastError() == WSAEINVAL) return;
            Sleep(50);
            continue;
        }
        DWORD patience = 10000;
        setsockopt(caller, SOL_SOCKET, SO_RCVTIMEO, (const char *)&patience, sizeof(patience));
        iz_in_background(answer_caller, (void *)(uintptr_t)caller);
    }
}

static BOOL CALLBACK bring_forward(HWND window, LPARAM owner) {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != (DWORD)owner || !IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return TRUE;
    if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
    SetForegroundWindow(window);
    return FALSE;
}

uint64_t iz_already_open(const uint8_t *path, size_t len) {
    char *place = iz_text(path, len);
    SOCKET s = dial(place);
    free(place);
    if (s == INVALID_SOCKET) return 0;
    ULONG pid = 0;
    DWORD got = 0;
    if (WSAIoctl(s, SIO_AF_UNIX_GETPEERPID, NULL, 0, &pid, sizeof(pid), &got, NULL, NULL) == 0) {
        AllowSetForegroundWindow(pid);
        EnumWindows(bring_forward, (LPARAM)pid);
    }
    closesocket(s);
    return 1;
}

uint64_t iz_serve(const uint8_t *path, size_t len) {
    char *place = iz_text(path, len);
    SOCKADDR_UN address;
    SOCKET other = dial(place), s = INVALID_SOCKET;
    bool open = false;
    if (other != INVALID_SOCKET) {
        closesocket(other);
    } else if (sockets_ready() && fill_address(&address, place) && (s = socket(AF_UNIX, SOCK_STREAM, 0)) != INVALID_SOCKET) {
        char *folder = iz_folder_of(place);
        iz_make_folders(folder);
        free(folder);
        iz_remove_file(place);
        open = bind(s, (struct sockaddr *)&address, sizeof(address)) == 0 && listen(s, 16) == 0;
        if (!open) closesocket(s);
    }
    free(place);
    if (!open) return 0;
    g_lock = iz_lock_new();
    iz_in_background(take_callers, (void *)(uintptr_t)s);
    return 1;
}

void iz_reply(uint64_t token, const uint8_t *line, size_t len) {
    if (!g_lock) return;
    iz_lock(g_lock);
    for (Question *q = g_questions; q; q = q->next) {
        if (q->token != token || q->answer) continue;
        q->answer = iz_text(line, len);
        q->len = len;
        SetEvent(q->answered);
        break;
    }
    iz_unlock(g_lock);
}

static bool open_app(void) {
    if (GetEnvironmentVariableW(L"INFINITZOOM_HOME", NULL, 0)) return false;
    wchar_t program[32768];
    DWORD len = GetModuleFileNameW(NULL, program, 32768);
    if (len < 4) return false;
    wcscpy(program + len - 4, L".exe");
    STARTUPINFOW how = {.cb = sizeof(how), .dwFlags = STARTF_USESHOWWINDOW, .wShowWindow = SW_SHOWNOACTIVATE};
    PROCESS_INFORMATION app;
    if (!CreateProcessW(program, NULL, NULL, NULL, FALSE, DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, NULL, NULL, &how, &app)) return false;
    CloseHandle(app.hThread);
    CloseHandle(app.hProcess);
    return true;
}

static SOCKET reach(const char *path) {
    SOCKET s = dial(path);
    if (s != INVALID_SOCKET || !open_app()) return s;
    for (int i = 0; i < 200 && s == INVALID_SOCKET; i++) {
        Sleep(100);
        s = dial(path);
    }
    return s;
}

uint64_t iz_call(const uint8_t *path, size_t path_len, const uint8_t *line, size_t len) {
    char *place = iz_text(path, path_len);
    SOCKET s = reach(place);
    free(place);
    free(g_answer);
    g_answer = NULL;
    g_answer_len = 0;
    if (s == INVALID_SOCKET) return 0;
    IZString answer = {0};
    if (!write_line(s, (const char *)line, len) || !read_line(s, &answer) || !answer.len) {
        answer.len = 0;
        iz_add_text(&answer, "closed");
    }
    closesocket(s);
    g_answer = answer.bytes;
    g_answer_len = answer.len;
    return g_answer_len;
}

uint64_t iz_call_take(uint8_t *out, size_t cap) {
    if (g_answer_len > cap) return 0;
    memcpy(out, g_answer, g_answer_len);
    return g_answer_len;
}
