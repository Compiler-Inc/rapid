#include "tv.h"
#include "ir_sequence.h"
#include <stdio.h>

typedef struct { uint64_t lo, hi, size; } Span;

static IrFunc *bounds(World *w, const char *name, Span x, unsigned a, unsigned z, bool lower) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    IrValue *invalid = irb_int(&b, w->Int64, -1);
    IrValue *first = irb_int(&b, w->Int64, (int64_t)x.lo);
    IrValue *length = irb_int(&b, w->Int64, (int64_t)(x.hi - x.lo));
    if (lower) {
        IrValue *start = irb_int(&b, w->Int64, (int64_t)((x.lo << 16) | a));
        IrValue *end = irb_int(&b, w->Int64, (int64_t)((x.hi << 16) | z));
        IrValue *size = irb_int(&b, w->Int64, (int64_t)x.size), *lo, *n;
        IrValue *ok = ir_text_byte_bounds(&b, start, end, size, &lo, &n);
        IrBlock *valid = irb_block(&b), *slow = irb_block(&b);
        irb_cond_br(&b, ok, valid, slow);
        irb_at(&b, slow);
        irb_return(&b, invalid);
        irb_at(&b, valid);
        IrValue *wrong = irb_builtin(&b, "cmp_ne_Int64", NULL, w->Int1, (IrValue *[]){lo, first}, 2);
        irb_cond_fail(&b, wrong, "incorrect start");
        irb_return(&b, n);
    } else {
        bool valid = (a & 4) && (z & 4) && a < 16384 && z < 16384 && x.lo <= x.hi && x.hi <= x.size;
        irb_return(&b, valid ? length : invalid);
    }
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

bool tv_check_byte_bounds(void) {
    static const Span spans[] = {
        {0, 0, 0}, {1, 2, 8}, {9, 9, 9}, {2, 1, 5}, {0, 9, 8}, {3, 7, 7},
        {0x800000000000, 0xffffffffffff, 0xffffffffffff}
    };
    /* Independent encodings, cached stride bits, unknown and mismatched
     * encodings, and each nonzero transcoding offset on either endpoint. */
    static const unsigned tags[] = {4, 15, 0x3ff7, 0, 8, 0x4004, 0x8004, 0xc004};
    for (unsigned k = 0; k < sizeof spans / sizeof *spans; ++k) {
        World *w = world_new();
        for (unsigned i = 0; i < sizeof tags / sizeof *tags; ++i) {
            for (unsigned j = 0; j < sizeof tags / sizeof *tags; ++j) {
                const char *a = one_printf(w->cx->arena, "ref%u_%u", i, j);
                const char *b = one_printf(w->cx->arena, "got%u_%u", i, j);
                IrFunc *ref = bounds(w, a, spans[k], tags[i], tags[j], false);
                IrFunc *got = bounds(w, b, spans[k], tags[i], tags[j], true);
                if (!ir_verify_func(w->m, ref) || !ir_verify_func(w->m, got)) {
                    print_refusals(w, 0);
                    world_free(w);
                    return false;
                }
                TvResult r = tv_check_exec(w, ref, got, 1, 1);
                if (!r.ok || r.hit_timeout || r.paths_checked != 1 || r.events_checked != 1) {
                    fprintf(stderr, "FAIL byte bounds %u (%x, %x): %s\n", k, tags[i], tags[j], r.why);
                    world_free(w);
                    return false;
                }
            }
        }
        world_free(w);
    }
    return true;
}
