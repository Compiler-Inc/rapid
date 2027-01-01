/*
 * test_corrupt.c: right functions with any part of them overwritten at random. Whatever comes out, the verifier has to give
 * an answer: it may not crash, and a refusal has a text. What it accepts goes through the initialization pass, and what
 * that accepts must be valid still.
 */
#include "world.h"

typedef struct Damage { World *w; IrFunc *f; uint64_t random; } Damage;

static uint32_t pick(Damage *d, uint32_t n) {
    d->random = d->random * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (uint32_t)(d->random >> 33) % n;
}

static IrBlock *some_block(Damage *d) { return d->f->blocks.items[pick(d, d->f->blocks.count)]; }

static IrInst *some_inst(Damage *d) {
    uint32_t count = 0;
    for (uint32_t b = 0; b < d->f->blocks.count; b++)
        for (IrInst *i = d->f->blocks.items[b]->first; i; i = i->next) count++;
    if (!count) return NULL;
    count = pick(d, count);
    for (uint32_t b = 0; b < d->f->blocks.count; b++)
        for (IrInst *i = d->f->blocks.items[b]->first; i; i = i->next) if (!count--) return i;
    return NULL;
}

static IrValue *some_value(Damage *d) {
    for (int tries = 0; tries < 20; tries++) {
        IrInst *i = some_inst(d);
        IrBlock *b = some_block(d);
        if (b->params.count && !pick(d, 3)) return b->params.items[pick(d, b->params.count)];
        if (i && i->result_count) return i->results[pick(d, i->result_count)];
    }
    return NULL;
}

static const Ty *some_type(Damage *d) {
    const World *w = d->w;
    const Ty *all[] = {NULL, w->Obj, w->Root, w->Derived, w->Pair, w->Trio, w->Acc, w->Holder, w->Lone, w->Choice, w->OptObj, w->Exist, w->Int64, w->Int1,
                       w->Word, w->Box, w->Pointer, w->Tuple, w->Nested, w->Error, w->Void, ty_unknown(w->cx), ty_metatype(w->cx, w->Obj),
                       ty_opened(w->cx, pick(d, 3), w->Exist), ty_ref(w->cx, TY_REF_WEAK, w->OptObj), ty_ref(w->cx, TY_REF_UNOWNED, w->Obj)};
    uint32_t n = pick(d, sizeof all / sizeof *all + 2);
    if (n < sizeof all / sizeof *all) return all[n];
    const IrValue *x = some_value(d);
    return x ? x->ty : NULL;
}

static const Dcl *some_decl(Damage *d) {
    const World *w = d->w;
    const Dcl *all[] = {NULL, w->obj, w->root, w->pair_x, w->pair_y, w->act_e, w->root_fields[0], w->root_fields[3], w->derived_fields[1], w->trio_fields[2],
                        w->acc_fields[0], w->acc_w, w->holder_w, w->case_none, w->case_one, w->case_num, w->some, w->nothing, w->root_init, w->a_let, w->a_var};
    return all[pick(d, sizeof all / sizeof *all)];
}

static uint32_t odd_number(Damage *d) {
    static const uint32_t all[] = {0, 1, 2, 3, 4, 7, 255, 0x7fffffff, 0x80000000u, UINT32_MAX};
    return all[pick(d, sizeof all / sizeof *all)];
}

static void damage_edges(Damage *d, IrInst *i) {
    if (!i->at.succ_count) return;
    IrSucc *s = &i->at.succs[pick(d, i->at.succ_count)];
    switch (pick(d, 5)) {
    case 0: s->block = some_block(d); break;
    case 1: s->block = NULL; break;
    case 2: s->first = odd_number(d); break;
    case 3: s->count = odd_number(d); break;
    default: i->at.succ_count--; break;
    }
}

static void damage_cases(Damage *d, IrInst *i) {
    if (!i->at.case_count) return;
    IrCase *cases = ONE_NEW_N(d->w->cx->arena, IrCase, i->at.case_count);
    for (uint32_t n = 0; n < i->at.case_count; n++) cases[n] = i->at.cases[n];
    IrCase *c = &cases[pick(d, i->at.case_count)];
    if (pick(d, 2)) c->is_default = !c->is_default; else c->decl = some_decl(d);
    i->at.cases = cases;
    if (!pick(d, 4)) i->at.case_count--;
}

