// ghost-box.asi: shows where every frame goes and writes reports about hitches, hangs and crashes. Read-only, no network.
#include "box.h"
#include <stdarg.h>
#include <stdio.h>

HMODULE g_self;
HANDLE g_watcher;
Recorder *volatile g_rec;
static LARGE_INTEGER g_t0, g_tf;

// gta_sa.exe 1.0 US
Sites g_sites = {
    (BYTE *)0x53E968, (BYTE *)0x53E981, (BYTE *)0x53BF0B, (BYTE *)0x53EB12, (BYTE *)0x53EC01,
    (void *)0x561B10, (void *)0x53BEE0, (void *)0x40E670, (void *)0x53E230, (void *)0x619440,
    (const int *)0xC8D4C0, (const int *)0xC17050,
    0xB74490, 0xB74494, 0x8E4CB4, 0x8A5A80, 0xB7CD98,
    23, { 0x858610, 0x863908, 0x863970, 0x8639F8, 0x863BE8, 0x866EC0, 0x86C1E0,                       // map, objects
          0x86C0F0, 0x86C168, 0x86C248, 0x86C3A0, 0x86D1B0,                                         // people
          0x871168, 0x871720, 0x871B30, 0x8716C8, 0x871990, 0x8721E8, 0x8713A8, 0x871570, 0x8723B8, // vehicles
          0x871C70, 0x871EC8 } };

DWORD now_ms() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (DWORD)((t.QuadPart - g_t0.QuadPart) * 1000 / g_tf.QuadPart);
}

void log_line(const char *fmt, ...) {
    static wchar_t path[MAX_PATH];
    static bool started;
    if (!path[0]) {
        GetModuleFileNameW(g_self, path, MAX_PATH);
        wchar_t *dot = wcsrchr(path, L'.');
        if (!dot || dot - path > MAX_PATH - 5) { path[0] = 0; return; }
        wchar_t old[MAX_PATH];
        lstrcpynW(old, path, MAX_PATH);
        wcscpy(dot, L".log");
        wcscpy(old + (dot - path), L".old");
        MoveFileExW(path, old, MOVEFILE_REPLACE_EXISTING); // the log of the previous game
    }
    FILE *f = _wfopen(path, started ? L"ab" : L"wb");
    if (!f) return;
    started = true;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "%02d:%02d:%02d ", t.wHour, t.wMinute, t.wSecond);
    va_list a;
    va_start(a, fmt);
    vfprintf(f, fmt, a);
    va_end(a);
    fputs("\r\n", f);
    fclose(f);
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = self;
        DisableThreadLibraryCalls(self);
        QueryPerformanceFrequency(&g_tf);
        QueryPerformanceCounter(&g_t0);
        g_watcher = CreateThread(NULL, 0, watcher, NULL, 0, NULL);
    } else if (reason == DLL_PROCESS_DETACH && g_rec) {
        g_rec->now = now_ms();
        // An error box may also end in a normal exit: then the next launch still has something to explain.
        if (!last_exception(g_rec) || closing(g_rec)) g_rec->state = ST_CLEAN;
    }
    return TRUE;
}
