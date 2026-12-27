// The watcher thread: everything that is slow. The game thread never waits for it.
#include "box.h"
#include "text.h"
#include <psapi.h>
#include <shlobj.h>

static const DWORD HANG_MS = 5000, MEASURE_MS = 60000, KEEP_DAYS = 30;
static const DWORD NEVER = 0xFFFFFFFF;

static wchar_t g_data[MAX_PATH]; // LocalAppData\ghost-box: Documents may be synchronised with a cloud
static wchar_t g_dir[MAX_PATH]; // Documents\GTA San Andreas User Files\ghost-box
static HANDLE g_crash_ask, g_crash_done;
static DWORD g_self_thread;

// ---------- files ----------

// With a heading the text is appended, a new file starts with the heading.
static bool save(const wchar_t *path, const char *text, size_t n, const char *heading) {
    bool append = heading != NULL;
    HANDLE f = CreateFileW(path, append ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ, NULL,
                           append ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD done = 0;
    bool ok = true;
    if (append && GetFileSize(f, NULL) == 0) ok = WriteFile(f, heading, (DWORD)strlen(heading), &done, NULL);
    ok = ok && WriteFile(f, text, (DWORD)n, &done, NULL) && done == n;
    CloseHandle(f);
    return ok;
}

// <dir>\2026-12-26\18-41-12-hang.txt
static void report_path(const Clock *c, const wchar_t *kind, wchar_t *path, int cap) {
    _snwprintf(path, cap, L"%ls\\%04d-%02d-%02d", g_dir, c->y, c->mo, c->d);
    path[cap - 1] = 0;
    CreateDirectoryW(path, NULL);
    int n = lstrlenW(path);
    _snwprintf(path + n, cap - n, L"\\%02d-%02d-%02d-%ls", c->h, c->mi, c->s, kind);
    n = lstrlenW(path);
    _snwprintf(path + n, cap - n, L".%ls", lstrcmpW(kind, L"timeline") && lstrcmpW(kind, L"objects") ? L"txt" : L"csv");
    path[cap - 1] = 0;
}

static char g_text[128 * 1024];
static Out begin() {
    g_text[0] = 0;
    return Out{ g_text, sizeof g_text, 0 };
}
static bool save_report(const Out *o, const Clock *c, const wchar_t *kind) {
    wchar_t path[MAX_PATH * 2];
    report_path(c, kind, path, MAX_PATH * 2);
    return save(path, o->p, o->n, NULL);
}

static void save_session(const Recorder *r) {
    if (r->frames < 100) return;
    Out o = begin();
    session_text(&o, r);
    save_report(&o, &r->start, L"session");
}

static bool save_crash(const Recorder *r, const Exception *e, bool later) {
    Out o = begin();
    crash_text(&o, r, e, later);
    Clock c = clock_at(r, e->t);
    return save_report(&o, &c, L"crash");
}

static bool save_hang(const Recorder *r, bool over, bool died) {
    Out o = begin();
    hang_text(&o, r, over, died);
    Clock c = clock_at(r, r->hang_t);
    return save_report(&o, &c, L"hang");
}

// The previous launch, read from its recorder file.
static void explain(Recorder *r) {
    r->hang_n = r->hang_n > 4 ? 4 : r->hang_n;
    log_line("previous game: %lu frames, normal exit %d, quit flag %lu, asked to close %d, Enter or Alt+F4 %d", r->frames,
             r->state == ST_CLEAN, r->quitting, r->close_t && r->now - r->close_t < 15000, said_bye(r));
    save_session(r);
    if (r->state != ST_RUNNING || (r->reported & REP_CRASH)) return;
    if (closing(r)) return; // whatever happened while closing, the player had asked for it
    const Exception *e = last_exception(r);
    if (e && r->now <= e->t + 10000) { save_crash(r, e, true); return; }
    if (r->reported & REP_HANG) { save_hang(r, false, true); return; } // hung and never came back
    if (r->frames < 100 || said_bye(r)) return; // closed while loading, or by a command in the chat
    Out o = begin();
    exit_text(&o, r);
    Clock c = clock_at(r, r->now);
    save_report(&o, &c, L"exit");
}

static bool two(const wchar_t *s) { return iswdigit(s[0]) && iswdigit(s[1]); }

// Deletes only what the plugin itself has written: dated folders, reports by name.
static void clean_old() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER lim;
    lim.LowPart = ft.dwLowDateTime;
    lim.HighPart = ft.dwHighDateTime;
    lim.QuadPart -= (ULONGLONG)KEEP_DAYS * 24 * 3600 * 10000000ull;
    wchar_t p[MAX_PATH * 2];
    _snwprintf(p, MAX_PATH * 2, L"%ls\\*", g_dir);
    WIN32_FIND_DATAW d, f;
    HANDLE h = FindFirstFileW(p, &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const wchar_t *n = d.cFileName;
        if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            lstrlenW(n) != 10 || !two(n) || !two(n + 2) || n[4] != '-' || !two(n + 5) || n[7] != '-' || !two(n + 8))
            continue;
        static const wchar_t *const kinds[] = { L"session", L"hang", L"crash", L"exit", L"timeline", L"objects" };
        bool deleted = false;
        for (const wchar_t *k : kinds) {
            _snwprintf(p, MAX_PATH * 2, L"%ls\\%ls\\*-%ls.*", g_dir, n, k);
            HANDLE g = FindFirstFileW(p, &f);
            if (g == INVALID_HANDLE_VALUE) continue;
            do {
                ULARGE_INTEGER t;
                t.LowPart = f.ftLastWriteTime.dwLowDateTime;
                t.HighPart = f.ftLastWriteTime.dwHighDateTime;
                const wchar_t *x = f.cFileName; // exactly 18-41-12-<kind>.txt
                if (t.QuadPart >= lim.QuadPart || lstrlenW(x) != 13 + lstrlenW(k) || !two(x) || x[2] != '-' || !two(x + 3) ||
                    x[5] != '-' || !two(x + 6) || x[8] != '-') continue;
                _snwprintf(p, MAX_PATH * 2, L"%ls\\%ls\\%ls", g_dir, n, f.cFileName);
                if (DeleteFileW(p)) deleted = true;
            } while (FindNextFileW(g, &f));
            FindClose(g);
        }
        if (deleted) {
            _snwprintf(p, MAX_PATH * 2, L"%ls\\%ls", g_dir, n);
            RemoveDirectoryW(p); // fails if anything else is inside, as it should
        }
    } while (FindNextFileW(h, &d));
    FindClose(h);
}

