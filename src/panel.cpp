// The panel: text and bars as plain rectangles, so nothing lives in video memory and Reset is not our concern.
// The watcher thread prepares the rectangles, the game thread only draws them.
#include "box.h"
#include "text.h"

static const int RECTS = 12000;
volatile int g_screen_h;
static Rect g_buf[2][RECTS];
static int g_count[2];
static volatile LONG g_front;    // buffer the game thread draws
static volatile LONG g_visible;
static SRWLOCK g_lock = SRWLOCK_INIT;

static const DWORD COLOR[PH_COUNT] = { 0xFF5B9BF0, 0xFFF0A040, 0xFF62C370, 0xFFB08CF0, 0xFFE86FA8, 0xFFE85A4F, 0xFF8A8F98 };

struct Canvas { Rect *r; int n; };
static void add(Canvas *c, int x, int y, int w, int h, DWORD color) {
    if (c->n < RECTS && w > 0 && h > 0) c->r[c->n++] = Rect{ (short)x, (short)y, (short)w, (short)h, color };
}

// Returns the width. GDI draws the text without smoothing, equal runs in neighbouring rows become one rectangle.
static int add_text(Canvas *c, const wchar_t *text, int x0, int y0, int scale, HFONT font, DWORD color) {
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ old_font = SelectObject(dc, font);
    RECT rc = {};
    DrawTextW(dc, text, -1, &rc, DT_CALCRECT | DT_NOPREFIX);
    int w = rc.right, h = rc.bottom;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    DWORD *px = NULL;
    HBITMAP bmp = w > 0 && h > 0 ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0) : NULL;
    if (bmp) {
        HGDIOBJ old_bmp = SelectObject(dc, bmp);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        DrawTextW(dc, text, -1, &rc, DT_NOPREFIX);
        GdiFlush();
        int prev = c->n; // rectangles that touch the previous row start here
        for (int y = 0; y < h; y++) {
            int row = c->n;
            for (int x = 0; x < w;) {
                if (!(px[y * w + x] & 0xFF00)) { x++; continue; }
                int e = x;
                while (e < w && (px[y * w + e] & 0xFF00)) e++;
                int rx = x0 + x * scale, ry = y0 + y * scale, rw = (e - x) * scale;
                bool merged = false;
                for (int i = prev; i < row && !merged; i++) {
                    Rect *q = &c->r[i];
                    if (q->x == rx && q->w == rw && q->y + q->h == ry) { q->h = (short)(q->h + scale); merged = true; }
                }
                if (!merged) add(c, rx, ry, rw, scale, color);
                x = e;
            }
            // Merged rectangles may be older than one row: keep a window of recent ones.
            if (c->n - prev > 400) prev = c->n - 400;
        }
        SelectObject(dc, old_bmp);
        DeleteObject(bmp);
    }
    SelectObject(dc, old_font);
    DeleteDC(dc);
    return w * scale;
}

static void widen(int *w, int x) { if (x > *w) *w = x; }

static void utf(const char *s, wchar_t *out, int cap) {
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap)) out[0] = 0;
}

void panel_build(const Stats *s, const char *status) {
    int sh = g_screen_h;
    if (sh <= 0) { InterlockedExchange(&g_visible, 1); return; } // the first draw reports the size
    int px = sh / 60 < 14 ? 14 : sh / 60, scale = px >= 28 ? 2 : 1;
    px /= scale;
    HFONT font = CreateFontW(-px, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, NONANTIALIASED_QUALITY,
                             FIXED_PITCH | FF_MODERN, L"Consolas");
    int u = px * scale, line = u * 13 / 10, pad = u * 2 / 3, m = sh / 45;
    int width = 0;
    LONG back = 1 - g_front;
    Canvas c = { g_buf[back], 0 };
    add(&c, m, m, 1, 1, 0xD0121418); // background, sized at the end
    int y = m + pad / 2;
    char b[512];
    wchar_t wide[512];
    Out o = { b, sizeof b, 0 };
    if (s) {
        put(&o, "%d FPS   кадр ", (int)(s->fps + 0.5));
        put_num(&o, s->frames ? s->ms / s->frames : 0);
        put(&o, " мс   худший ");
        put_num(&o, s->worst);
        put(&o, " мс");
        utf(b, wide, 512);
        widen(&width, add_text(&c, wide, m + pad, y, scale, font, 0xFFFFFFFF));
        y += line * 3 / 2;
        o.n = 0;
        double most = 0.001;
        for (int p = 0; p < PH_COUNT; p++) {
            if (s->ph[p] > most) most = s->ph[p];
            put_pad(&o, PHASE_NAME[p], 11);
            put_num(&o, s->ph[p], 6);
            put(&o, " мс\n");
        }
        utf(b, wide, 512);
        // One call for the whole column: its line height comes from the font, so the bars follow it.
        HDC dc = CreateCompatibleDC(NULL);
        HGDIOBJ of = SelectObject(dc, font);
        TEXTMETRICW tm;
        GetTextMetricsW(dc, &tm);
        SelectObject(dc, of);
        DeleteDC(dc);
        int lh = tm.tmHeight * scale, bar_x = m + pad + tm.tmAveCharWidth * scale * 22;
        int bar_w = tm.tmAveCharWidth * scale * 20;
        widen(&width, bar_x + bar_w - m - pad);
        widen(&width, add_text(&c, wide, m + pad, y, scale, font, 0xFFFFFFFF));
        for (int p = 0; p < PH_COUNT; p++)
            add(&c, bar_x, y + lh * p + lh / 5, (int)(bar_w * s->ph[p] / most), lh * 3 / 5, COLOR[p]);
        y += lh * PH_COUNT + line / 2;
        o.n = 0;
        if (s->hitches) {
            put(&o, "Рывков за 10 с: %u, последний ", (unsigned)s->hitches);
            put_num(&o, s->last.ms);
            put(&o, " мс, %s", PHASE_NAME[longest(s->last.ph)]);
        } else put(&o, "Рывков за 10 с: нет");
        utf(b, wide, 512);
        widen(&width, add_text(&c, wide, m + pad, y, scale, font, 0xFFD0D4DA));
        y += line;
    }
    if (status && *status) {
        utf(status, wide, 512);
        widen(&width, add_text(&c, wide, m + pad, y, scale, font, 0xFFFFD866));
        y += line;
    }
    c.r[0].w = (short)(width + pad * 2);
    c.r[0].h = (short)(y + pad / 2 - m);
    DeleteObject(font);
    AcquireSRWLockExclusive(&g_lock);
    g_count[back] = c.n;
    g_front = back;
    ReleaseSRWLockExclusive(&g_lock);
    InterlockedExchange(&g_visible, 1);
}

