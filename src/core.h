// Data and arithmetic with no Windows calls: shared by the plugin and the native unit test.
#pragma once
#include <stdint.h>
#include <string.h>

enum Phase { PH_LOGIC, PH_STREAM, PH_WORLD, PH_HUD, PH_OVERLAY, PH_GPU, PH_PAUSE, PH_COUNT };

static const float HITCH_MS = 33.0f;
static const int RING = 32768;      // more than 60 s at 500 FPS
static const int MODULES = 384;
static const int HITCHES = 20;
static const int EXCEPTIONS = 16;
static const int TRACE = 32;
static const int HIST = 1000;       // 0.5 ms buckets, the last one is open-ended

struct Frame {
    uint32_t t; // ms since the plugin started, at the end of the frame
    float ms;
    float ph[PH_COUNT];
};

struct Module {
    uint32_t base, size;
    char name[40];
    char ver[24];
    uint8_t system; // from the Windows folder
};

struct Trace { // addresses, resolved through the module table when the text is written
    uint32_t eip;
    uint32_t n;
    uint32_t addr[TRACE];
};

struct Hitch {
    uint32_t t;
    float ms;
    float ph[PH_COUNT];
    uint32_t blame; // most frequent address among the samples, 0 if there were none
};

struct Exception {
    uint32_t t, code, count, thread, main_thread;
    uint32_t access, target; // access violation: 0 read, 1 write, 8 execute
    uint32_t reg[8];         // eax ebx ecx edx esi edi ebp esp
    uint32_t phase;
    uint32_t survived;       // frames went on afterwards: the program handles this one itself
    Trace trace;
};

enum State { ST_RUNNING = 1, ST_CLEAN = 2 };
enum Reported { REP_CRASH = 1, REP_HANG = 2 };

struct Clock { uint16_t y, mo, d, h, mi, s; };

struct Recorder {
    uint32_t magic, size;
    uint32_t state, reported;
    Clock start;
    uint32_t now;          // heartbeat of the watcher thread
    uint32_t last_frame;   // end of the last finished frame
    uint32_t phase;        // phase of the current frame
    uint32_t in_game;      // the main loop is running
    uint32_t quitting;     // the player asked to quit
    uint32_t close_t;      // when the window was last asked to close (Alt+F4, the cross), 0 if never
    uint32_t bye_t;        // when Enter or Alt+F4 was last pressed: /q in SA-MP ends the process without a trace
    uint32_t unfocused;    // the window was inactive when last checked
    uint32_t mem_used_mb, mem_total_mb, mem_block_mb;
    // whole session
    uint32_t frames, hitches;
    double total_ms, ph_ms[PH_COUNT];
    uint32_t hist[HIST];
    Hitch top[HITCHES];
    // last minute
    volatile uint32_t head; // frames ever written
    Frame ring[RING];
    // modules
    volatile uint32_t modules;
    Module mod[MODULES];
    // exceptions
    volatile uint32_t exc_head;
    Exception exc[EXCEPTIONS];
    uint32_t fatal;          // 1 + index in exc of the exception nobody handled
    // current or last hang
    uint32_t hang_t, hang_ms, hang_n, hang_phase;
    Trace hang[4];
};
static const uint32_t MAGIC = 0x31584247; // GBX1

struct ShotItem { // everything drawn in one frame for one model, or by one place in the code
    int kind;     // 0 not an object, 1 building, 2 vehicle, 3 person, 4 object, 5 dummy
    uint32_t id;  // model, for kind 0 the address of the code
    uint32_t count, draws, prims, tex_w, tex_h, tex_levels;
    int pos[3];   // of the first one
    float ms;     // on the video card
};
struct Shot {
    static const int CAP = 1500;
    ShotItem item[CAP];
    int n;
    bool timed; // the video card has measured the time
    float total_ms;
};

struct Stats {
    uint32_t frames, hitches;
    double ms, fps, worst, low1_fps;
    double ph[PH_COUNT];
    Hitch last; // last hitch in the window
};

static inline bool is_hitch(float ms, float typical) { return ms > HITCH_MS && ms > typical * 2; }

// A lasting slowdown (a crowded street) becomes the new normal within about a second, single hitches barely count.
static inline float next_typical(float typical, float ms) {
    if (typical <= 0) return ms;
    return typical + ((ms < typical * 2 ? ms : typical * 2) - typical) * 0.05f;
}

static inline int hist_bucket(float ms) {
    int i = (int)(ms * 2);
    return i < 0 ? 0 : i >= HIST ? HIST - 1 : i;
}

