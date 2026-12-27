#pragma once
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <d3d9.h>
#include "core.h"

// main.cpp
extern HMODULE g_self;
extern Recorder *volatile g_rec; // NULL until the watcher thread has opened the file
DWORD now_ms();                  // since the plugin was loaded
void log_line(const char *fmt, ...); // hits the disk, never call from the game thread

// Places in the game. The test program replaces them through its export "ghost_box_test".
struct Sites {
    BYTE *timer, *process, *stream, *hud, *raster;                               // call instructions
    void *timer_fn, *process_fn, *stream_fn, *hud_fn, *raster_fn;                // their original targets
    const int *game_state;
    const int *quit;
    // for the timeline only, 0 in the test program
    DWORD peds, cars, stream_used, stream_limit, player;
    int renders; // Render slots in the tables of the game classes
    DWORD render[32];
};
extern Sites g_sites;

// hooks.cpp
struct HitchEvent { DWORD frame; Hitch h; };
extern volatile DWORD g_main_thread;
extern volatile DWORD g_frame_no, g_frame_start; // current frame: number and start in ms, 0 when nothing runs yet
extern volatile float g_typical;
extern BYTE *volatile g_stack_base;
extern volatile LONG g_presents; // calls that went through our hook
bool hook_sites();
bool hook_present(HANDLE game_thread); // game_thread may be NULL before the game has started drawing
extern volatile LONG g_vram_ask;  // set to 1: the game thread stores the free texture memory in g_vram
extern volatile DWORD g_vram;     // MB
bool pop_hitch(HitchEvent *e);
bool watch_close(); // notice requests to close the window, some plugins then end the process at once

// objects.cpp: the cost of one frame, object by object
enum { SHOT_IDLE, SHOT_ASKED, SHOT_FRAME, SHOT_WAIT, SHOT_READY };
extern volatile LONG g_shot; // the watcher asks and reads, the game thread does the rest
extern Shot g_shot_data;     // belongs to the watcher only while SHOT_READY
void shot_begin(IDirect3DDevice9 *dev);
void shot_end();
void shot_collect();

// panel.cpp
struct Rect { short x, y, w, h; DWORD color; };
extern volatile int g_screen_h;
void panel_build(const Stats *s, const char *status); // s may be NULL: only the status line
void panel_hide();
void panel_draw(IDirect3DDevice9 *dev);

// watch.cpp
extern HANDLE g_watcher;
DWORD WINAPI watcher(void *);
void trace_from(Recorder *r, const DWORD *stack, int count, DWORD eip, Trace *t);
bool write_crash_now(); // called by the crashed thread: asks the watcher and waits

// load.cpp, percent of the whole processor or video card over the last 5 seconds, -1: unknown
struct Load { int cpu_game, cpu_helpers, cpu_rest, gpu_game, gpu_helpers, gpu_rest, mhz; };
extern volatile Load g_load;
DWORD WINAPI load_thread(void *);

// crash.cpp
void crash_install();
void crash_keep(); // stay in the chain if someone has replaced our filter