// ---------- recorder file ----------

static Recorder *open_recorder() {
    for (int i = 1; i <= 3; i++) { // a second game at the same time gets its own file
        wchar_t p[MAX_PATH * 2];
        if (i == 1) _snwprintf(p, MAX_PATH * 2, L"%ls\\recorder.bin", g_data);
        else _snwprintf(p, MAX_PATH * 2, L"%ls\\recorder-%d.bin", g_data, i);
        HANDLE f = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) continue;
        bool same = GetFileSize(f, NULL) == sizeof(Recorder);
        HANDLE m = CreateFileMappingW(f, NULL, PAGE_READWRITE, 0, sizeof(Recorder), NULL);
        Recorder *r = m ? (Recorder *)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Recorder)) : NULL;
        if (!r) { log_line("recorder: %lu", GetLastError()); if (m) CloseHandle(m); CloseHandle(f); continue; }
        if (same && r->magic == MAGIC && r->size == sizeof(Recorder)) explain(r);
        memset(r, 0, sizeof *r); // the file handle stays open: it keeps other launches away
        SYSTEMTIME t;
        GetLocalTime(&t);
        DWORD now = now_ms();
        // Shift the start back to the moment now_ms() counts from.
        FILETIME ft;
        SystemTimeToFileTime(&t, &ft);
        ULARGE_INTEGER u;
        u.LowPart = ft.dwLowDateTime;
        u.HighPart = ft.dwHighDateTime;
        u.QuadPart -= (ULONGLONG)now * 10000;
        ft.dwLowDateTime = u.LowPart;
        ft.dwHighDateTime = u.HighPart;
        FileTimeToSystemTime(&ft, &t);
        r->start = Clock{ t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond };
        r->phase = PH_PAUSE;
        r->size = sizeof(Recorder);
        r->state = ST_RUNNING;
        r->magic = MAGIC;
        return r;
    }
    return NULL;
}

