// Report texts (UTF-8, Russian). No heap and no %f: this also runs next to a crashed thread.
#pragma once
#include "core.h"
#include <stdarg.h>
#include <stdio.h>

static const char *const PHASE_NAME[PH_COUNT] = {
    "Логика", "Подгрузка", "Мир", "HUD", "Чат и окна", "Видеокарта", "Пауза" };

struct Out {
    char *p;
    size_t cap, n;
};

static inline void put(Out *o, const char *fmt, ...) {
    if (o->n + 1 >= o->cap) return;
    va_list a;
    va_start(a, fmt);
    int k = vsnprintf(o->p + o->n, o->cap - o->n, fmt, a);
    va_end(a);
    if (k < 0 || (size_t)k >= o->cap - o->n) o->n = o->cap - 1;
    else o->n += k;
    o->p[o->n] = 0;
}

static inline void put_num(Out *o, double v, int width = 0) { // 12,3
    int x = (int)(v * 10 + 0.5);
    char b[24];
    snprintf(b, sizeof b, "%d,%d", x / 10, x % 10);
    put(o, "%*s", width, b);
}

static inline int utf8_len(const char *s) {
    int n = 0;
    for (; *s; s++) if ((*s & 0xC0) != 0x80) n++;
    return n;
}
static inline void put_pad(Out *o, const char *s, int width) {
    put(o, "%s", s);
    for (int i = utf8_len(s); i < width; i++) put(o, " ");
}

