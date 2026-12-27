// What one frame costs the video card, object by object. For a single frame the drawing functions of the device and the
// Render slots of the game classes lead through here, then everything is put back.
#include "box.h"

volatile LONG g_shot; // SHOT_*
Shot g_shot_data;

static const int SPANS = 3000;
struct Span { int item; IDirect3DQuery9 *q; };
static Span g_span[SPANS + 1]; // a span lasts from its own time mark to the next one
static int g_spans;
static IDirect3DQuery9 *g_disjoint, *g_freq_q;
static IDirect3DDevice9 *g_dev;
static BYTE *g_entity;
static const void *g_last;
static int g_wait;

typedef HRESULT(WINAPI *DrawFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT);
typedef HRESULT(WINAPI *IndexedFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT(WINAPI *DrawUpFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, const void *, UINT);
typedef HRESULT(WINAPI *IndexedUpFn)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void *, D3DFORMAT, const void *, UINT);
typedef void(__fastcall *RenderFn)(BYTE *, int);

static void *g_draw_orig[4];
static void **g_draw_table;
static void *g_render_orig[32];

static bool put_slot(void **at, void *v) {
    DWORD old;
    if (!VirtualProtect(at, 4, PAGE_READWRITE, &old)) return false;
    InterlockedExchangePointer(at, v);
    VirtualProtect(at, 4, old, &old);
    return true;
}

// The first caller outside Direct3D and RenderWare: names what draws when it is not an object of the map.
static DWORD drawer() {
    const Recorder *r = g_rec;
    const DWORD *sp = (const DWORD *)__builtin_frame_address(0), *top = (const DWORD *)g_stack_base;
    for (int i = 0; i < 300 && sp + i < top; i++) {
        DWORD a = sp[i];
        if (a < 0x400000 || (a >= 0x7EB000 && a < 0x1600000)) continue;
        const Module *m = find_module(r, a);
        if (m && !m->system && !is_self(m) && a - m->base > 0x1000 && ((const BYTE *)a)[-5] == 0xE8) return a;
    }
    return 0;
}

static int find_item(int kind, DWORD id) {
    Shot &s = g_shot_data;
    for (int i = 0; i < s.n; i++) if (s.item[i].kind == kind && s.item[i].id == id) return i;
    if (s.n == Shot::CAP) return s.n - 1;
    ShotItem &x = s.item[s.n];
    memset(&x, 0, sizeof x);
    x.kind = kind;
    x.id = id;
    return s.n++;
}

static void before_draw(DWORD prims) {
    BYTE *e = g_entity;
    DWORD who = e ? 0 : drawer();
    const void *key = e ? (const void *)e : (const void *)(who | 1);
    Shot &s = g_shot_data;
    if (key != g_last || !g_spans) {
        g_last = key;
        int kind = e ? e[0x36] & 7 : 0;
        int item = find_item(kind, e ? *(WORD *)(e + 0x22) : who);
        ShotItem &x = s.item[item];
        x.count++;
        if (e && x.count == 1) {
            BYTE *m = *(BYTE **)(e + 0x14);
            const float *p = (const float *)(m ? m + 0x30 : e + 4);
            for (int i = 0; i < 3; i++) x.pos[i] = p[i] > -30000 && p[i] < 30000 ? (int)p[i] : 0;
        }
        if (g_spans < SPANS) {
            Span &n = g_span[g_spans];
            n.item = item;
            n.q = NULL;
            if (g_disjoint && SUCCEEDED(g_dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &n.q))) n.q->Issue(D3DISSUE_END);
            g_spans++;
        }
    }
    ShotItem &x = s.item[g_span[g_spans - 1].item];
    x.draws++;
    x.prims += prims;
    IDirect3DBaseTexture9 *t = NULL;
    if (SUCCEEDED(g_dev->GetTexture(0, &t)) && t) {
        D3DSURFACE_DESC d;
        if (t->GetType() == D3DRTYPE_TEXTURE && SUCCEEDED(((IDirect3DTexture9 *)t)->GetLevelDesc(0, &d)) && d.Width * d.Height > x.tex_w * x.tex_h) {
            x.tex_w = d.Width;
            x.tex_h = d.Height;
            x.tex_levels = t->GetLevelCount();
        }
        t->Release();
    }
}

static bool ours(IDirect3DDevice9 *d) { return d == g_dev && GetCurrentThreadId() == g_main_thread; }

