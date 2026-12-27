// Time marks on the game thread. Only call targets inside the frame are changed, whatever was there still runs.
#include "box.h"

volatile DWORD g_main_thread, g_frame_no, g_frame_start;
volatile float g_typical;
BYTE *volatile g_stack_base;
volatile LONG g_presents;

typedef void *(__cdecl *RasterFn)(void *);
typedef HRESULT(WINAPI *PresentFn)(IDirect3DDevice9 *, const RECT *, const RECT *, HWND, const RGNDATA *);
static PresentFn o_present;
static RasterFn o_raster;

extern "C" {
void *o_timer, *o_process, *o_stream, *o_hud;
void __cdecl on_logic();
void __cdecl on_stream();
void __cdecl on_world();
void __cdecl on_hud();
void stub_timer();
void stub_process();
void stub_stream();
void stub_hud();
}
// Registers and flags are kept: the call may already lead into someone else's hand-written hook.
#define MARK(fn) "pushal\n pushfl\n cld\n call _" #fn "\n popfl\n popal\n"
asm(".text\n"
    ".globl _stub_timer\n_stub_timer:\n" MARK(on_logic) "jmp *_o_timer\n"
    ".globl _stub_process\n_stub_process:\n call *_o_process\n" MARK(on_world) "ret\n"
    ".globl _stub_stream\n_stub_stream:\n" MARK(on_stream) "call *_o_stream\n" MARK(on_logic) "ret\n"
    ".globl _stub_hud\n_stub_hud:\n" MARK(on_hud) "jmp *_o_hud\n");

static LONGLONG g_freq, g_mark, g_frame_begin;
static float g_ph[PH_COUNT];
static int g_phase = PH_PAUSE;
static bool g_in_raster, g_frame_open;

static HitchEvent g_queue[64];
static volatile LONG g_q_head, g_q_tail;

static LONGLONG qpc() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static void mark(int next) {
    if (!g_frame_open) return;
    LONGLONG t = qpc();
    g_ph[g_phase] += (float)((t - g_mark) * 1000.0 / g_freq);
    g_mark = t;
    g_phase = next;
    Recorder *r = g_rec;
    if (r) r->phase = next;
}
void __cdecl on_logic() { mark(PH_LOGIC); }
void __cdecl on_stream() { mark(PH_STREAM); }
void __cdecl on_world() { mark(PH_WORLD); }
void __cdecl on_hud() { mark(PH_HUD); }

static IDirect3DDevice9 *g_present_dev;

static void end_frame() {
    LONGLONG t = qpc();
    DWORD now = now_ms();
    Recorder *r = g_rec;
    if (g_frame_open && r) {
        mark(PH_PAUSE);
        float ms = (float)((g_mark - g_frame_begin) * 1000.0 / g_freq);
        t = g_mark;
        // Alt+Tab and hangs (they have their own report) would spoil the averages.
        if (!r->unfocused && ms < 5000) {
            Frame *f = &r->ring[r->head % RING];
            f->t = now;
            f->ms = ms;
            memcpy(f->ph, g_ph, sizeof g_ph);
            r->head = r->head + 1;
            r->frames++;
            r->total_ms += ms;
            r->hist[hist_bucket(ms)]++;
            for (int p = 0; p < PH_COUNT; p++) r->ph_ms[p] += g_ph[p];
            float typical = g_typical;
            if (typical > 0 && is_hitch(ms, typical)) {
                r->hitches++;
                LONG h = g_q_head;
                if (h - g_q_tail < 64) {
                    HitchEvent *e = &g_queue[h % 64];
                    e->frame = g_frame_no;
                    e->h.t = now;
                    e->h.ms = ms;
                    e->h.blame = 0;
                    memcpy(e->h.ph, g_ph, sizeof g_ph);
                    InterlockedExchange(&g_q_head, h + 1);
                }
            }
            g_typical = next_typical(typical, ms);
        }
        r->unfocused = 0;
        r->last_frame = now;
        r->phase = PH_PAUSE;
    }
    memset(g_ph, 0, sizeof g_ph);
    g_phase = PH_PAUSE;
    g_mark = g_frame_begin = t;
    g_frame_start = now ? now : 1;
    g_frame_no = g_frame_no + 1;
    g_frame_open = true;
    if (g_shot == SHOT_ASKED && g_present_dev && r) {
        r->unfocused = 1; // the measured frame is slow, keep it out of the averages
        shot_begin(g_present_dev);
    }
}