// ---------- modules and stacks ----------

static DWORD g_private_kb, g_files_kb, g_images_kb; // committed memory by kind, from the last scan_memory

static bool read_mem(DWORD a, void *out, SIZE_T n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (const void *)a, out, n, &got) && got == n;
}

// File version straight from the loaded image: asking Windows would take the loader lock.
static void read_version(DWORD base, char *out, size_t cap) {
    out[0] = 0;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS32 nt;
    if (!read_mem(base, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        !read_mem(base + dos.e_lfanew, &nt, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE) return;
    IMAGE_DATA_DIRECTORY dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE];
    if (!dir.VirtualAddress || dir.Size > 64 * 1024 * 1024) return;
    static DWORD page[1024 + 16];
    for (DWORD at = 0; at < dir.Size; at += 4096) {
        memset(page, 0, sizeof page);
        if (!read_mem(base + dir.VirtualAddress + at, page, 4096)) break;
        read_mem(base + dir.VirtualAddress + at + 4096, page + 1024, 64); // the structure may cross the page
        for (int i = 0; i < 1024; i++)
            if (page[i] == 0xFEEF04BD && page[i + 1] == 0x00010000) {
                snprintf(out, cap, "%d.%d.%d.%d", HIWORD(page[i + 2]), LOWORD(page[i + 2]), HIWORD(page[i + 3]),
                         LOWORD(page[i + 3]));
                return;
            }
    }
}

static void add_module(Recorder *r, DWORD base, DWORD size) {
    int slot = -1;
    uint32_t n = r->modules;
    for (uint32_t i = 0; i < n; i++) {
        if (r->mod[i].size && r->mod[i].base == base) return;
        if (!r->mod[i].size && slot < 0) slot = i;
    }
    wchar_t path[MAX_PATH];
    DWORD len = GetMappedFileNameW(GetCurrentProcess(), (void *)base, path, MAX_PATH); // needs no loader lock
    if (!len || (slot < 0 && n >= (uint32_t)MODULES)) return;
    if (slot < 0) slot = n;
    Module *m = &r->mod[slot];
    m->size = 0;
    const wchar_t *name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    if (!WideCharToMultiByte(CP_UTF8, 0, name, -1, m->name, sizeof m->name, NULL, NULL)) {
        m->name[sizeof m->name - 1] = 0; // too long: keep the beginning
    }
    CharLowerBuffW(path, len);
    m->system = wcsstr(path, L"\\windows\\") != NULL;
    m->ver[0] = 0;
    if (!m->system) read_version(base, m->ver, sizeof m->ver);
    m->base = base;
    m->size = size;
    if ((uint32_t)slot == n) r->modules = n + 1;
}

static void scan_memory(Recorder *r) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    DWORD a = (DWORD)si.lpMinimumApplicationAddress, end = (DWORD)si.lpMaximumApplicationAddress;
    DWORD used = 0, block = 0, image = 0, image_size = 0; // used in KB
    DWORD kb_private = 0, kb_files = 0, kb_images = 0;
    static bool seen[MODULES];
    memset(seen, 0, sizeof seen);
    for (;;) {
        MEMORY_BASIC_INFORMATION m;
        bool ok = a < end && VirtualQuery((void *)a, &m, sizeof m);
        DWORD owner = ok && m.State != MEM_FREE && m.Type == MEM_IMAGE ? (DWORD)m.AllocationBase : 0;
        if (image && owner != image) {
            add_module(r, image, image_size);
            for (uint32_t i = 0; i < r->modules; i++) if (r->mod[i].size && r->mod[i].base == image) seen[i] = true;
            image = 0;
        }
        if (!ok) break;
        if (owner && !image) { image = owner; image_size = 0; }
        if (owner) image_size += m.RegionSize;
        if (m.State == MEM_FREE) { if (m.RegionSize > block) block = m.RegionSize; }
        else used += m.RegionSize / 1024;
        if (m.State == MEM_COMMIT)
            (m.Type == MEM_PRIVATE ? kb_private : m.Type == MEM_MAPPED ? kb_files : kb_images) += m.RegionSize / 1024;
        DWORD next = (DWORD)m.BaseAddress + m.RegionSize;
        if (next <= a) break;
        a = next;
    }
    for (uint32_t i = 0; i < r->modules; i++) if (!seen[i]) r->mod[i].size = 0; // unloaded
    g_private_kb = kb_private;
    g_files_kb = kb_files;
    g_images_kb = kb_images;
    r->mem_used_mb = used / 1024;
    r->mem_total_mb = (end - (DWORD)si.lpMinimumApplicationAddress) / (1024 * 1024) + 1;
    r->mem_block_mb = block / (1024 * 1024);
}