static HRESULT WINAPI hk_draw(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT a, UINT n) {
    if (ours(d)) before_draw(n);
    return ((DrawFn)g_draw_orig[0])(d, t, a, n);
}
static HRESULT WINAPI hk_indexed(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, INT a, UINT b, UINT c, UINT e, UINT n) {
    if (ours(d)) before_draw(n);
    return ((IndexedFn)g_draw_orig[1])(d, t, a, b, c, e, n);
}
static HRESULT WINAPI hk_draw_up(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT n, const void *v, UINT st) {
    if (ours(d)) before_draw(n);
    return ((DrawUpFn)g_draw_orig[2])(d, t, n, v, st);
}
static HRESULT WINAPI hk_indexed_up(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT a, UINT b, UINT n, const void *i, D3DFORMAT f, const void *v, UINT st) {
    if (ours(d)) before_draw(n);
    return ((IndexedUpFn)g_draw_orig[3])(d, t, a, b, n, i, f, v, st);
}
static void *const DRAW_HOOK[4] = { (void *)hk_draw, (void *)hk_indexed, (void *)hk_draw_up, (void *)hk_indexed_up };

static void __fastcall hk_render(BYTE *e, int) {
    void **slot = *(void ***)e + 18;
    void *orig = NULL;
    for (int i = 0; i < g_sites.renders; i++) if ((void **)g_sites.render[i] == slot) orig = g_render_orig[i];
    if (!orig) return;
    BYTE *before = g_entity;
    g_entity = e;
    ((RenderFn)orig)(e, 0);
    g_entity = before;
}

static void release_queries() {
    for (int i = 0; i <= SPANS; i++) if (g_span[i].q) { g_span[i].q->Release(); g_span[i].q = NULL; }
    if (g_disjoint) g_disjoint->Release();
    if (g_freq_q) g_freq_q->Release();
    g_disjoint = g_freq_q = NULL;
}

// Game thread, between two frames.
void shot_begin(IDirect3DDevice9 *dev) {
    g_dev = dev;
    g_spans = 0;
    g_entity = NULL;
    g_last = NULL;
    g_shot_data.n = 0;
    g_shot_data.timed = false;
    g_shot_data.total_ms = 0;
    if (SUCCEEDED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &g_disjoint)) && SUCCEEDED(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &g_freq_q)))
        g_disjoint->Issue(D3DISSUE_BEGIN);
    else release_queries();
    g_draw_table = *(void ***)dev + 81;
    for (int i = 0; i < 4; i++) { g_draw_orig[i] = g_draw_table[i]; put_slot(&g_draw_table[i], DRAW_HOOK[i]); }
    for (int i = 0; i < g_sites.renders; i++) {
        void **at = (void **)g_sites.render[i];
        g_render_orig[i] = *at;
        put_slot(at, (void *)hk_render);
    }
    g_shot = SHOT_FRAME;
}

// Game thread, the whole frame is drawn, Present comes next.
void shot_end() {
    for (int i = 0; i < 4; i++) if (g_draw_table[i] == DRAW_HOOK[i]) put_slot(&g_draw_table[i], g_draw_orig[i]);
    for (int i = 0; i < g_sites.renders; i++) put_slot((void **)g_sites.render[i], g_render_orig[i]);
    if (g_disjoint) {
        if (SUCCEEDED(g_dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &g_span[g_spans].q))) g_span[g_spans].q->Issue(D3DISSUE_END);
        g_freq_q->Issue(D3DISSUE_END);
        g_disjoint->Issue(D3DISSUE_END);
    }
    g_wait = 0;
    g_shot = SHOT_WAIT;
}

// Game thread, once per frame until the video card has answered. Never waits.
void shot_collect() {
    BOOL broken = TRUE;
    UINT64 freq = 0, a = 0, b = 0;
    if (g_disjoint) {
        HRESULT hr = g_disjoint->GetData(&broken, sizeof broken, D3DGETDATA_FLUSH);
        if (hr == S_OK && g_span[g_spans].q) hr = g_span[g_spans].q->GetData(&b, sizeof b, D3DGETDATA_FLUSH);
        if (hr == S_OK) hr = g_freq_q->GetData(&freq, sizeof freq, D3DGETDATA_FLUSH);
        if (hr == S_FALSE && ++g_wait < 60) return;
        bool ok = hr == S_OK && !broken && freq;
        double total = 0;
        for (int i = g_spans - 1; ok && i >= 0; i--) {
            if (!g_span[i].q || g_span[i].q->GetData(&a, sizeof a, 0) != S_OK || a > b) { ok = false; break; }
            double ms = (double)(b - a) * 1000.0 / (double)freq;
            g_shot_data.item[g_span[i].item].ms += (float)ms;
            total += ms;
            b = a;
        }
        g_shot_data.timed = ok;
        g_shot_data.total_ms = (float)total;
    }
    release_queries();
    g_shot = SHOT_READY;
}
