// Native test of the arithmetic and the report texts: g++ -std=c++17 test/core_test.cpp
#include "../src/text.h"
#include <math.h>
#include <stdlib.h>
static int bad;
#define CHECK(x) do { if (!(x)) { bad++; printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)
static Recorder r;
static char buf[65536];

static void frame(uint32_t t, float ms, int ph) {
    Frame f = {};
    f.t = t; f.ms = ms; f.ph[ph] = ms;
    r.ring[r.head % RING] = f;
    r.head = r.head + 1;
}
static bool starts(const char *s) { return !strncmp(buf, s, strlen(s)); }
static Out out() { buf[0] = 0; return Out{ buf, sizeof buf, 0 }; }

int main() {
    CHECK(!is_hitch(33, 5) && is_hitch(34, 10) && !is_hitch(50, 30));
    // 990 frames of 10 ms, 10 of 100 ms
    uint32_t t = 0;
    for (int i = 0; i < 1000; i++) { bool h = i % 100 == 99; t += h ? 100 : 10; frame(t, h ? 100 : 10, h ? PH_STREAM : PH_WORLD); }
    Stats s;
    compute(&r, 0, &s);
    CHECK(s.frames == 1000 && s.hitches == 10 && s.worst == 100);
    CHECK(fabs(s.fps - 1000000.0 / 10900) < 0.01 && fabs(s.low1_fps - 10) < 0.1);
    CHECK(fabs(s.ph[PH_WORLD] - 9.9) < 0.01 && fabs(s.ph[PH_STREAM] - 1) < 0.01);
    CHECK(longest(s.last.ph) == PH_STREAM);
    compute(&r, t, &s);
    CHECK(s.frames == 0 && s.fps == 0);
    compute(&r, t - 1000, &s);
    CHECK(s.frames > 80 && s.frames < 95);
    for (int i = 0; i < 2 * RING; i++) frame(++t, 1, PH_LOGIC); // wraps
    compute(&r, 0, &s);
    CHECK(s.frames == RING - 64);
    // a slow PC: 25 FPS all the time is not a hitch
    memset(&r, 0, sizeof r);
    for (int i = 0; i < 100; i++) frame(i * 40, 40, PH_WORLD);
    compute(&r, 0, &s);
    CHECK(s.hitches == 0);
    // a lasting slowdown stops counting as hitches
    memset(&r, 0, sizeof r);
    t = 0;
    for (int i = 0; i < 400; i++) { float ms = i < 100 ? 15 : 38; t += (uint32_t)ms; frame(t, ms, PH_WORLD); }
    Stats slow;
    compute(&r, 0, &slow);
    CHECK(slow.hitches > 0 && slow.hitches < 20);
    memset(&r, 0, sizeof r);
    r.last_frame = 1000;
    r.exc[0].count = 1; r.exc[0].t = 900;
    CHECK(last_exception(&r) == &r.exc[0]);
    r.exc[0].survived = 1;
    CHECK(!last_exception(&r));
    r.fatal = 1;
    CHECK(last_exception(&r) == &r.exc[0]);
    memset(&r, 0, sizeof r);
    CHECK(!said_bye(&r));
    r.bye_t = 1000; r.now = 1500;
    CHECK(said_bye(&r) && !closing(&r));
    r.now = 9000;
    CHECK(!said_bye(&r));
    memset(&r, 0, sizeof r);
    CHECK(!closing(&r));
    r.close_t = 1000; r.now = 2000;
    CHECK(closing(&r));
    r.now = 60000;
    CHECK(!closing(&r));
    r.quitting = 1;
    CHECK(closing(&r));
    r.fatal = 1;
    CHECK(!closing(&r));
    memset(&r, 0, sizeof r);

    for (int i = 0; i < 30; i++) { Hitch h = {}; h.ms = 40 + i; h.t = i; add_top(&r, &h); }
    for (int i = 0; i < HITCHES; i++) CHECK(r.top[i].ms >= 50);

    Module m[] = { { 0x400000, 0x1177000, "gta_sa.exe", "", 0 }, { 0x10000000, 0x10000, "ghost-box.asi", "", 0 },
                   { 0x20000000, 0x10000, "example.asi", "1.2", 0 }, { 0x70000000, 0x100000, "ntdll.dll", "", 1 } };
    memcpy(r.mod, m, sizeof m);
    r.modules = 4;
    r.start = { 2026, 12, 31, 23, 59, 50 };
    Clock c = clock_at(&r, 15000);
    CHECK(c.y == 2027 && c.mo == 1 && c.d == 1 && c.h == 0 && c.mi == 0 && c.s == 5);

    Exception e = {};
    e.code = 0xC0000005; e.access = 1; e.phase = PH_STREAM; e.t = 15000;
    e.trace.eip = 0x70000123; e.trace.n = 3;
    e.trace.addr[0] = 0x10000010; e.trace.addr[1] = 0x20000040; e.trace.addr[2] = 0x53E986;
    Out o = out();
    crash_text(&o, &r, &e, false);
    CHECK(starts("\xEF\xBB\xBF" "Игра вылетела, вероятно, в example.asi. Этап кадра: Подгрузка."));
    CHECK(strstr(buf, "example.asi+0x40") && strstr(buf, "запись по адресу"));
    e.trace.eip = 0x500000; e.trace.n = 2; // the game itself, a plugin further up
    o = out();
    crash_text(&o, &r, &e, false);
    CHECK(starts("\xEF\xBB\xBF" "Игра вылетела, вероятно, в gta_sa.exe.") && strstr(buf, "Ближайший сторонний модуль в цепочке вызовов: example.asi."));
    e.trace.eip = 0; e.trace.n = 2; // call through a null pointer: the caller is to blame
    CHECK(blame(&r, &e.trace) == 0x20000040);

    r.hang_n = 1; r.hang[0] = e.trace; r.hang_ms = 7300; r.hang_phase = PH_LOGIC;
    o = out(); hang_text(&o, &r, true, false);
    CHECK(starts("\xEF\xBB\xBF" "Игра зависла на 7,3 с, вероятно, в example.asi. Этап кадра: Логика."));
    o = out(); exit_text(&o, &r);
    CHECK(starts("\xEF\xBB\xBF" "Игра закрылась без сообщения об ошибке."));
    r.frames = 2; r.total_ms = 20; r.hist[20] = 2;
    o = out(); session_text(&o, &r);
    CHECK(starts("\xEF\xBB\xBF" "Средний FPS 100, в худшем 1% кадров 98, рывков 0."));
    o = out(); csv_text(&o, &c, &s);
    CHECK(!strncmp(buf, "01.01.2027;00:00:05;25,0;", 24));
    Tally by_mod = {}, by_place = {};
    for (int i = 0; i < 100; i++) { by_mod.add(i < 70 ? r.mod[0].base : 0); by_place.add(i < 70 ? r.mod[0].base + 0x100 : 0); }
    Around a = { 100, 900, 50, 300, 4000, 1200, 2048, 6, 2, 30, 70, 5, -1, 4200, 7, 9, 2500, -1700 };
    r.mem_used_mb = 3354; r.mem_block_mb = 335;
    o = out(); timeline_text(&o, &c, &s, &r, &a, &by_mod, &by_place);
    CHECK(!strncmp(buf, "00:00:05;25,0;", 14));
    CHECK(strstr(buf, ";100;3354;900;50;300;335;4000;1200;2048;6;2;30;70;5;;4200;7;9;2500;-1700;") && strstr(buf, " 70%, ? 30%;") && strstr(buf, "+0x100 70%"));
    int columns = 0, heads = 0;
    for (const char *q = buf; *q; q++) columns += *q == ';';
    for (const char *q = TIMELINE_HEAD; *q; q++) heads += *q == ';';
    CHECK(columns == heads);
    Out small = { buf, 40, 0 }; // never overruns
    session_text(&small, &r);
    CHECK(small.n == 39 && strlen(buf) == 39);
    puts(bad ? "FAILED" : "core ok");
    return bad != 0;
}