static bool after_call(DWORD a) {
    BYTE b[7];
    if (!read_mem(a - 7, b, 7)) return false;
    if (b[2] == 0xE8) return true;                                        // call rel32
    if (b[5] == 0xFF && ((b[6] & 0xF8) == 0xD0 || (b[6] & 0xF8) == 0x10)) return true; // call reg / [reg]
    if (b[4] == 0xFF && ((b[5] & 0xF8) == 0x50 || b[5] == 0x14)) return true;          // call [reg+8]
    if (b[3] == 0xFF && b[4] == 0x54) return true;
    if (b[1] == 0xFF && (b[2] == 0x15 || (b[2] & 0xF8) == 0x90)) return true;          // call [mem]
    return b[0] == 0xFF && (b[1] == 0x94 || b[1] == 0x14);
}

// No frame pointers in most modules, so every stack value that follows a call instruction counts as a return address.
void trace_from(Recorder *r, const DWORD *stack, int count, DWORD eip, Trace *t) {
    t->eip = eip;
    t->n = 0;
    for (int i = 0; i < count && t->n < (uint32_t)TRACE; i++) {
        const Module *m = find_module(r, stack[i]);
        if (m && stack[i] - m->base >= 0x1000 && after_call(stack[i])) t->addr[t->n++] = stack[i];
    }
}

static HANDLE g_game_thread;

static bool sample(Recorder *r, Trace *t) {
    static DWORD copy[4096];
    CONTEXT c;
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (!g_game_thread || SuspendThread(g_game_thread) == (DWORD)-1) return false;
    // Between these two calls nothing may allocate or lock: the game thread may own that lock.
    int n = 0;
    bool ok = GetThreadContext(g_game_thread, &c);
    if (ok) {
        BYTE *sp = (BYTE *)(c.Esp & ~3u), *top = g_stack_base;
        if (sp < top && top - sp < 16 * 1024 * 1024) {
            n = (int)((top - sp) / 4);
            if (n > 4096) n = 4096;
            SIZE_T got; // takes no lock and does not fault if the stack pointer is broken
            if (!ReadProcessMemory(GetCurrentProcess(), sp, copy, n * 4, &got)) n = 0;
        }
    }
    ResumeThread(g_game_thread);
    if (ok) trace_from(r, copy, n, c.Eip, t);
    return ok;
}

// ---------- timeline ----------

