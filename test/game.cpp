// A small "game" with the same frame layout as gta_sa.exe: game.exe <plugin[,plugin]> <scenario>
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
struct Sites { BYTE *timer, *process, *stream, *hud, *raster; void *timer_fn, *process_fn, *stream_fn, *hud_fn, *raster_fn; const int *state, *quit; DWORD timeline[5]; int renders; DWORD render[32]; };
typedef void (*Fn)(int);
static Fn burn, nap, crash, deep;
static int g_state = 7, g_quit, g_i, g_hooked, g_bad;
static const char *g_what;
static IDirect3DDevice9 *dev;
static int g_drawn;
// Looks like an object of the game: the table of functions first, Render at 0x48.
struct Entity { void **table; BYTE b[0x34]; };
static void __fastcall render(Entity *, int) {
    struct V { float x, y, z, w; DWORD c; } v[6] = { { 0, 0, 0, 1, 0xFF00FF00 }, { 50, 0, 0, 1, 0xFF00FF00 }, { 0, 50, 0, 1, 0xFF00FF00 } };
    memcpy(v + 3, v, sizeof(V) * 3);
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, v, sizeof(V));
    g_drawn++;
}
static void *g_table[32];
static Entity g_ent[2];
static void draw_world() {
    g_table[18] = g_table[18] ? g_table[18] : (void *)render;
    dev->BeginScene();
    for (Entity &e : g_ent) {
        e.table = g_table;
        *(float *)((BYTE *)&e + 4) = 5; *(float *)((BYTE *)&e + 8) = 6; *(float *)((BYTE *)&e + 12) = 7;
        *(WORD *)((BYTE *)&e + 0x22) = 777; ((BYTE *)&e)[0x36] = 1;
        ((void(__fastcall *)(Entity *, int))g_table[18])(&e, 0);
    }
    dev->EndScene();
}
static bool is(const char *s) { return !strcmp(g_what, s); }
extern "C" {
extern BYTE site_timer[], site_process[], site_stream[], site_hud[], site_raster[];
void idle(void *);
void process();
void *fn_raster(void *);
void fn_timer() {}
void fn_logic() {
    nap(4);
    if ((is("handled") || is("handledkill")) && g_i % 5 == 0) IsBadReadPtr((void *)0x10, 4);
    if (is("probehang") && g_i == 150) { IsBadReadPtr((void *)0x10, 4); nap(7000); }
    if (is("exitproc") && g_i == 300) ExitProcess(3);
    if (is("seh") && g_i == 300) { IsBadReadPtr((void *)0x20, 4); ExitProcess(3); } // an error box that ends the game
    if (is("unhook") && g_i == 150) *(INT32 *)(site_raster + 1) = (BYTE *)fn_raster - (site_raster + 5);
}
void fn_stream() {
    nap(2);
    if (g_i == 200 || g_i == 260) burn(120);
    if (is("hang") && g_i == 150) nap(7000);
    if (is("hangkill") && g_i == 150) nap(100000);
    if (is("crash") && g_i == 300) crash(0);
    if (is("overflow") && g_i == 300) deep(0);
}
void fn_world() { nap(6); draw_world(); }
void fn_hud() { nap(1); }
void my_hook() { g_hooked++; fn_hud(); } // another plugin's hook, placed before ghost-box
void *fn_raster(void *cam) {
    if (cam != (void *)0x1234) g_bad++;
    nap(3); // chat, windows
    dev->SetRenderState(D3DRS_ALPHAREF, 77);
    if (!(is("nopresent") && g_i < 380) && FAILED(dev->Present(0, 0, 0, 0))) g_bad++;
    DWORD v; dev->GetRenderState(D3DRS_ALPHAREF, &v); if (v != 77) g_bad++;
    return cam;
}
}
asm(".text\n.globl _process\n_process:\n .globl _site_stream\n_site_stream: call _fn_stream\n call _fn_logic\n ret\n"
    ".globl _idle\n_idle:\n .globl _site_timer\n_site_timer: call _fn_timer\n .globl _site_process\n_site_process: call _process\n call _fn_world\n"
    " .globl _site_hud\n_site_hud: call _fn_hud\n pushl 4(%esp)\n .globl _site_raster\n_site_raster: call _fn_raster\n addl $4,%esp\n ret\n");