void panel_hide() { InterlockedExchange(&g_visible, 0); }

struct Vertex { float x, y, z, w; DWORD color; };

void panel_draw(IDirect3DDevice9 *dev) {
    if (!g_visible) return;
    IDirect3DSurface9 *bb = NULL, *rt = NULL, *ds = NULL;
    IDirect3DStateBlock9 *state = NULL;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    D3DSURFACE_DESC d;
    bb->GetDesc(&d);
    bool same = g_screen_h == (int)d.Height;
    g_screen_h = d.Height;
    if (!same || FAILED(dev->CreateStateBlock(D3DSBT_ALL, &state))) { bb->Release(); return; }
    dev->GetRenderTarget(0, &rt);
    dev->GetDepthStencilSurface(&ds);
    dev->SetDepthStencilSurface(NULL);
    dev->SetRenderTarget(0, bb);
    if (SUCCEEDED(dev->BeginScene())) {
        dev->SetVertexShader(NULL);
        dev->SetPixelShader(NULL);
        dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        dev->SetTexture(0, NULL);
        static const DWORD rs[][2] = {
            { D3DRS_ZENABLE, FALSE }, { D3DRS_CULLMODE, D3DCULL_NONE }, { D3DRS_FILLMODE, D3DFILL_SOLID },
            { D3DRS_LIGHTING, FALSE }, { D3DRS_FOGENABLE, FALSE }, { D3DRS_STENCILENABLE, FALSE },
            { D3DRS_SCISSORTESTENABLE, FALSE }, { D3DRS_ALPHATESTENABLE, FALSE }, { D3DRS_SRGBWRITEENABLE, FALSE },
            { D3DRS_COLORWRITEENABLE, 7 }, { D3DRS_ALPHABLENDENABLE, TRUE }, { D3DRS_SEPARATEALPHABLENDENABLE, FALSE },
            { D3DRS_BLENDOP, D3DBLENDOP_ADD }, { D3DRS_SRCBLEND, D3DBLEND_SRCALPHA },
            { D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA }, { D3DRS_SHADEMODE, D3DSHADE_FLAT } };
        for (auto &x : rs) dev->SetRenderState((D3DRENDERSTATETYPE)x[0], x[1]);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
        static Vertex v[6 * 1000];
        AcquireSRWLockExclusive(&g_lock);
        const Rect *r = g_buf[g_front];
        int n = g_count[g_front];
        // Top centre: the chat is on the left, the HUD on the right.
        int shift = n ? ((int)d.Width - r[0].w) / 2 - r[0].x : 0;
        for (int i = 0; i < n;) {
            int k = 0;
            for (; k < 1000 && i < n; k++, i++) {
                float x0 = r[i].x + shift - 0.5f, y0 = r[i].y - 0.5f, x1 = x0 + r[i].w, y1 = y0 + r[i].h;
                DWORD c = r[i].color;
                Vertex *q = v + k * 6;
                q[0] = { x0, y0, 0, 1, c }; q[1] = { x1, y0, 0, 1, c }; q[2] = { x0, y1, 0, 1, c };
                q[3] = { x0, y1, 0, 1, c }; q[4] = { x1, y0, 0, 1, c }; q[5] = { x1, y1, 0, 1, c };
            }
            dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, k * 2, v, sizeof(Vertex));
        }
        ReleaseSRWLockExclusive(&g_lock);
        dev->EndScene();
    }
    if (rt) { dev->SetRenderTarget(0, rt); rt->Release(); }
    dev->SetDepthStencilSurface(ds);
    if (ds) ds->Release();
    state->Apply();
    state->Release();
    bb->Release();
}