static int pool_count(DWORD var) { // objects in a game pool: a byte per slot, the high bit means empty
    DWORD pool, head[3];
    static BYTE map[4096];
    if (!var || !read_mem(var, &pool, 4) || !read_mem(pool, head, sizeof head) || !head[2] || head[2] > sizeof map ||
        !read_mem(head[1], map, head[2])) return -1;
    int n = 0;
    for (DWORD i = 0; i < head[2]; i++) if (!(map[i] & 0x80)) n++;
    return n;
}

static int game_mb(DWORD var) {
    DWORD v;
    return var && read_mem(var, &v, 4) ? (int)(v >> 20) : -1;
}

static void player_at(int *x, int *y) {
    DWORD ped, matrix;
    float xy[2];
    if (g_sites.player && read_mem(g_sites.player, &ped, 4) && ped && read_mem(ped + 0x14, &matrix, 4) && matrix &&
        read_mem(matrix + 0x30, xy, 8) && xy[0] > -20000 && xy[0] < 20000 && xy[1] > -20000 && xy[1] < 20000) {
        *x = (int)xy[0];
        *y = (int)xy[1];
    }
}

static void save_objects(Recorder *r) {
    static Stats s;
    uint32_t now = now_ms();
    int x = 0, y = 0;
    compute(r, now > 1000 ? now - 1000 : 0, &s);
    player_at(&x, &y);
    Out o = begin();
    Clock c = clock_at(r, now);
    objects_text(&o, r, &c, &g_shot_data, &s, x, y);
    wchar_t p[MAX_PATH * 2];
    report_path(&r->start, L"objects", p, MAX_PATH * 2);
    save(p, o.p, o.n, OBJECTS_HEAD);
}

static void save_timeline(Recorder *r, DWORD from, int focus, const Tally *modules, const Tally *places) {
    Stats s;
    compute(r, from, &s);
    if (!s.frames) return;
    Around a = { focus, (int)(g_private_kb / 1024), (int)(g_files_kb / 1024), (int)(g_images_kb / 1024), (int)g_vram,
                 game_mb(g_sites.stream_used), game_mb(g_sites.stream_limit), g_load.cpu_game, g_load.cpu_helpers, g_load.cpu_rest,
                 g_load.gpu_game, g_load.gpu_helpers, g_load.gpu_rest, g_load.mhz, pool_count(g_sites.cars), pool_count(g_sites.peds), 0, 0 };
    player_at(&a.x, &a.y);
    Out o = begin();
    Clock c = clock_at(r, now_ms());
    timeline_text(&o, &c, &s, r, &a, modules, places);
    wchar_t p[MAX_PATH * 2];
    report_path(&r->start, L"timeline", p, MAX_PATH * 2);
    save(p, o.p, o.n, TIMELINE_HEAD);
}

// ---------- main loop ----------

static bool our_window() {
    DWORD pid = 0;
    HWND w = GetForegroundWindow();
    return w && GetWindowThreadProcessId(w, &pid) && pid == GetCurrentProcessId();
}

static bool pressed(int key, bool *held) { // with Ctrl, once per press
    bool down = (GetAsyncKeyState(key) & 0x8000) && (GetAsyncKeyState(VK_CONTROL) & 0x8000);
    bool hit = down && !*held;
    *held = down;
    return hit && our_window();
}

bool write_crash_now() {
    if (!g_crash_ask || GetCurrentThreadId() == g_self_thread) return false; // the next launch will explain it
    SetEvent(g_crash_ask);
    HANDLE h[2] = { g_crash_done, g_watcher }; // during exit the watcher may be gone already
    return WaitForMultipleObjects(2, h, FALSE, 5000) == WAIT_OBJECT_0;
}

