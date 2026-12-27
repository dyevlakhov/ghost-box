// How busy the whole computer is: the game, its helper processes (the browser inside the server's client) and the rest.
// Only sums leave this file: no program names, no window titles. A thread of its own, because Windows may answer slowly.
#include "box.h"
#include <winternl.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <powrprof.h>
#include <stdio.h>

volatile Load g_load = { -1, -1, -1, -1, -1, -1, -1 };

struct ProcessInfo { // SYSTEM_PROCESS_INFORMATION for 32-bit programs, winternl.h hides most of it
    ULONG next, threads;
    BYTE reserved1[24];
    LARGE_INTEGER created, user, kernel;
    UNICODE_STRING name;
    LONG priority;
    DWORD pid, parent;
};
static_assert(offsetof(ProcessInfo, pid) == 0x44, "layout");

static const int FAMILY = 64;
static DWORD g_family[FAMILY]; // helpers, without the game itself
static int g_family_n;

static bool in_family(DWORD pid) {
    for (int i = 0; i < g_family_n; i++) if (g_family[i] == pid) return true;
    return false;
}

// Processor time used so far by the game and by its helpers, in 100 ns.
static bool process_times(ULONGLONG *game, ULONGLONG *helpers) {
    static BYTE *buf;
    static ULONG cap = 1024 * 1024;
    ULONG need = 0;
    for (;;) {
        if (!buf && !(buf = (BYTE *)VirtualAlloc(NULL, cap, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE))) return false;
        NTSTATUS st = NtQuerySystemInformation(SystemProcessInformation, buf, cap, &need);
        if (st >= 0) break;
        if ((DWORD)st != 0xC0000004 || cap >= 16 * 1024 * 1024) return false; // the buffer is too small
        VirtualFree(buf, 0, MEM_RELEASE);
        buf = NULL;
        cap *= 2;
    }
    DWORD self = GetCurrentProcessId();
    *game = *helpers = 0;
    g_family_n = 0;
    ULONGLONG born = 0;
    for (const BYTE *p = buf;; p += ((const ProcessInfo *)p)->next) {
        const ProcessInfo *x = (const ProcessInfo *)p;
        if (x->pid == self) { *game = x->user.QuadPart + x->kernel.QuadPart; born = x->created.QuadPart; }
        if (!x->next) break;
    }
    for (bool more = true; more;) { // children, then their children
        more = false;
        for (const BYTE *p = buf;; p += ((const ProcessInfo *)p)->next) {
            const ProcessInfo *x = (const ProcessInfo *)p;
            // Numbers are reused: a real child is younger than the game.
            if (x->pid && x->pid != self && (ULONGLONG)x->created.QuadPart >= born && g_family_n < FAMILY && !in_family(x->pid) &&
                (x->parent == self || in_family(x->parent))) {
                g_family[g_family_n++] = x->pid;
                *helpers += x->user.QuadPart + x->kernel.QuadPart;
                more = true;
            }
            if (!x->next) break;
        }
    }
    return *game != 0;
}

static ULONGLONG u64(const FILETIME &f) { return (ULONGLONG)f.dwHighDateTime << 32 | f.dwLowDateTime; }
static int clamp(double v) { return v < 0 ? 0 : v > 100 ? 100 : (int)(v + 0.5); }

static int processor_mhz() { // of the fastest core
    static struct { ULONG number, max, mhz, limit, idle_max, idle; } p[256];
    memset(p, 0, sizeof p);
    if (CallNtPowerInformation(ProcessorInformation, NULL, 0, p, sizeof p) < 0) return -1;
    ULONG best = 0;
    for (auto &x : p) if (x.mhz > best) best = x.mhz;
    return best ? (int)best : -1;
}

static void video_load(PDH_HCOUNTER counter) {
    static BYTE *buf;
    static DWORD cap;
    DWORD size = cap, n = 0;
    PDH_STATUS st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &n, (PDH_FMT_COUNTERVALUE_ITEM_W *)buf);
    if ((DWORD)st == PDH_MORE_DATA) {
        if (buf) VirtualFree(buf, 0, MEM_RELEASE);
        cap = size * 2;
        buf = (BYTE *)VirtualAlloc(NULL, cap, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!buf) { cap = 0; return; }
        size = cap;
        st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &n, (PDH_FMT_COUNTERVALUE_ITEM_W *)buf);
    }
    if (st != ERROR_SUCCESS || !buf) { g_load.gpu_game = g_load.gpu_helpers = g_load.gpu_rest = -1; return; }
    const PDH_FMT_COUNTERVALUE_ITEM_W *v = (const PDH_FMT_COUNTERVALUE_ITEM_W *)buf;
    double game = 0, helpers = 0, rest = 0;
    DWORD self = GetCurrentProcessId();
    for (DWORD i = 0; i < n; i++) {
        unsigned pid = 0;
        if (v[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && v[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
        if (swscanf(v[i].szName, L"pid_%u", &pid) != 1) continue;
        (pid == self ? game : in_family(pid) ? helpers : rest) += v[i].FmtValue.doubleValue;
    }
    g_load.gpu_game = clamp(game);
    g_load.gpu_helpers = clamp(helpers);
    g_load.gpu_rest = clamp(rest);
}

DWORD WINAPI load_thread(void *) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    PDH_HQUERY query = NULL;
    PDH_HCOUNTER video = NULL;
    if (PdhOpenQueryW(NULL, 0, &query) != ERROR_SUCCESS ||
        PdhAddEnglishCounterW(query, L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &video) != ERROR_SUCCESS) {
        video = NULL;
        log_line("no video card load in this Windows");
    }
    FILETIME idle, kernel, user;
    ULONGLONG was_all = 0, was_idle = 0, was_game = 0, was_helpers = 0;
    for (bool first = true;; first = false) {
        ULONGLONG game, helpers;
        bool ok = process_times(&game, &helpers) && GetSystemTimes(&idle, &kernel, &user);
        if (ok) {
            ULONGLONG all = u64(kernel) + u64(user), rest = u64(idle); // kernel time includes idle time
            if (!first && was_all && all > was_all) {
                double d = (double)(all - was_all) / 100;
                double g = (game - was_game) / d, h = helpers > was_helpers ? (helpers - was_helpers) / d : 0;
                g_load.cpu_game = clamp(g);
                g_load.cpu_helpers = clamp(h);
                g_load.cpu_rest = clamp(100 - (rest - was_idle) / d - g - h);
            }
            was_all = all; was_idle = rest; was_game = game; was_helpers = helpers;
        }
        g_load.mhz = processor_mhz();
        if (video && PdhCollectQueryData(query) == ERROR_SUCCESS && !first) video_load(video);
        Sleep(5000);
    }
}
