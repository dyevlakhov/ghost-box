// Exceptions. The vectored handler only remembers them (many are handled by the program itself),
// the unhandled-exception filter knows the game is dying and asks the watcher thread for a report.
#include "box.h"

static LPTOP_LEVEL_EXCEPTION_FILTER g_prev;
static volatile LONG g_busy;

static bool fatal_code(DWORD c) {
    return c == EXCEPTION_ACCESS_VIOLATION || c == EXCEPTION_ILLEGAL_INSTRUCTION || c == EXCEPTION_STACK_OVERFLOW ||
           c == EXCEPTION_INT_DIVIDE_BY_ZERO || c == EXCEPTION_PRIV_INSTRUCTION || c == EXCEPTION_IN_PAGE_ERROR ||
           c == 0xC0000374 || c == 0xC0000409;
}

// Returns 1 + slot, 0 if it could not be stored.
static int remember(EXCEPTION_POINTERS *ep, bool any_code) {
    Recorder *r = g_rec;
    const EXCEPTION_RECORD *x = ep->ExceptionRecord;
    if (!r || (!any_code && !fatal_code(x->ExceptionCode))) return 0;
    for (int i = 0; InterlockedCompareExchange(&g_busy, 1, 0); i++) { // another thread is failing right now
        if (!any_code || i > 50) return 0;
        Sleep(1);
    }
    const CONTEXT *c = ep->ContextRecord;
    int slot = -1;
    for (int i = 0; i < EXCEPTIONS; i++)
        if (r->exc[i].count && r->exc[i].trace.eip == c->Eip && r->exc[i].code == x->ExceptionCode) slot = i;
    bool fresh = slot < 0;
    if (fresh) {
        slot = r->exc_head % EXCEPTIONS;
        r->exc_head = r->exc_head + 1;
        r->exc[slot].count = 0;
        r->exc[slot].survived = 0;
    }
    Exception *e = &r->exc[slot];
    // The same place failed before and the game finished a frame since: the program handles it. The watcher
    // cannot tell when it repeats more often than every 500 ms, because the time below keeps moving.
    if (!fresh && r->last_frame > e->t) e->survived = 1;
    e->t = now_ms();
    e->count++;
    if (e->count <= 100 || any_code) { // a routine probe must not cost anything
        e->code = x->ExceptionCode;
        e->thread = GetCurrentThreadId();
        e->main_thread = g_main_thread;
        e->phase = r->phase;
        e->access = x->NumberParameters > 1 ? (DWORD)x->ExceptionInformation[0] : 0;
        e->target = x->NumberParameters > 1 ? (DWORD)x->ExceptionInformation[1] : 0;
        const DWORD reg[8] = { c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp };
        memcpy(e->reg, reg, sizeof reg);
        const NT_TIB *tib = (const NT_TIB *)NtCurrentTeb();
        const BYTE *sp = (const BYTE *)(c->Esp & ~3u), *top = (const BYTE *)tib->StackBase;
        int n = sp >= (const BYTE *)tib->StackLimit && sp < top ? (int)((top - sp) / 4) : 0;
        trace_from(r, (const DWORD *)sp, n > 4096 ? 4096 : n, c->Eip, &e->trace);
    }
    InterlockedExchange(&g_busy, 0);
    return slot + 1;
}

static LONG CALLBACK on_exception(EXCEPTION_POINTERS *ep) {
    remember(ep, false);
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG WINAPI on_unhandled(EXCEPTION_POINTERS *ep) {
    static volatile LONG inside;
    if (InterlockedExchange(&inside, 1)) return EXCEPTION_CONTINUE_SEARCH; // the filters call each other in a circle
    Recorder *r = g_rec;
    int slot = remember(ep, true);
    if (r && slot) {
        r->fatal = slot;
        write_crash_now();
    }
    LONG ret = g_prev ? g_prev(ep) : EXCEPTION_CONTINUE_SEARCH;
    InterlockedExchange(&inside, 0);
    return ret;
}

void crash_keep() {
    LPTOP_LEVEL_EXCEPTION_FILTER was = SetUnhandledExceptionFilter(on_unhandled);
    if (was != on_unhandled) g_prev = was;
}

void crash_install() {
    AddVectoredExceptionHandler(1, on_exception);
    crash_keep();
}