static uint32_t pick_blame(const Recorder *r, const Trace *t, int n) { // the module seen most often
    uint32_t best = 0;
    int most = 0;
    for (int i = 0; i < n; i++) {
        uint32_t a = blame(r, &t[i]);
        const Module *m = find_module(r, a);
        int k = 0;
        for (int j = 0; j < n; j++) if (find_module(r, blame(r, &t[j])) == m) k++;
        if (k > most) { most = k; best = a; }
    }
    return best;
}

DWORD WINAPI watcher(void *) {
    g_self_thread = GetCurrentThreadId();
    typedef const Sites *(*TestFn)();
    TestFn test = (TestFn)GetProcAddress(GetModuleHandleW(NULL), "ghost_box_test");
    if (test) g_sites = *test();
    else if (*(const DWORD *)((BYTE *)GetModuleHandleW(NULL) + ((IMAGE_DOS_HEADER *)GetModuleHandleW(NULL))->e_lfanew + 8) != 0x427101CA ||
             GetModuleHandleW(NULL) != (HMODULE)0x400000) {
        log_line("this is not gta_sa.exe 1.0 US, nothing is measured");
        return 0;
    }
    hook_present(NULL); // early: hooks placed later wrap ours, so their work is not counted as waiting for the GPU

    wchar_t docs[MAX_PATH];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_PERSONAL, NULL, 0, docs))) { log_line("no Documents folder"); return 0; }
    _snwprintf(g_dir, MAX_PATH, L"%ls\\GTA San Andreas User Files\\ghost-box", docs);
    g_dir[MAX_PATH - 1] = 0;
    SHCreateDirectoryExW(NULL, g_dir, NULL);
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, docs))) { log_line("no LocalAppData folder"); return 0; }
    _snwprintf(g_data, MAX_PATH, L"%ls\\ghost-box", docs);
    g_data[MAX_PATH - 1] = 0;
    SHCreateDirectoryExW(NULL, g_data, NULL);
    clean_old();
    Recorder *r = open_recorder();
    if (!r) { log_line("cannot open recorder.bin, nothing is measured"); return 0; }
    scan_memory(r);
    g_crash_done = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_crash_ask = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_rec = r;
    crash_install();

    static Trace samples[8], regular;
    static Tally modules, places;
    DWORD next_regular = 0, row_from = 0, focus_yes = 0, focus_all = 0;
    int n_samples = 0, shots = 0;
    DWORD sample_frame = 0, next_sample = 0, frame_seen = 0, last_tick = now_ms();
    DWORD next_scan = 10000, next_save = 30000, next_keep = 1000, next_panel = 0, next_shot = 20000, sites_at = NEVER;
    DWORD measure_from = 0, status_until = 0;
    bool hooked = false, retried = false, saved_quit = false, focus = true, ignore_stall = false, shown = false;
    bool crash_guess = false, lost = false;
    LONG presents = 0, frame_presents = 0;
    DWORD alive = 0, guess_t = 0;
    bool panel_on = false, held11 = false, held12 = false, held10 = false, measuring = false, hanging = false;
    char status[128] = "";

    for (;;) {
        bool crash = WaitForSingleObject(g_crash_ask, 5) == WAIT_OBJECT_0;
        DWORD now = now_ms();
        r->now = now;
        if (crash) {
            const Exception *e = last_exception(r);
            if (e && save_crash(r, e, false)) r->reported |= REP_CRASH;
            save_session(r);
            SetEvent(g_crash_done);
            continue;
        }
        if (now - last_tick > 2000) ignore_stall = true; // the PC slept, or this thread itself was stopped
        last_tick = now;

        if (!hooked) { // after the other plugins have made their changes, so that they stay in the chain
            if (*g_sites.game_state == 9 && sites_at == NEVER) sites_at = now + 500;
            if (sites_at != NEVER && now >= sites_at) {
                hooked = true;
                scan_memory(r);
                log_line(hook_sites() ? "frame marks are in place" : "no frame marks: other code has replaced the frame loop");
            }
            continue;
        }
        if (g_main_thread && !g_game_thread) {
            g_game_thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, g_main_thread);
            r->in_game = 1;
            if (HANDLE h = CreateThread(NULL, 0, load_thread, NULL, 0, NULL)) CloseHandle(h);
            log_line("first frame, thread %lu", g_main_thread);
            if (!watch_close()) log_line("requests to close the window are not noticed: %lu", GetLastError());
        }
        if (!g_game_thread) continue;
        r->quitting = *g_sites.quit != 0;
        if (((GetAsyncKeyState(VK_RETURN) & 0x8000) || ((GetAsyncKeyState(VK_F4) & 0x8000) && (GetAsyncKeyState(VK_MENU) & 0x8000))) && our_window())
            r->bye_t = now;

        // Finished hitches first, while the samples still belong to them.
        HitchEvent e;
        while (pop_hitch(&e)) {
            if (e.frame == sample_frame && n_samples) e.h.blame = pick_blame(r, samples, n_samples);
            add_top(r, &e.h);
        }

        DWORD frame = g_frame_no, start = g_frame_start;
        now = now_ms();
        DWORD elapsed = now > start ? now - start : 0;
        if (frame != frame_seen) {
            if (hanging) {
                hanging = false;
                r->hang_ms = start > r->hang_t ? start - r->hang_t : 0;
                if (crash_guess && !r->fatal) { // it was a handled exception and a long pause after all
                    Clock c = clock_at(r, guess_t);
                    wchar_t p[MAX_PATH * 2];
                    report_path(&c, L"crash", p, MAX_PATH * 2);
                    DeleteFileW(p);
                    r->reported &= ~(uint32_t)REP_CRASH;
                }
                crash_guess = false;
                save_hang(r, true, false);
                r->reported &= ~(uint32_t)REP_HANG;
            }
            frame_seen = frame;
            ignore_stall = false;
            focus = true;
            n_samples = 0;
            sample_frame = frame;
            frame_presents = g_presents;
            next_sample = (DWORD)(g_typical * 2);
            if (next_sample < 15) next_sample = 15;
        }
        for (Exception &x : r->exc) if (x.count && !x.survived && r->last_frame > x.t + 500) x.survived = 1;
        LONG p = g_presents;
        if (p != presents) { presents = p; alive = now; } // the screen is being updated: not a hang
        if (!lost && p - frame_presents > 500) {
            lost = true;
            log_line("the game draws but our frame marks are silent: another plugin has replaced them");
        }
        // Leaving the window later than that is what people do when the game is already stuck.
        if (elapsed > 30 && elapsed < 1000 && focus && !hanging && !our_window()) { focus = false; r->unfocused = 1; }
        bool playing = *g_sites.game_state == 9 && !r->fatal && !closing(r);
        if (g_typical > 0 && focus && playing && n_samples < 8 && elapsed >= next_sample && elapsed < HANG_MS) {
            if (sample(r, &samples[n_samples]) && g_frame_no == frame) n_samples++;
            next_sample = elapsed + (elapsed / 4 > 8 ? elapsed / 4 : 8);
        }
        if (elapsed >= HANG_MS && now - alive >= HANG_MS && focus && playing && !ignore_stall && (hanging || !(r->reported & REP_CRASH))) {
            if (!hanging) {
                const Exception *x = last_exception(r);
                if (x && x->t >= start && x->thread == x->main_thread && save_crash(r, x, false)) {
                    crash_guess = true; // most likely an error window is open; if frames go on, this is taken back
                    guess_t = x->t;
                    r->reported |= REP_CRASH;
                    save_session(r);
                }
                hanging = true;
                r->hang_t = start;
                r->hang_n = 0;
                r->hang_phase = r->phase;
                r->reported |= REP_HANG;
                next_sample = elapsed;
            }
            if (hanging) {
                r->hang_ms = elapsed;
                if (r->hang_n < 4 && elapsed >= next_sample) {
                    if (sample(r, &r->hang[r->hang_n]) && g_frame_no == frame) r->hang_n++;
                    next_sample = elapsed + 250;
                    if (!crash_guess) save_hang(r, false, false);
                }
            }
        }
        if (elapsed > 1000) continue; // the rest may take locks the stopped game thread holds

        if (now >= next_keep) { next_keep = now + 1000; crash_keep(); }
        if (now >= next_regular && !hanging) { // ten times a second: what the game thread is busy with
            next_regular = now + 100;
            focus_all++;
            if (our_window()) focus_yes++;
            uint32_t ph = r->phase;
            if (playing && ph != PH_GPU && ph != PH_PAUSE && sample(r, &regular)) {
                uint32_t at = blame(r, &regular);
                const Module *m = find_module(r, at);
                modules.add(m ? m->base : 0);
                places.add(at & ~0xFFu);
            }
        }
        if (now >= next_scan) {
            next_scan = now + 10000;
            scan_memory(r);
            save_timeline(r, row_from, focus_all ? (int)(focus_yes * 100 / focus_all) : -1, &modules, &places);
            row_from = now;
            focus_yes = focus_all = 0;
            memset(&modules, 0, sizeof modules);
            memset(&places, 0, sizeof places);
            g_vram_ask = 1;
        }
        if (now >= next_save || (r->quitting && !saved_quit)) {
            next_save = now + 30000;
            saved_quit = r->quitting;
            save_session(r);
        }
        if (!retried && g_frame_no > 300 && !g_presents) { // ours was overwritten during start-up
            retried = true;
            log_line("Present is not called through our hook, trying again");
            hook_present(g_game_thread);
        }

        if (g_shot == SHOT_READY) {
            save_objects(r);
            g_shot = SHOT_IDLE;
        }
        // By itself when the frame waits for the video card, every 4 seconds: the player has time to look around.
        bool ask = pressed(VK_F10, &held10);
        if (now >= next_shot) {
            next_shot = now + 4000;
            Stats s;
            compute(r, now > 1000 ? now - 1000 : 0, &s);
            if (s.ph[PH_GPU] > 10 && playing && our_window() && shots < 100) { shots++; ask = true; }
        }
        if (ask && g_shot == SHOT_IDLE) g_shot = SHOT_ASKED;

        if (pressed(VK_F12, &held12)) { panel_on = !panel_on; next_panel = 0; }
        if (pressed(VK_F11, &held11) && !measuring) {
            measuring = true;
            measure_from = now;
            status_until = now + 2000;
            strcpy(status, "Замер: 60 секунд, играй как обычно");
            next_panel = 0;
        }
        if (measuring && now - measure_from >= MEASURE_MS) {
            measuring = false;
            Stats s;
            compute(r, measure_from, &s);
            Clock c = clock_at(r, now);
            Out o = begin();
            csv_text(&o, &c, &s);
            wchar_t p[MAX_PATH * 2];
            _snwprintf(p, MAX_PATH * 2, L"%ls\\measures.csv", g_dir);
            bool ok = s.frames && save(p, o.p, o.n, CSV_HEAD);
            if (ok) snprintf(status, sizeof status, "Замер записан: %d FPS, худший 1%%: %d FPS", (int)(s.fps + 0.5), (int)(s.low1_fps + 0.5));
            else strcpy(status, "Замер не записан: закрой measures.csv и повтори");
            status_until = now + 6000;
            next_panel = 0;
        }
        bool status_on = now < status_until;
        if (panel_on || status_on) {
            if (now >= next_panel) {
                next_panel = now + (g_screen_h ? 250 : 20);
                Stats s;
                if (panel_on) compute(r, now > 10000 ? now - 10000 : 0, &s);
                panel_build(panel_on ? &s : NULL, status_on ? status : "");
                shown = true;
            }
        } else if (shown) { shown = false; panel_hide(); }
    }
}
