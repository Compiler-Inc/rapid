#include "tv.h"
#include "ir_sequence.h"
#include <stdio.h>

typedef struct { int64_t lo, hi, n; } Bounds;

/* The reference tests for signed overflow before forming either
 * candidate. The lowering uses modular arithmetic and unsigned length. */
static IrFunc *limit(World *w, const char *name, Bounds x, IrWindowKind kind, bool sized, bool lower) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    IrValue *result;
    if (lower) {
        IrBlock *ready = irb_block(&b);
        IrValue *lo = irb_int(&b, w->Int64, x.lo), *hi = irb_int(&b, w->Int64, x.hi);
        IrValue *n = irb_int(&b, w->Int64, x.n);
        result = ir_sequence_limit(&b, kind, sized, lo, hi, n, ready);
        irb_at(&b, ready);
    } else {
        bool estimate = (kind == IR_WINDOW_DROP_LAST && !x.n) || (kind == IR_WINDOW_SUFFIX && x.n);
        int64_t expected = 0;
        if (x.n < 0)
            irb_cond_fail(&b, irb_int(&b, w->Int1, 1), "negative sequence length");
        else if (sized && estimate && x.lo < 0 && x.hi > INT64_MAX + x.lo)
            irb_cond_fail(&b, irb_int(&b, w->Int1, 1), "sequence count overflow");
        else if (kind == IR_WINDOW_DROP_FIRST || kind == IR_WINDOW_PREFIX)
            expected = x.lo > INT64_MAX - x.n || x.lo + x.n >= x.hi ? x.hi : x.lo + x.n;
        else
            expected = x.hi < INT64_MIN + x.n || x.hi - x.n <= x.lo ? x.lo : x.hi - x.n;
        result = irb_int(&b, w->Int64, expected);
    }
    irb_return(&b, result);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

bool tv_check_windows(void) {
    static const Bounds cases[] = {
        {5, 5, 0}, {-2, -2, 7}, {-5, 3, -1}, {1, 9, INT64_MIN}, {1, 9, 0},
        {-2, 6, 1}, {-2, 6, 7}, {-2, 6, 8}, {-2, 6, 9}, {INT64_MIN, INT64_MIN + 9, INT64_MAX},
        {INT64_MAX - 9, INT64_MAX, INT64_MAX}, {INT64_MIN, -1, INT64_MAX}, {-1, INT64_MAX, 3},
        {INT64_MIN, INT64_MAX, -1}, {INT64_MIN, INT64_MAX, 0}, {INT64_MIN, INT64_MAX, INT64_MAX}
    };
    for (unsigned k = IR_WINDOW_DROP_FIRST; k <= IR_WINDOW_SUFFIX; ++k) {
        for (unsigned j = 0; j < 2; ++j) {
            World *w = world_new();
            for (unsigned t = 0; t < sizeof cases / sizeof *cases; ++t) {
                IrFunc *ref = limit(w, one_printf(w->cx->arena, "expected%u", t), cases[t], k, j, false);
                IrFunc *got = limit(w, one_printf(w->cx->arena, "lowered%u", t), cases[t], k, j, true);
                if (!ir_verify_func(w->m, ref) || !ir_verify_func(w->m, got)) {
                    print_refusals(w, 0);
                    world_free(w);
                    return false;
                }
                TvResult r = tv_check_exec(w, ref, got, 1, 1);
                if (!r.ok || r.hit_timeout || r.paths_checked != 1 || r.events_checked != 1) {
                    fprintf(stderr, "FAIL sequence limit %u sized=%u case %u: %s\n", k, j, t, r.why);
                    world_free(w);
                    return false;
                }
            }
            world_free(w);
        }
    }
    return true;
}