// FPS over the slowest 1% of frames, from a histogram.
static inline double low1(const uint32_t *hist, uint32_t frames, double worst) {
    uint32_t want = frames / 100 ? frames / 100 : 1, got = 0;
    double sum = 0;
    for (int i = HIST - 1; i >= 0 && got < want && frames; i--) {
        uint32_t k = hist[i] < want - got ? hist[i] : want - got;
        double ms = i == HIST - 1 ? worst : (i + 0.5) / 2;
        sum += ms * k;
        got += k;
    }
    return sum > 0 ? 1000.0 * got / sum : 0;
}

// Frames that ended after `from`. Safe to call while the game thread keeps writing.
static inline void compute(const Recorder *r, uint32_t from, Stats *s) {
    static uint32_t hist[HIST]; // only the watcher thread calls this
    memset(hist, 0, sizeof hist);
    memset(s, 0, sizeof *s);
    uint32_t head = r->head, n = head < (uint32_t)RING - 64 ? head : (uint32_t)RING - 64;
    float typical = 0;
    for (uint32_t i = head - n; i != head; i++) {
        const Frame *f = &r->ring[i % RING];
        if (f->t <= from) continue;
        s->frames++;
        s->ms += f->ms;
        if (f->ms > s->worst) s->worst = f->ms;
        hist[hist_bucket(f->ms)]++;
        for (int p = 0; p < PH_COUNT; p++) s->ph[p] += f->ph[p];
        if (typical > 0 && is_hitch(f->ms, typical)) {
            s->hitches++;
            s->last.t = f->t;
            s->last.ms = f->ms;
            memcpy(s->last.ph, f->ph, sizeof f->ph);
        }
        typical = next_typical(typical, f->ms);
    }
    if (!s->frames) return;
    s->low1_fps = low1(hist, s->frames, s->worst);
    s->fps = 1000.0 * s->frames / s->ms;
    for (int p = 0; p < PH_COUNT; p++) s->ph[p] /= s->frames;
}

// The player has asked the game to go away. A request long ago was ignored by the game and explains nothing.
static inline bool closing(const Recorder *r) {
    return !r->fatal && (r->quitting || (r->close_t && r->now - r->close_t < 15000));
}

// Only decides whether a disappearance without any error or hang deserves a report.
static inline bool said_bye(const Recorder *r) { return r->bye_t && r->now - r->bye_t < 5000; }

// The exception after which the game never went on, or NULL.
static inline const Exception *last_exception(const Recorder *r) {
    if (r->fatal && r->fatal <= (uint32_t)EXCEPTIONS) return &r->exc[r->fatal - 1];
    const Exception *best = NULL;
    for (int i = 0; i < EXCEPTIONS; i++) {
        const Exception *e = &r->exc[i];
        if (e->count && !e->survived && r->last_frame <= e->t + 500 && (!best || e->t >= best->t)) best = e;
    }
    return best;
}

static inline int longest(const float *ph) {
    int b = 0;
    for (int p = 1; p < PH_COUNT; p++) if (ph[p] > ph[b]) b = p;
    return b;
}

// Keeps the 20 longest hitches; returns the slot or -1.
static inline int add_top(Recorder *r, const Hitch *h) {
    int low = 0;
    for (int i = 1; i < HITCHES; i++) if (r->top[i].ms < r->top[low].ms) low = i;
    if (r->top[low].ms >= h->ms) return -1;
    r->top[low] = *h;
    return low;
}

static inline const Module *find_module(const Recorder *r, uint32_t a) {
    uint32_t n = r->modules < (uint32_t)MODULES ? r->modules : (uint32_t)MODULES;
    for (uint32_t i = 0; i < n; i++) if (a - r->mod[i].base < r->mod[i].size) return &r->mod[i];
    return NULL;
}

static inline bool name_is(const Module *m, const char *s) {
    const char *a = m->name;
    for (; *a && *s; a++, s++) if ((*a | 32) != (*s | 32)) return false;
    return *a == *s;
}
static inline bool is_self(const Module *m) { return name_is(m, "ghost-box.asi"); }

// The address to blame: the place itself, or the first caller outside Windows if the place is a Windows module.
static inline uint32_t blame(const Recorder *r, const Trace *t) {
    const Module *m = find_module(r, t->eip);
    if (!m ? t->eip > 0xFFFF : !m->system && !is_self(m)) return t->eip;
    for (uint32_t i = 0; i < t->n && i < (uint32_t)TRACE; i++) {
        m = find_module(r, t->addr[i]);
        if (m && !m->system && !is_self(m)) return t->addr[i];
    }
    return t->eip;
}

// First module on the trace that is neither Windows, nor the game, nor this plugin.
static inline uint32_t third_party(const Recorder *r, const Trace *t) {
    for (int i = -1; i < (int)t->n && i < TRACE; i++) {
        uint32_t a = i < 0 ? t->eip : t->addr[i];
        const Module *m = find_module(r, a);
        if (m && !m->system && !is_self(m) && !name_is(m, "gta_sa.exe")) return a;
    }
    return 0;
}