extern "C" __declspec(dllexport) const Sites *ghost_box_test() {
    static Sites s = { site_timer, site_process, site_stream, site_hud, site_raster, (void *)fn_timer, (void *)process, (void *)fn_stream,
                       (void *)fn_hud, (void *)fn_raster, &g_state, &g_quit, {}, 1, { (DWORD)&g_table[18] } };
    return &s;
}
static void key(int k) {
    keybd_event(VK_CONTROL, 0, 0, 0); keybd_event(k, 0, 0, 0); 
}
static void unkey(int k) { keybd_event(k, 0, KEYEVENTF_KEYUP, 0); keybd_event(VK_CONTROL, 0, KEYEVENTF_KEYUP, 0); }
static void shoot(const char *file, int W, int H) { // back buffer as the plugin left it
    IDirect3DSurface9 *bb, *mem; D3DLOCKED_RECT lr;
    dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    dev->CreateOffscreenPlainSurface(W, H, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &mem, 0);
    if (SUCCEEDED(dev->GetRenderTargetData(bb, mem)) && SUCCEEDED(mem->LockRect(&lr, 0, D3DLOCK_READONLY))) {
        FILE *f = fopen(file, "wb"); fprintf(f, "P6 %d %d 255\n", W, H);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { BYTE *p = (BYTE *)lr.pBits + y * lr.Pitch + x * 4; BYTE c[3] = { p[2], p[1], p[0] }; fwrite(c, 1, 3, f); }
        fclose(f); mem->UnlockRect();
    }
    mem->Release(); bb->Release();
}
int main(int c, char **v) {
    setvbuf(stdout, 0, _IONBF, 0);
    g_what = v[2];
    int W = 1280, H = 720;
    timeBeginPeriod(1);
    HMODULE ex = LoadLibraryA("example.asi");
    burn = (Fn)GetProcAddress(ex, "burn"); nap = (Fn)GetProcAddress(ex, "nap");
    crash = (Fn)GetProcAddress(ex, "crash"); deep = (Fn)GetProcAddress(ex, "deep");
    for (char *p = strtok(v[1], ","); p; p = strtok(0, ",")) if (!LoadLibraryA(p)) printf("load %s failed %lu\n", p, GetLastError());
    WNDCLASSA wc = {}; wc.lpfnWndProc = DefWindowProcA; wc.lpszClassName = "T"; RegisterClassA(&wc);
    HWND w = CreateWindowA("T", "T", WS_POPUP | WS_VISIBLE, 0, 0, W, H, 0, 0, 0, 0);
    SetForegroundWindow(w);
    IDirect3D9 *d = Direct3DCreate9(D3D_SDK_VERSION);
    D3DPRESENT_PARAMETERS pp = {}; pp.Windowed = 1; pp.SwapEffect = D3DSWAPEFFECT_COPY; pp.hDeviceWindow = w;
    pp.BackBufferWidth = W; pp.BackBufferHeight = H; pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    HRESULT hr = d->CreateDevice(0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    if (FAILED(hr)) { printf("device %08lx\n", hr); return 1; }
    { DWORD o; VirtualProtect(site_hud, 5, PAGE_EXECUTE_READWRITE, &o); *(INT32 *)(site_hud + 1) = (BYTE *)my_hook - (site_hud + 5); }
    Sleep(2500);
    g_state = 9;
    int frames = is("measure") ? 3400 : is("unhook") ? 800 : 420, resets = 0;
    DWORD measure_end = 0;
    for (g_i = 0; g_i < frames || (measure_end && GetTickCount() < measure_end); g_i++) {
        MSG m; while (PeekMessageA(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
        dev->Clear(0, 0, D3DCLEAR_TARGET, 0xFF406080, 1, 0);
        dev->BeginScene(); dev->EndScene();
        idle((void *)0x1234);
        Sleep(2);
        if (is("measure") && g_i == 150) { key(VK_F11); measure_end = GetTickCount() + 63000; }
        if (g_i == 153) unkey(VK_F11);
        if (is("objects") && g_i == 230) key(VK_F10);
        if (g_i == 233) unkey(VK_F10);
        if (g_i == 170) key(VK_F12);
        if (g_i == 173) unkey(VK_F12);
        if (g_i == 290) shoot("panel.ppm", W, H);
        if (g_i == 310) { hr = dev->Reset(&pp); if (hr == D3D_OK) resets++; }
        if (!strncmp(g_what, "both", 4) && g_i == 350) { PostMessageA(w, WM_KEYDOWN, VK_F8, 1); PostMessageA(w, WM_KEYUP, VK_F8, 1); }
        if (is("slashq") && g_i == 395) keybd_event(VK_RETURN, 0, 0, 0);
        if (is("slashq") && g_i == 400) keybd_event(VK_RETURN, 0, KEYEVENTF_KEYUP, 0);
        if (is("slashq") && g_i == 410) TerminateProcess(GetCurrentProcess(), 0);
        if (is("altf4") && g_i == 400) PostMessageA(w, WM_SYSKEYDOWN, VK_F4, 1 << 29);
        if (is("altf4") && g_i == 403) TerminateProcess(GetCurrentProcess(), 3);
        if (is("close") && g_i == 400) { SendMessageA(w, WM_CLOSE, 0, 0); TerminateProcess(GetCurrentProcess(), 3); }
        if ((is("kill") || is("handledkill")) && g_i == 400) TerminateProcess(GetCurrentProcess(), 3);
    }
    printf("frames %d, resets %d/1, bad %d, other hook %d\n", g_i, resets, g_bad, g_hooked);
    if (g_table[18] != (void *)render || g_drawn != g_i * 2) printf("objects: not put back, drawn %d\n", g_drawn);
    g_quit = 1;
    Sleep(100);
    return 0;
}