bool pop_hitch(HitchEvent *e) {
    LONG t = g_q_tail;
    if (t == g_q_head) return false;
    *e = g_queue[t % 64];
    InterlockedExchange(&g_q_tail, t + 1);
    return true;
}

static void *__cdecl hk_raster(void *camera) {
    if (!g_main_thread) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_freq = f.QuadPart;
        g_stack_base = (BYTE *)((NT_TIB *)NtCurrentTeb())->StackBase;
        ULONG keep = 32 * 1024; // room for the crash handler after a stack overflow
        SetThreadStackGuarantee(&keep);
        g_main_thread = GetCurrentThreadId();
    }
    mark(PH_OVERLAY);
    g_in_raster = true;
    void *ret = o_raster(camera);
    g_in_raster = false;
    end_frame();
    return ret;
}

volatile LONG g_vram_ask;
volatile DWORD g_vram;

static HRESULT WINAPI hk_present(IDirect3DDevice9 *dev, const RECT *s, const RECT *d, HWND w, const RGNDATA *rgn) {
    InterlockedIncrement(&g_presents);
    if (!g_in_raster || GetCurrentThreadId() != g_main_thread) return o_present(dev, s, d, w, rgn);
    if (g_vram_ask) { g_vram = dev->GetAvailableTextureMem() >> 20; g_vram_ask = 0; }
    g_present_dev = dev;
    if (g_shot == SHOT_WAIT) shot_collect();
    panel_draw(dev);
    if (g_shot == SHOT_FRAME) shot_end();
    mark(PH_GPU);
    HRESULT hr = o_present(dev, s, d, w, rgn);
    mark(PH_OVERLAY);
    return hr;
}

// ---------- installation (watcher thread) ----------

static bool readable(const void *p, size_t n) {
    MEMORY_BASIC_INFORMATION m;
    return VirtualQuery(p, &m, sizeof m) && m.State == MEM_COMMIT && !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
           (BYTE *)p + n <= (BYTE *)m.BaseAddress + m.RegionSize;
}

static bool patch_call(const char *name, BYTE *at, void *expected, void *hook, void **orig) {
    if (!readable(at, 5) || at[0] != 0xE8) {
        log_line("%s: not a call, not measured", name);
        return false;
    }
    void *target = at + 5 + *(INT32 *)(at + 1);
    if (target != expected) log_line("%s: already redirected to %p, kept in the chain", name, target);
    *orig = target;
    DWORD old;
    if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old)) {
        log_line("%s: VirtualProtect failed %lu", name, GetLastError());
        return false;
    }
    // Only the operand changes, in one locked write: the game thread sees the old call or the new one.
    InterlockedExchange((LONG volatile *)(at + 1), (LONG)((BYTE *)hook - (at + 5)));
    VirtualProtect(at, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
    return true;
}

bool hook_sites() {
    const Sites &s = g_sites;
    patch_call("CTimer::Update", s.timer, s.timer_fn, (void *)stub_timer, &o_timer);
    patch_call("CGame::Process", s.process, s.process_fn, (void *)stub_process, &o_process);
    patch_call("CStreaming::Update", s.stream, s.stream_fn, (void *)stub_stream, &o_stream);
    patch_call("Render2dStuff", s.hud, s.hud_fn, (void *)stub_hud, &o_hud);
    return patch_call("RsCameraShowRaster", s.raster, s.raster_fn, (void *)hk_raster, (void **)&o_raster);
}

// Hook at function entry: the standard system DLL prologue or a jmp placed by another plugin (ghost-shot does the same).
static bool hook_code(BYTE *t, void *hook, void **orig, HANDLE game_thread) {
    static const BYTE prologue[5] = { 0x8B, 0xFF, 0x55, 0x8B, 0xEC };
    BYTE *tr = (BYTE *)VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tr) return false;
    void *before = *orig;
    bool ok = false;
    for (int attempt = 0; attempt < 100 && !ok; attempt++) {
        // The page stays writable: restoring it could pull it from under another plugin that is patching right now.
        DWORD old;
        if (!VirtualProtect(t, 8, PAGE_EXECUTE_READWRITE, &old)) break;
        LONG64 was, now;
        memcpy(&was, t, 8);
        const BYTE *b = (const BYTE *)&was;
        BYTE *from = tr, *dest = t + 5;
        if (b[0] == 0xE9) dest = t + 5 + *(const INT32 *)(b + 1);
        else if (!memcmp(b, prologue, 5)) { memcpy(tr, b, 5); from += 5; }
        else break;
        if (dest == (BYTE *)hook) break; // already ours, a second time would be an endless loop
        from[0] = 0xE9;
        *(INT32 *)(from + 1) = (INT32)(dest - (from + 5));
        *orig = tr;
        now = was;
        ((BYTE *)&now)[0] = 0xE9;
        INT32 rel = (INT32)((BYTE *)hook - (t + 5));
        memcpy((BYTE *)&now + 1, &rel, 4);
        bool inside = false;
        if (game_thread && SuspendThread(game_thread) != (DWORD)-1) { // not in the middle of the bytes being replaced
            CONTEXT c;
            c.ContextFlags = CONTEXT_CONTROL;
            inside = !GetThreadContext(game_thread, &c) || (c.Eip > (DWORD)t && c.Eip < (DWORD)t + 5);
            if (!inside) ok = InterlockedCompareExchange64((LONG64 volatile *)t, now, was) == was;
            ResumeThread(game_thread);
        } else ok = InterlockedCompareExchange64((LONG64 volatile *)t, now, was) == was;
        if (!ok) Sleep(1);
    }
    if (!ok) *orig = before; // the trampoline is left alone, it is 16 bytes and may never have been used
    FlushInstructionCache(GetCurrentProcess(), t, 8);
    return ok;
}