static void damage_attribute(Damage *d, IrInst *i) {
    switch (pick(d, 13)) {
    case 0: i->at.ty = some_type(d); return;
    case 1: i->at.ty2 = some_type(d); return;
    case 2: i->at.decl = some_decl(d); return;
    case 3: i->at.flags ^= 1u << pick(d, 17); return;
    case 4: i->at.flags = 0; return;
    case 5: i->at.number = pick(d, 4) ? pick(d, 5) : UINT64_MAX; return;
    case 6: i->at.index = odd_number(d); return;
    case 7: i->at.func = pick(d, 4) ? d->w->m->funcs.items[pick(d, d->w->m->funcs.count)] : NULL; return;
    case 8: i->at.sig = pick(d, 4) ? d->w->m->funcs.items[pick(d, d->w->m->funcs.count)]->sig : NULL; return;
    case 9: i->at.text = pick(d, 2) ? sv_empty() : sv_from_cstr("add_Int64"); return;
    case 10: i->at.func2 = d->w->m->funcs.items[pick(d, d->w->m->funcs.count)]; return;
    case 11: damage_edges(d, i); return;
    default: damage_cases(d, i); return;
    }
}

static void damage_value(Damage *d, IrValue *x) {
    if (!x) return;
    switch (pick(d, 6)) {
    case 0: x->ty = some_type(d); return;
    case 1: x->own = (IrOwn)pick(d, 4); return;
    case 2: x->is_addr = !x->is_addr; return;
    case 3: x->index = odd_number(d); return;
    case 4: x->id = odd_number(d); return;
    default: x->uses = odd_number(d); return;
    }
}

/* Half of the time everything that only the links check is left alone, or nothing would get past them. */
static void damage(Damage *d) {
    IrInst *i = some_inst(d), *other = some_inst(d);
    IrValue *x = some_value(d);
    IrBlock *b = some_block(d);
    if (!i || !other) return;
    switch (pick(d, 14)) {
    case 0: case 1: if (i->operand_count && x) edit_operand(i, pick(d, i->operand_count), x); return;
    case 2: case 3: case 4: damage_attribute(d, i); return;
    case 5: damage_value(d, x); return;
    case 6: edit_drop(i); return;
    case 7: case 8: edit_move(i, other); return;
    case 9: if (!i->result_count) edit_again(i, other); return;
    case 10: if (i->operand_count) i->operands[--i->operand_count]->uses--; return;
    case 11: i->op = (IrOp)pick(d, IR_OP_COUNT); return;
    case 12: d->f->sig = d->w->m->funcs.items[pick(d, d->w->m->funcs.count)]->sig; return;
    default:
        if (pick(d, 2)) d->f->stage = d->f->stage == IR_RAW ? IR_CANONICAL : IR_RAW;
        else if (b->params.count) b->params.count--;
        return;
    }
}

static int complain(Damage *d, uint64_t seed, const char *what, uint32_t from) {
    OneText t = {.arena = d->w->cx->arena};
    printf("FAIL damaged function %llu %s\n", (unsigned long long)seed, what);
    print_refusals(d->w, from);
    ir_print_func(&t, d->f);
    printf("%s\n", t.items ? t.items : "");
    return 1;
}

static int check_damaged(World *w, uint64_t seed, uint32_t number, uint32_t counts[3]) {
    Damage d = {.w = w, .random = seed * UINT64_C(0x9e3779b97f4a7c15)};
    uint32_t which = pick(&d, right_count + 12), from;
    d.f = which < right_count ? right_function(w, which) : random_function(w, seed, number);
    if (which >= right_count && pick(&d, 2) && !ir_init_pass(w->m, d.f)) return 0;
    for (uint32_t n = 1 + pick(&d, 3); n; n--) damage(&d);
    from = one_mark(w->cx);
    if (!ir_verify_func(w->m, d.f)) {
        counts[0]++;
        return one_clean_since(w->cx, from) ? complain(&d, seed, "is refused without a reason", from) : 0;
    }
    if (!one_clean_since(w->cx, from)) return complain(&d, seed, "is accepted, but something was refused", from);
    from = one_mark(w->cx);
    if (!ir_init_pass(w->m, d.f)) {
        counts[1]++;
        return one_clean_since(w->cx, from) ? complain(&d, seed, "is refused by the pass without a reason", from) : 0;
    }
    counts[2]++;
    return ir_verify_func(w->m, d.f) ? 0 : complain(&d, seed, "is not valid after the pass", from);
}

int test_corrupt(uint32_t programs, uint64_t seed) {
    uint32_t counts[3] = {0};
    int bad = 0;
    for (uint32_t n = 0; n < programs && bad < 3; n++) {
        World *w = world_new();            /* its own, as the makers use the same names for different functions */
        bad += check_damaged(w, seed + n, 0, counts);
        world_free(w);
    }
    printf("corrupt: %u refused by the verifier, %u by the pass, %u accepted, %d failures\n", counts[0], counts[1], counts[2], bad);
    return bad;
}
