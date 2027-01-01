#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

#include <string.h>

/* Questions about a declaration whose answer needs the answers about its parts, which may lead back to it: is a struct
 * Sendable that holds an array of itself? Each is worked out once, so that `S2 { a: S1; b: S1 }` does not double the work at
 * every level, and one that is being worked out is taken to hold.
 *
 * What was found while an outer question was only taken to hold stands on that assumption (MAYBE). It becomes certain when the
 * outer one is answered yes. If it is answered otherwise, the dependent answers are thrown away and worked out again when
 * somebody asks. A no needs no assumption: it stays a no whatever the outer answer is. */

enum { NEW, BUSY, MAYBE, SURE };
#define ON_NOTHING UINT32_MAX

static TcOnceEntry *entry(TcContext *ctx, TcOnce *s, uint32_t key) {
    if (key >= s->cap) {
        uint32_t cap = s->cap ? s->cap : 64u;
        while (cap <= key) cap *= 2u;
        TcOnceEntry *items = ARENA_ALLOC_N(&ctx->arena, TcOnceEntry, cap);
        memset(items, 0, cap * sizeof *items);
        if (s->cap) memcpy(items, s->items, s->cap * sizeof *items);
        s->items = items;
        s->cap = cap;
    }
    return &s->items[key];
}

static void lean_on(TcOnce *s, uint32_t level) {
    if (level < s->leans_on) s->leans_on = level;
}

TcOnceState tc_once_known(TcContext *ctx, TcOnce *s, uint32_t key, uint8_t *answer) {
    const TcOnceEntry *e = entry(ctx, s, key);
    if (e->state == NEW || (e->round && e->round != s->round)) return TC_ONCE_ASK;
    if (e->state != SURE) lean_on(s, e->level);
    *answer = e->answer;
    return e->state == BUSY ? TC_ONCE_AROUND : TC_ONCE_KNOWN;
}

TcOnceStep tc_once_begin(TcContext *ctx, TcOnce *s, uint32_t key) {
    if (!s->level) {
        ++s->round;
        s->leans_on = ON_NOTHING;
    }
    TcOnceStep step = {.key = key, .first = s->maybe_count, .leans_on = s->leans_on};
    TcOnceEntry *e = entry(ctx, s, key);
    *e = (TcOnceEntry){.state = BUSY, .level = ++s->level};
    s->leans_on = ON_NOTHING;
    return step;
}

static void add_maybe(TcContext *ctx, TcOnce *s, uint32_t key) {
    if (s->maybe_count == s->maybe_cap) {
        uint32_t cap = s->maybe_cap ? s->maybe_cap * 2u : 32u, *keys = ARENA_ALLOC_N(&ctx->arena, uint32_t, cap);
        if (s->maybe_count) memcpy(keys, s->maybe, s->maybe_count * sizeof *keys);
        s->maybe = keys;
        s->maybe_cap = cap;
    }
    s->maybe[s->maybe_count++] = key;
}

void tc_once_end(TcContext *ctx, TcOnce *s, const TcOnceStep *step, uint8_t answer, TcOnceState kind) {
    const uint32_t level = s->level--, leans_on = kind == TC_ONCE_NO || s->leans_on >= level ? ON_NOTHING : s->leans_on;
    TcOnceEntry *e = entry(ctx, s, step->key);
    if (leans_on == ON_NOTHING || kind != TC_ONCE_YES) {
        for (uint32_t i = step->first; i < s->maybe_count; ++i) {
            TcOnceEntry *m = &s->items[s->maybe[i]];
            m->state = kind == TC_ONCE_YES ? SURE : NEW;
        }
        s->maybe_count = step->first;
    }
    /* What is not known now may be known later, when more types are: it holds for the outermost question only. */
    *e = (TcOnceEntry){.state = leans_on == ON_NOTHING ? SURE : MAYBE, .answer = answer, .level = leans_on,
                     .round = kind == TC_ONCE_UNKNOWN ? s->round : 0};
    if (kind == TC_ONCE_ASK) e->state = NEW;
    else if (leans_on != ON_NOTHING) add_maybe(ctx, s, step->key);
    s->leans_on = step->leans_on;
    if (leans_on != ON_NOTHING) lean_on(s, leans_on);
}