// ghost-shot patches the same bytes at start-up and restores the page protection: let it finish first.
static void wait_for_ghost_shot(const BYTE *present) {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(g_self, p, MAX_PATH);
    p[MAX_PATH - 1] = 0;
    wchar_t *name = wcsrchr(p, L'\\');
    if (!name || name - p > MAX_PATH - 20) return;
    wcscpy(name + 1, L"ghost-shot.asi");
    if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) return;
    for (int i = 0; i < 300 && *(const volatile BYTE *)present != 0xE9; i++) Sleep(10);
    Sleep(50);
}

bool hook_present(HANDLE game_thread) {
    typedef IDirect3D9 *(WINAPI *CreateFn)(UINT);
    HMODULE lib = LoadLibraryW(L"d3d9.dll");
    CreateFn create = lib ? (CreateFn)GetProcAddress(lib, "Direct3DCreate9") : NULL;
    IDirect3D9 *d3d = create ? create(D3D_SDK_VERSION) : NULL;
    if (!d3d) { log_line("Direct3D 9 unavailable"); return false; }
    HWND w = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 8, 8, NULL, NULL, g_self, NULL);
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = w;
    pp.BackBufferWidth = pp.BackBufferHeight = 8;
    IDirect3DDevice9 *dev = NULL;
    const DWORD flags = D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE;
    HRESULT hr = d3d->CreateDevice(0, D3DDEVTYPE_NULLREF, w, flags, &pp, &dev);
    if (FAILED(hr)) hr = d3d->CreateDevice(0, D3DDEVTYPE_HAL, w, flags, &pp, &dev);
    bool ok = false;
    if (SUCCEEDED(hr)) {
        BYTE *present = (BYTE *)(*(void ***)dev)[17];
        BYTE b[5];
        memcpy(b, present, 5);
        dev->Release();
        if (!game_thread) wait_for_ghost_shot(present);
        ok = hook_code(present, (void *)hk_present, (void **)&o_present, game_thread);
        log_line("Present %s, first bytes %02X %02X %02X %02X %02X", ok ? "hooked" : "NOT hooked", b[0], b[1], b[2],
                 b[3], b[4]);
    } else log_line("probe device failed: %08lx", (unsigned long)hr);
    d3d->Release();
    DestroyWindow(w);
    return ok;
}

static void asked_to_close(UINT msg, WPARAM w) {
    if (msg == WM_CLOSE || msg == WM_QUIT || (msg == WM_SYSCOMMAND && (w & 0xFFF0) == SC_CLOSE) || (msg == WM_SYSKEYDOWN && w == VK_F4))
        if (g_rec) g_rec->close_t = now_ms();
}
static LRESULT CALLBACK on_posted(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION && w == PM_REMOVE) asked_to_close(((const MSG *)l)->message, ((const MSG *)l)->wParam);
    return CallNextHookEx(NULL, code, w, l);
}
static LRESULT CALLBACK on_sent(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION) asked_to_close(((const CWPSTRUCT *)l)->message, ((const CWPSTRUCT *)l)->wParam);
    return CallNextHookEx(NULL, code, w, l);
}
bool watch_close() {
    bool a = SetWindowsHookExW(WH_GETMESSAGE, on_posted, NULL, g_main_thread) != NULL;
    bool b = SetWindowsHookExW(WH_CALLWNDPROC, on_sent, NULL, g_main_thread) != NULL;
    return a && b;
}