static inline Clock clock_at(const Recorder *r, uint32_t t) {
    static const uint8_t dm[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    Clock c = r->start;
    uint32_t s = c.h * 3600u + c.mi * 60u + c.s + t / 1000;
    for (; s >= 86400; s -= 86400) {
        int days = c.mo >= 1 && c.mo <= 12 ? dm[c.mo - 1] : 31;
        if (c.mo == 2 && c.y % 4 == 0) days++;
        if (++c.d > days) { c.d = 1; if (++c.mo > 12) { c.mo = 1; c.y++; } }
    }
    c.h = (uint16_t)(s / 3600);
    c.mi = (uint16_t)(s / 60 % 60);
    c.s = (uint16_t)(s % 60);
    return c;
}

static inline void put_place(Out *o, const Recorder *r, uint32_t a) {
    const Module *m = find_module(r, a);
    if (m) put(o, "%s+0x%X", m->name, (unsigned)(a - m->base));
    else put(o, "0x%08X (вне модулей: скрипт или повреждённый адрес)", (unsigned)a);
}

static inline const char *place_name(const Recorder *r, uint32_t a) {
    const Module *m = find_module(r, a);
    return m ? m->name : "коде вне модулей";
}

static inline void put_trace(Out *o, const Recorder *r, const Trace *t) {
    put(o, "  ");
    put_place(o, r, t->eip);
    put(o, "\r\n");
    for (uint32_t i = 0; i < t->n && i < (uint32_t)TRACE; i++) {
        put(o, "  ");
        put_place(o, r, t->addr[i]);
        put(o, "\r\n");
    }
}

static inline void put_stats(Out *o, const double *ph) {
    for (int p = 0; p < PH_COUNT; p++) {
        put(o, "  ");
        put_pad(o, PHASE_NAME[p], 12);
        put_num(o, ph[p], 6);
        put(o, " мс\r\n");
    }
}

static inline void put_minute(Out *o, const Recorder *r, uint32_t until) {
    Stats s;
    compute(r, until > 10000 ? until - 10000 : 0, &s);
    if (!s.frames) return;
    put(o, "\r\nПоследние 10 секунд: средний FPS %d, худший кадр ", (int)(s.fps + 0.5));
    put_num(o, s.worst);
    put(o, " мс, рывков %u.\r\n", (unsigned)s.hitches);
    put_stats(o, s.ph);
}

static inline void put_memory(Out *o, const Recorder *r) {
    if (r->mem_total_mb)
        put(o, "\r\nПамять игры: занято %u из %u МБ, самый большой свободный кусок %u МБ.\r\n", (unsigned)r->mem_used_mb,
            (unsigned)r->mem_total_mb, (unsigned)r->mem_block_mb);
}

static inline void put_modules(Out *o, const Recorder *r) {
    put(o, "\r\nМодули игры и плагины:\r\n");
    uint32_t n = r->modules < (uint32_t)MODULES ? r->modules : (uint32_t)MODULES;
    for (uint32_t i = 0; i < n; i++) {
        const Module *m = &r->mod[i];
        if (!m->system) put(o, "  %08X  %s  %s\r\n", (unsigned)m->base, m->name, m->ver);
    }
}

static inline void put_head(Out *o, const Recorder *r, uint32_t t) {
    Clock c = clock_at(r, t);
    put(o, "Время: %02d.%02d.%04d %02d:%02d:%02d, игра шла %u мин.\r\n", c.d, c.mo, c.y, c.h, c.mi, c.s,
        (unsigned)(t / 60000));
}

static inline const char *exception_name(uint32_t code) {
    switch (code) {
    case 0xC0000005: return "обращение к чужой памяти";
    case 0xC000001D: return "неизвестная команда процессора";
    case 0xC0000094: return "деление на ноль";
    case 0xC00000FD: return "переполнение стека";
    case 0xC0000096: return "запрещённая команда";
    case 0xC0000006: return "ошибка чтения с диска";
    case 0xC0000374: return "повреждена память";
    default: return "ошибка программы";
    }
}

static inline void crash_text(Out *o, const Recorder *r, const Exception *e, bool later) {
    uint32_t who = blame(r, &e->trace), third = third_party(r, &e->trace);
    put(o, "\xEF\xBB\xBF" "Игра вылетела, вероятно, в %s. Этап кадра: %s.\r\n", place_name(r, who),
        e->phase < PH_COUNT ? PHASE_NAME[e->phase] : "?");
    if (third && find_module(r, third) != find_module(r, who))
        put(o, "Ближайший сторонний модуль в цепочке вызовов: %s.\r\n", place_name(r, third));
    if (r->quitting) put(o, "Вылет случился при выходе из игры.\r\n");
    if (later) put(o, "Отчёт составлен при следующем запуске: причина — последняя ошибка перед закрытием игры.\r\n");
    put(o, "Это вероятная причина. Уверенность даст одно и то же место в нескольких отчётах.\r\n\r\n");
    put_head(o, r, e->t);
    put(o, "Ошибка: %s, код %08X", exception_name(e->code), (unsigned)e->code);
    if (e->code == 0xC0000005 || e->code == 0xC0000006)
        put(o, ", %s по адресу %08X", e->access == 0 ? "чтение" : e->access == 1 ? "запись" : "выполнение",
            (unsigned)e->target);
    put(o, ".\r\nПоток: %s.\r\n", !e->main_thread ? "неизвестен, игра ещё загружалась" : e->thread == e->main_thread ? "главный" : "фоновый");
    put_minute(o, r, e->t);
    put_memory(o, r);
    put(o, "\r\nЦепочка вызовов, сверху место ошибки (возможны лишние строки):\r\n");
    put_trace(o, r, &e->trace);
    static const char *const reg[8] = { "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp" };
    put(o, "\r\nРегистры:");
    for (int i = 0; i < 8; i++) put(o, " %s=%08X", reg[i], (unsigned)e->reg[i]);
    put(o, "\r\n");
    put_modules(o, r);
}

// The game died with no exception and no normal exit.
static inline void exit_text(Out *o, const Recorder *r) {
    put(o, "\xEF\xBB\xBF" "Игра закрылась без сообщения об ошибке. Этап кадра: %s.\r\n",
        r->phase < PH_COUNT ? PHASE_NAME[r->phase] : "?");
    put(o, "Так бывает, если её закрыли через диспетчер задач, выключился компьютер или её завершил другой модуль.\r\n\r\n");
    put_head(o, r, r->now);
    if (r->now > r->last_frame + 2000 && r->in_game && !r->unfocused)
        put(o, "Перед закрытием не было новых кадров %u с.\r\n", (unsigned)((r->now - r->last_frame) / 1000));
    put_minute(o, r, r->last_frame);
    put_memory(o, r);
    put_modules(o, r);
}

static inline void hang_text(Out *o, const Recorder *r, bool over, bool died) {
    uint32_t who = r->hang_n ? blame(r, &r->hang[r->hang_n - 1]) : 0;
    put(o, "\xEF\xBB\xBF" "Игра зависла");
    if (over) { put(o, " на "); put_num(o, r->hang_ms / 1000.0); put(o, " с"); }
    if (r->hang_n) put(o, ", вероятно, в %s", place_name(r, who));
    put(o, ". Этап кадра: %s.\r\n", r->hang_phase < PH_COUNT ? PHASE_NAME[r->hang_phase] : "?");
    if (over) put(o, "Потом игра пошла дальше.\r\n");
    else if (died) put(o, "Игра так и не отвисла: её закрыли через %u с.\r\n", (unsigned)(r->hang_ms / 1000));
    else put(o, "Игра ещё не отвисла.\r\n");
    put(o, "\r\n");
    put_head(o, r, r->hang_t);
    put_minute(o, r, r->hang_t);
    put_memory(o, r);
    for (uint32_t i = 0; i < r->hang_n && i < 4; i++) {
        put(o, "\r\nГде стояла игра, проверка %u:\r\n", (unsigned)i + 1);
        put_trace(o, r, &r->hang[i]);
    }
    put_modules(o, r);
}

static inline void session_text(Out *o, const Recorder *r) {
    double worst = 0, ph[PH_COUNT] = {};
    for (int i = 0; i < HITCHES; i++) if (r->top[i].ms > worst) worst = r->top[i].ms;
    if (worst < HIST / 2) worst = HIST / 2;
    for (int p = 0; p < PH_COUNT; p++) ph[p] = r->frames ? r->ph_ms[p] / r->frames : 0;
    put(o, "\xEF\xBB\xBF" "Средний FPS %d, в худшем 1%% кадров %d, рывков %u.\r\n\r\n",
        r->total_ms > 0 ? (int)(1000.0 * r->frames / r->total_ms + 0.5) : 0, (int)(low1(r->hist, r->frames, worst) + 0.5),
        (unsigned)r->hitches);
    put(o, "Начало: %02d.%02d.%04d %02d:%02d:%02d, игра шла %u мин.\r\n", r->start.d, r->start.mo, r->start.y, r->start.h,
        r->start.mi, r->start.s, (unsigned)(r->now / 60000));
    put(o, "\r\nСредний кадр:\r\n");
    put_stats(o, ph);
    put_memory(o, r);
    bool used[HITCHES] = {};
    for (int k = 0; k < HITCHES; k++) {
        int b = -1;
        for (int i = 0; i < HITCHES; i++) if (!used[i] && r->top[i].ms > 0 && (b < 0 || r->top[i].ms > r->top[b].ms)) b = i;
        if (b < 0) break;
        if (!k) put(o, "\r\nСамые долгие рывки:\r\n");
        used[b] = true;
        const Hitch *h = &r->top[b];
        Clock c = clock_at(r, h->t);
        int p = longest(h->ph);
        put(o, "  %02d:%02d:%02d ", c.h, c.mi, c.s);
        put_num(o, h->ms, 8);
        put(o, " мс  ");
        put_pad(o, PHASE_NAME[p], 11);
        put_num(o, h->ph[p], 8);
        put(o, " мс");
        if (h->blame) { put(o, "  "); put_place(o, r, h->blame); }
        put(o, "\r\n");
    }
    put_modules(o, r);
}

static const char CSV_HEAD[] = "\xEF\xBB\xBF" "Дата;Время;FPS;FPS в худшем 1%;Рывков;Худший кадр, мс;"
                               "Логика;Подгрузка;Мир;HUD;Чат и окна;Видеокарта;Пауза\r\n";

static inline void csv_text(Out *o, const Clock *c, const Stats *s) {
    put(o, "%02d.%02d.%04d;%02d:%02d:%02d;", c->d, c->mo, c->y, c->h, c->mi, c->s);
    put_num(o, s->fps);
    put(o, ";");
    put_num(o, s->low1_fps);
    put(o, ";%u;", (unsigned)s->hitches);
    put_num(o, s->worst);
    for (int p = 0; p < PH_COUNT; p++) {
        int x = (int)(s->ph[p] * 100 + 0.5);
        put(o, ";%d,%02d", x / 100, x % 100);
    }
    put(o, "\r\n");
}

// ---------- objects: what one frame costs the video card ----------

static inline void objects_text(Out *o, const Recorder *r, const Clock *c, const Shot *s, const Stats *st, int x, int y) {
    static const char *const kind[8] = { "код", "карта", "машина", "человек", "объект", "объект", "?", "?" };
    uint32_t draws = 0, prims = 0;
    for (int i = 0; i < s->n; i++) { draws += s->item[i].draws; prims += s->item[i].prims; }
    put(o, "%02d:%02d:%02d;кадр;X %d Y %d;%d FPS;", c->h, c->mi, c->s, x, y, (int)(st->fps + 0.5));
    if (s->timed) put_num(o, s->total_ms);
    put(o, ";%u;%u;\r\n", (unsigned)draws, (unsigned)prims);
    static bool used[Shot::CAP];
    memset(used, 0, sizeof used);
    for (int k = 0; k < 60; k++) {
        int b = -1;
        for (int i = 0; i < s->n; i++) {
            const ShotItem *a = &s->item[i], *z = b < 0 ? NULL : &s->item[b];
            if (!used[i] && (!z || (s->timed ? a->ms > z->ms : a->prims > z->prims))) b = i;
        }
        if (b < 0) break;
        used[b] = true;
        const ShotItem *a = &s->item[b];
        put(o, ";%s;", kind[a->kind & 7]);
        if (a->kind) put(o, "%u (X %d Y %d Z %d)", (unsigned)a->id, a->pos[0], a->pos[1], a->pos[2]);
        else if (a->id) put_place(o, r, a->id);
        else put(o, "?");
        put(o, ";%u;", (unsigned)a->count);
        if (s->timed) { int v = (int)(a->ms * 1000 + 0.5); put(o, "%d,%03d", v / 1000, v % 1000); }
        put(o, ";%u;%u;", (unsigned)a->draws, (unsigned)a->prims);
        if (a->tex_w) put(o, "%ux%u/%u", (unsigned)a->tex_w, (unsigned)a->tex_h, (unsigned)a->tex_levels);
        put(o, "\r\n");
    }
}
static const char OBJECTS_HEAD[] = "\xEF\xBB\xBF" "Время;Что;Модель или место;Сколько;Видеокарта, мс;Вызовов;Треугольников;Текстура\r\n";

// ---------- timeline: one row every 10 seconds ----------

static const char TIMELINE_HEAD[] = "\xEF\xBB\xBF" "Время;FPS;Худший кадр, мс;Рывков;Логика;Подгрузка;Мир;HUD;Чат и окна;Видеокарта;Пауза;"
    "Окно активно, %;Память, МБ;Данные;Файлы;Модули игры;Свободный кусок;Свободно видеопамяти;Модели и текстуры;Их предел;"
    "Процессор: игра, %;Процессор: её помощники, %;Процессор: остальное, %;Видеокарта: игра, %;Видеокарта: её помощники, %;"
    "Видеокарта: остальное, %;Частота процессора, МГц;Машин;Людей;X;Y;Процессор по модулям;Процессор по местам\r\n";

struct Tally { // where the game thread was, from regular samples outside Present
    static const int CAP = 256;
    uint32_t key[CAP], count[CAP];
    int n;
    uint32_t total;
    void add(uint32_t k) {
        total++;
        for (int i = 0; i < n; i++) if (key[i] == k) { count[i]++; return; }
        if (n < CAP) { key[n] = k; count[n++] = 1; }
    }
};

struct Around { // -1: unknown
    int focus, mem_private, mem_files, mem_images, vram, stream_used, stream_limit, cpu_game, cpu_helpers, cpu_rest, gpu_game, gpu_helpers, gpu_rest, mhz, cars, peds, x, y;
};

static inline void put_top(Out *o, const Recorder *r, const Tally *t, bool places) {
    bool used[Tally::CAP] = {};
    for (int k = 0; k < 5; k++) {
        int b = -1;
        for (int i = 0; i < t->n; i++) if (!used[i] && (b < 0 || t->count[i] > t->count[b])) b = i;
        if (b < 0 || t->count[b] * 50 < t->total) break; // under 2%
        used[b] = true;
        const Module *m = find_module(r, t->key[b]);
        put(o, k ? ", %s" : "%s", m ? m->name : "?");
        if (places && m) put(o, "+0x%X", (unsigned)(t->key[b] - m->base));
        put(o, " %u%%", (unsigned)(t->count[b] * 100 / t->total));
    }
}

static inline void timeline_text(Out *o, const Clock *c, const Stats *s, const Recorder *r, const Around *a,
                                 const Tally *modules, const Tally *places) {
    put(o, "%02d:%02d:%02d;", c->h, c->mi, c->s);
    put_num(o, s->fps);
    put(o, ";");
    put_num(o, s->worst);
    put(o, ";%u", (unsigned)s->hitches);
    for (int p = 0; p < PH_COUNT; p++) {
        int x = (int)(s->ph[p] * 100 + 0.5);
        put(o, ";%d,%02d", x / 100, x % 100);
    }
    const int v[] = { a->focus, (int)r->mem_used_mb, a->mem_private, a->mem_files, a->mem_images, (int)r->mem_block_mb, a->vram,
                      a->stream_used, a->stream_limit, a->cpu_game, a->cpu_helpers, a->cpu_rest, a->gpu_game, a->gpu_helpers,
                      a->gpu_rest, a->mhz, a->cars, a->peds, a->x, a->y };
    for (int i = 0; i < 20; i++) {
        if (i < 18 && v[i] < 0) put(o, ";");
        else put(o, ";%d", v[i]);
    }
    put(o, ";");
    put_top(o, r, modules, false);
    put(o, ";");
    put_top(o, r, places, true);
    put(o, "\r\n");
}
