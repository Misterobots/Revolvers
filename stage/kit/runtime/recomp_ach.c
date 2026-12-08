// Recomp Achievements local-pipe client (SDK Format v1, compatible with RecompLauncher's RL_SESSION pipe).
// Zero external dependencies; strictly non-blocking (PIPE_NOWAIT) so it can never stall gameplay.
// When RL_SESSION is not present in the environment, every function returns immediately.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "host.h"
#include "input.h"
#include "platform/platform.h"
#include "recomp_ach.h"

#define RL_ACH_SDK_VERSION 1
#define RL_RETRY_MS 2000

static PlatMutex ach_lock = PLAT_MUTEX_INIT;
static int ach_inited;
static char ach_addr[256];
static char ach_presence[256];
static uint64_t ach_frame_num;
static uint64_t ach_retry_ms;
static uint64_t ach_presence_frame;

#ifdef _WIN32
static HANDLE ach_pipe = INVALID_HANDLE_VALUE;
#endif

static void json_escape(const char *src, char *dst, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; src && src[i] && o + 2 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') { dst[o++] = '\\'; dst[o++] = (char)c; }
        else if (c >= 0x20) dst[o++] = (char)c;
    }
    dst[o] = 0;
}

static void pipe_close_locked(void) {
#ifdef _WIN32
    if (ach_pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(ach_pipe);
        ach_pipe = INVALID_HANDLE_VALUE;
    }
#endif
}

static void pipe_send_locked(const char *line) {
#ifdef _WIN32
    if (ach_pipe == INVALID_HANDLE_VALUE || !line) return;
    DWORD written = 0;
    DWORD len = (DWORD)strlen(line);
    if (!WriteFile(ach_pipe, line, len, &written, NULL)) {
        DWORD err = GetLastError();
        if (err != ERROR_NO_DATA && err != ERROR_PIPE_BUSY) pipe_close_locked();
    }
#else
    (void)line;
#endif
}

static void pipe_drain_locked(void) {
#ifdef _WIN32
    if (ach_pipe == INVALID_HANDLE_VALUE) return;
    DWORD avail = 0;
    if (!PeekNamedPipe(ach_pipe, NULL, 0, NULL, &avail, NULL)) {
        pipe_close_locked();
        return;
    }
    char sink[512];
    while (avail > 0) {
        DWORD got = 0;
        DWORD want = avail > sizeof sink ? (DWORD)sizeof sink : avail;
        if (!ReadFile(ach_pipe, sink, want, &got, NULL) || got == 0) break;
        avail = got < avail ? avail - got : 0;
    }
#endif
}

static void pipe_try_connect_locked(int wait) {
#ifdef _WIN32
    if (!ach_addr[0] || ach_pipe != INVALID_HANDLE_VALUE) return;
    uint64_t now = (uint64_t)GetTickCount64();
    if (!wait && now < ach_retry_ms) return;
    ach_retry_ms = now + RL_RETRY_MS;
    char path[320];
    if (!strncmp(ach_addr, "\\\\.\\pipe\\", 9)) snprintf(path, sizeof path, "%s", ach_addr);
    else snprintf(path, sizeof path, "\\\\.\\pipe\\%s", ach_addr);
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int tries = 0; tries < (wait ? 4 : 1); tries++) {
        h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY || !wait) break;
        if (!WaitNamedPipeA(path, 500)) break;
    }
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
    SetNamedPipeHandleState(h, &mode, NULL, NULL);
    ach_pipe = h;
    ach_presence[0] = 0;
    char hello[256];
    snprintf(hello, sizeof hello,
             "{\"t\":\"hello\",\"sdk\":%d,\"console\":\"\",\"memory\":false,\"game\":\"revolvers\",\"version\":\"1.4\"}\n",
             RL_ACH_SDK_VERSION);
    pipe_send_locked(hello);
    rt_log("achievements: connected to RecompLauncher session pipe");
#else
    (void)wait;
#endif
}

void recomp_ach_init(void) {
    plat_mutex_lock(&ach_lock);
    if (!ach_inited) {
        ach_inited = 1;
        const char *env = getenv("RL_SESSION");
        if (env && *env) {
            snprintf(ach_addr, sizeof ach_addr, "%s", env);
            pipe_try_connect_locked(1);
        }
    }
    plat_mutex_unlock(&ach_lock);
}

void recomp_ach_frame(uint64_t frame) {
    if (!ach_inited) recomp_ach_init();
    if (!ach_addr[0]) return;
    plat_mutex_lock(&ach_lock);
    ach_frame_num = frame;
    pipe_try_connect_locked(0);
    pipe_drain_locked();
    if (frame - ach_presence_frame >= 300 || ach_presence[0] == 0) {
        ach_presence_frame = frame;
        const char *status = input_p2_connected() ? "Playing Orbitals (2P Co-op)" : "Playing Orbitals";
        if (strcmp(status, ach_presence) != 0) {
            snprintf(ach_presence, sizeof ach_presence, "%s", status);
            char esc[256], line[320];
            json_escape(ach_presence, esc, sizeof esc);
            snprintf(line, sizeof line, "{\"t\":\"presence\",\"text\":\"%s\"}\n", esc);
            pipe_send_locked(line);
        }
    }
    plat_mutex_unlock(&ach_lock);
}

void recomp_ach_event(const char *name) {
    if (!name || !*name || !ach_addr[0]) return;
    plat_mutex_lock(&ach_lock);
    char esc[128], line[256];
    json_escape(name, esc, sizeof esc);
    snprintf(line, sizeof line, "{\"t\":\"event\",\"name\":\"%s\",\"frame\":%llu}\n",
             esc, (unsigned long long)ach_frame_num);
    pipe_send_locked(line);
    plat_mutex_unlock(&ach_lock);
}

void recomp_ach_presence(const char *text) {
    if (!text || !ach_addr[0]) return;
    plat_mutex_lock(&ach_lock);
    if (strcmp(text, ach_presence) != 0) {
        snprintf(ach_presence, sizeof ach_presence, "%s", text);
        char esc[256], line[320];
        json_escape(ach_presence, esc, sizeof esc);
        snprintf(line, sizeof line, "{\"t\":\"presence\",\"text\":\"%s\"}\n", esc);
        pipe_send_locked(line);
    }
    plat_mutex_unlock(&ach_lock);
}

void recomp_ach_save_loaded(void) {
    if (!ach_addr[0]) return;
    plat_mutex_lock(&ach_lock);
    pipe_send_locked("{\"t\":\"save_loaded\"}\n");
    plat_mutex_unlock(&ach_lock);
}

void recomp_ach_casual(const char *reason) {
    if (!ach_addr[0]) return;
    plat_mutex_lock(&ach_lock);
    char esc[64], line[160];
    json_escape(reason ? reason : "cheats", esc, sizeof esc);
    snprintf(line, sizeof line, "{\"t\":\"casual\",\"reason\":\"%s\"}\n", esc);
    pipe_send_locked(line);
    plat_mutex_unlock(&ach_lock);
}

int recomp_ach_connected(void) {
#ifdef _WIN32
    return ach_pipe != INVALID_HANDLE_VALUE;
#else
    return 0;
#endif
}
