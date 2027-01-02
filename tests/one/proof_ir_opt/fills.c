#include "tv.h"
#include "ir_sequence.h"
#include <stdio.h>
#include <string.h>

enum Layout { DIRECT, GROUPED, SHIFTED, WRONG_STEP, OVERRUN };

/* Direct tuple projections are the reference for both address arithmetic
 * and value order. Leave one element untouched at either end. */
static IrFunc *fill(World *w, const char *name, unsigned n, bool ascending, enum Layout layout) {
    const Ty *word = tv_swift_value_struct(w, "Int64", w->Int64, NULL);
    TyElem fields[19];
    for (unsigned j = 0; j < n + 2; ++j) fields[j] = (TyElem){.type = word};
    const Ty *buffer = ty_tuple(w->cx, fields, n + 2);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(buffer, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)}
    }), NULL);
    IrValue *dst = param(&b, 0), *first = param(&b, 1);
    IrValue *mask = irb_int(&b, w->Int64, INT64_MAX >> 1);
    first = irb_builtin(&b, "and_Int64", NULL, w->Int64, (IrValue *[]){first, mask}, 2);
    if (layout == DIRECT) {
        for (unsigned j = 0; j < n; ++j) {
            IrValue *delta = irb_int(&b, w->Int64, ascending ? j : 0);
            IrValue *x = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){first, delta}, 2);
            irb_store(&b, irb_struct(&b, word, &x, 1), irb_elem(&b, dst, j + 1), IR_F_INIT);
        }
    } else {
        IrBlock *done = irb_block(&b);
        unsigned offset = layout == SHIFTED ? 2 : layout == OVERRUN ? 3 : 1;
        IrValue *start = irb_elem(&b, dst, offset);
        IrValue *count = irb_int(&b, w->Int64, n);
        bool step = ascending != (layout == WRONG_STEP);
        IrValue *value = step ? first : irb_struct(&b, word, &first, 1);
        ir_array_fill(&b, start, value, step, count, done);
        irb_at(&b, done);
    }
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static bool check(World *w, unsigned n, bool ascending) {
    IrFunc *direct = fill(w, "reference", n, ascending, DIRECT);
    if (!ir_verify_func(w->m, direct)) return false;
    static const char *const names[] = {"", "grouped", "shifted", "wrongStep", "overrun"};
    static const char *const reason[] = {"", "", "write address", "write value", "invalid tuple buffer index"};
    for (int k = GROUPED; k <= (n == 11 ? OVERRUN : GROUPED); ++k) {
        IrFunc *f = fill(w, names[k], n, ascending, k);
        if (!ir_verify_func(w->m, f)) return false;
        unsigned stores = 0;
        for (uint32_t j = 0; j < f->blocks.count; ++j)
            for (IrInst *i = f->blocks.items[j]->first; i; i = i->next)
                stores += i->op == IR_STORE_OP;
        if (stores != 5) {
            fprintf(stderr, "FAIL expected four stores and a scalar tail, saw %u stores\n", stores);
            return false;
        }
        TvResult r = tv_check_exec_with(w, direct, f, 32, 31 + n, TV_F_TUPLE_BUFFER);
        if (r.hit_timeout || r.ok != (k == GROUPED) || (!r.ok && !strstr(r.why, reason[k])) ||
            (r.ok && (r.paths_checked != 32 || r.events_checked != 32 * (n + 1)))) {
            fprintf(stderr, "FAIL %s fill %u step=%d %s\n", names[k], n, ascending, r.why);
            return false;
        }
    }
    return true;
}

/* Compare the checked size calculation with a division-based test.
 * Unsigned subtraction avoids overflowing the reference computation. */
static IrFunc *extent(World *w, const char *name, int64_t lo, int64_t hi, int64_t count, bool emit) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    if (emit) {
        IrValue *first = irb_int(&b, w->Int64, lo);
        IrValue *end = irb_int(&b, w->Int64, hi);
        IrValue *size = irb_int(&b, w->Int64, count), *total;
        IrValue *ok = ir_array_run_extent(&b, first, end, size, &total);
        IrBlock *reserve = irb_block(&b), *skip = irb_block(&b);
        irb_cond_br(&b, ok, reserve, skip);
        irb_at(&b, reserve);
        irb_return(&b, total);
        irb_at(&b, skip);
        irb_return(&b, irb_int(&b, w->Int64, 0));
    } else {
        uint64_t distance = (uint64_t)hi - (uint64_t)lo;
        uint64_t max = (INT64_MAX - 64) / 8;
        bool fits = hi > lo && count > 0 && distance <= max / (uint64_t)count;
        irb_return(&b, irb_int(&b, w->Int64, fits ? (int64_t)(distance * (uint64_t)count) : 0));
    }
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static bool check_extent(int64_t lo, int64_t hi, int64_t count) {
    World *w = world_new();
    IrFunc *ref = extent(w, "expected", lo, hi, count, false);
    IrFunc *got = extent(w, "actual", lo, hi, count, true);
    bool ok = ir_verify_func(w->m, ref) && ir_verify_func(w->m, got);
    if (ok) {
        TvResult r = tv_check_exec(w, ref, got, 1, 57);
        ok = r.ok && !r.hit_timeout && r.paths_checked == 1 && r.events_checked == 1;
        if (!ok) fprintf(stderr, "extent check: %s\n", r.why);
    }
    if (!ok) print_refusals(w, 0);
    world_free(w);
    return ok;
}

bool tv_check_fills(void) {
    const int64_t max = (INT64_MAX - 64) / 8;
    const int64_t ranges[][2] = {
        {0, 0}, {5, -3}, {-7, 6}, {2, 3}, {0, 2}, {INT64_MIN, INT64_MIN + 1},
        {INT64_MAX - 4, INT64_MAX}, {INT64_MIN, INT64_MAX}, {-1, INT64_MAX}, {INT64_MAX, INT64_MIN}
    };
    const int64_t sizes[] = {INT64_MIN, -1, 0, 1, 3, max / 2, max / 2 + 1, max, max + 1, INT64_MAX};
    for (unsigned i = 0; i < sizeof ranges / sizeof ranges[0]; ++i)
        for (unsigned j = 0; j < sizeof sizes / sizeof sizes[0]; ++j)
            if (!check_extent(ranges[i][0], ranges[i][1], sizes[j])) return false;

    for (unsigned n = 1; n <= 17; ++n) {
        for (unsigned k = 0; k < 2; ++k) {
            World *w = world_new();
            bool ok = check(w, n, k != 0);
            if (!ok) print_refusals(w, 0);
            world_free(w);
            if (!ok) return false;
        }
    }
    return true;
}
