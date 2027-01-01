/*
 * ir_test.c: the IR module, its builder and its text form.
 *
 *     ir_test <ops.ir>                  all tests but the timing
 *     ir_test <ops.ir> <instructions>   the timing
 *
 * ops.ir holds every instruction at least once and is exactly what ir_print writes, so reading and printing it must
 * give the same text. `ir_test -p <file>` prints what a file reads as.
 */
#include "compare.h"

/* ---- Every instruction ---- */

static uint32_t attributes_of(const IrAttrs *a) {
    return (a->ty ? IR_ATTR('T') : 0) | (a->ty2 ? IR_ATTR('U') : 0) | (a->decl ? IR_ATTR('D') : 0) |
           (a->subs ? IR_ATTR('S') : 0) | (a->conf_count ? IR_ATTR('C') : 0) | (a->func ? IR_ATTR('F') : 0) |
           (a->func2 ? IR_ATTR('H') : 0) | (a->global ? IR_ATTR('G') : 0) | (a->sig ? IR_ATTR('P') : 0) |
           (a->case_count ? IR_ATTR('K') : 0) | (a->succ_count ? IR_ATTR('B') : 0);
}

static void every_op(const IrModule *m) {
    uint32_t seen[IR_OP_COUNT] = {0}, attributes[IR_OP_COUNT] = {0};
    for (uint32_t f = 0; f < m->funcs.count; f++) {
        const IrFunc *func = m->funcs.items[f];
        for (uint32_t b = 0; b < func->blocks.count; b++) {
            for (const IrInst *i = func->blocks.items[b]->first; i; i = i->next) {
                seen[i->op]++;
                attributes[i->op] |= attributes_of(&i->at);
                for (uint32_t r = 0; r < i->result_count; r++) CHECK(i->results[r]->def == i);
            }
        }
    }
    for (uint32_t op = 1; op < IR_OP_COUNT; op++) {
        if (!CHECK(seen[op] > 0)) fprintf(stderr, "    no %s\n", ir_op_info[op].name);
        CHECK(ir_find_op(sv_from_cstr(ir_op_info[op].name)) == (IrOp)op);
        for (const char *l = ir_op_info[op].attributes; *l; l++) {
            if (strchr("ILNXS", *l) || (attributes[op] & IR_ATTR(*l))) continue;
            fprintf(stderr, "    %s never has the attribute %c\n", ir_op_info[op].name, *l);
        }
    }
}

static void round_trip(OneCx *cx, const char *text) {
    IrModule *first = read_text(cx, text);
    if (!CHECK(first != NULL)) return;
    const char *printed = print_text(cx, first);
    if (!CHECK(strcmp(printed, text) == 0)) first_difference(text, printed);
    IrModule *second = read_text(cx, printed);
    if (!CHECK(second != NULL)) return;
    CHECK(strcmp(print_text(cx, second), printed) == 0);
    CHECK(first->funcs.count == second->funcs.count && first->globals.count == second->globals.count &&
          first->keypaths.count == second->keypaths.count);
    for (uint32_t i = 0; i < first->funcs.count && i < second->funcs.count; i++) {
        if (!CHECK(same_func(first->funcs.items[i], second->funcs.items[i]))) {
            fprintf(stderr, "    %s\n", first->funcs.items[i]->symbol);
        }
    }
    for (uint32_t i = 0; i < first->keypaths.count; i++) {
        for (uint32_t j = 0; j < second->keypaths.count; j++) {
            const IrKeyPath *a = first->keypaths.items[i], *b = second->keypaths.items[j];
            CHECK(ir_keypath_same(a, b) == (i == j));
            CHECK((ir_keypath_hash(a) == ir_keypath_hash(b)) == (i == j));
        }
    }
    CHECK(cx->refusals.count == 0);
    every_op(first);
}

/* ---- Texts that must be refused, with the place ---- */

#define HEAD "sil [ossa] @f : $@convention(thin) (Swift.Int, @guaranteed M.C) -> () {\n" \
             "bb0(%0 : $Swift.Int, %1 : @guaranteed $M.C):\n"
static const struct { const char *text, *why; } bad[] = {
    {HEAD "  frobnicate %0\n}\n", "3:3: "},
    {HEAD "  %2 = copy_value %7\n  return\n}\n", "3:20: "},
    {HEAD "  destroy_value %1\n  return\n}\n", "3:"},                         /* borrowed, not owned */
    {HEAD "  %2 = load [copy] %1\n  return\n}\n", "3:"},                     /* no address */
    {HEAD "  return %0\n}\n", "3:"},                                         /* the function has no result */
    {HEAD "  br bb7\n}\n", "3:8: "},
    {HEAD "  %2 = struct_extract %0, #M.S.n\n  return\n}\n", "3:"},          /* a field of something else */
    {HEAD "  %2 = struct_extract %0, #M.S.nothing\n  return\n}\n", "3:28: "},
    {HEAD "  %2 = class_method %1, #M.C.set!setter, $@convention(method) (@guaranteed M.C) -> ()\n"
          "  return\n}\n", "3:26: "},
    {HEAD "  %2 = class_method %1, #M.C.set, $@convention(method) (@guaranteed M.C) -> ()\n"
          "  return\n}\n", "3:26: "},
    {HEAD "  %2 = integer_literal $Builtin.Int64, 12x\n  return\n}\n", "3:"},
    {HEAD "  %2 = integer_literal $Nowhere.T, 1\n  return\n}\n", "3:"},
    {HEAD "  (%2, %3) = copy_value %1\n  return\n}\n", "3:"},
    {HEAD "  %2 = string_literal utf8 \"abc\n  return\n}\n", "3:"},
    {HEAD "  return\n  return\n}\n", "4:"},
    {HEAD "  %2 = objc_method %1, #M.C.next!getter.foreign : (M.C) -> () -> Swift.Optional<M.C>, "
          "$@convention(objc_method) (@unowned M.C) -> ()\n  return\n}\n", "3:"},      /* the selector */
    {HEAD, ""},
    {"sil @f : $@convention(thin) (Swift.Int -> ()\n", "1:"},
    {"sil @f : $(Swift.Int) -> ()\n", "1:"},
    {"sil_global @g\n", "1:"},
    {"nothing\n", "1:1: "},
    {"sil @f : $@convention(thin) () -> ()\nsil @f : $@convention(thin) (Swift.Int) -> ()\n", "2:"},
};

static void refusals(void) {
    for (uint32_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        OneCx *cx = world_new();
        const char *why = NULL;
        bool read = ir_parse(cx, bad[i].text, &why) != NULL;
        if (!CHECK(!read && why && strncmp(why, bad[i].why, strlen(bad[i].why)) == 0)) {
            const char *got = read ? "it was read" : why ? why : "no reason";
            fprintf(stderr, "    text %u, wanted at %s: %s\n", i, bad[i].why, got);
        }
        if (getenv("IR_TEST_SHOW") && why) printf("%u  %s\n", i, why);
        world_free(cx);
    }
}

/* Any damaged text is read or refused, and what is read prints. The sanitizers watch. */
static void damaged(const char *text, uint32_t rounds) {
    size_t len = strlen(text);
    char *copy = malloc(len + 2);
    uint64_t seed = 7;
    static const char with[] = "%$@#(){}<>:,\" \n0aZ-!.[";
    for (uint32_t r = 0; r < rounds; r++) {
        seed = seed * 6364136223846793005u + 1442695040888963407u;
        size_t at = (size_t)(seed >> 20) % len;
        memcpy(copy, text, len + 1);
        switch (seed >> 62) {
        case 0: copy[at] = '\0'; break;
        case 1: copy[at] = with[(seed >> 8) % (sizeof with - 1)]; break;
        case 2: memmove(copy + at, copy + at + 1, len - at); break;
        default: {                                              /* a word goes */
            size_t end = at + strcspn(copy + at, " \n");
            memmove(copy + at, copy + end, len + 1 - end);
        }
        }
        OneCx *cx = world_new();
        const char *why = NULL;
        IrModule *m = ir_parse(cx, copy, &why);
        if (!CHECK((m != NULL) != (why != NULL))) fprintf(stderr, "    round %u\n", r);
        if (m) (void)print_text(cx, m);
        world_free(cx);
    }
    free(copy);
}

/* ---- The builder ---- */

static IrFunc *function(IrModule *m, const char *symbol, const char *sig_text) {
    const char *why = NULL;
    const IrSig *sig = ir_parse_sig(m->cx, &sig_text, &why);
    if (!CHECK(sig != NULL)) { fprintf(stderr, "    %s\n", why); exit(1); }
    return ir_func(m, symbol, IR_PUBLIC, sig, NULL);
}
static IrValue *entry(const IrB *b, uint32_t n) { return b->f->blocks.items[0]->params.items[n]; }

/* Each misuse is one refusal of kind BUG and gives something to go on with. */
static void refused(OneCx *cx, uint32_t *mark, bool gives_value, const IrValue *got, int line) {
    bool one = cx->refusals.count > *mark && cx->refusals.items[*mark].why == ONE_WHY_BUG;
    if (!CHECK(one && (!gives_value || (got && got->ty->kind == TY_UNKNOWN)))) fprintf(stderr, "    line %d\n", line);
    *mark = cx->refusals.count;
}
#define REFUSED(value) refused(cx, &mark, true, (value), __LINE__)
#define REFUSED_ACTION(call) ((call), refused(cx, &mark, false, NULL, __LINE__))

static void builder(void) {
    OneCx *cx = world_new();
    IrModule *m = ir_module_new(cx);
    IrFunc *f = function(m, "f", "@convention(thin) (@owned M.C, @guaranteed M.S, @inout Swift.Int) -> @owned M.C");
    IrFunc *g = function(m, "g", "@convention(thin) (@guaranteed M.C) -> (Swift.Int, @error any Swift.Error)");
    CHECK(ir_find_func(m, "g") == g && ir_find_func(m, "h") == NULL);
    CHECK(ir_func(m, "g", IR_PUBLIC, g->sig, NULL) == g);
    IrB b = ir_builder(f);
    IrValue *object = entry(&b, 0), *pair = entry(&b, 1), *number = entry(&b, 2);
    CHECK(object->own == IR_OWNED && pair->own == IR_GUARANTEED && number->is_addr);
    IrValue *n = irb_load(&b, number, IR_F_COPY);
    CHECK(n->own == IR_NONE && n->def->at.flags == IR_F_TRIVIAL);
    IrValue *field = irb_field(&b, pair, world_named("M.S.s"));
    CHECK(field->own == IR_GUARANTEED && field->ty == world_ty(cx, "Swift.String"));
    IrValue *address = irb_field(&b, object, world_named("M.C.n"));
    CHECK(address->is_addr && address->def->op == IR_REF_ELEMENT_ADDR_OP);
    CHECK(irb_copy(&b, n) == n);
    uint32_t used = object->uses;
    IrValue *second = irb_copy(&b, object);
    CHECK(object->uses == used + 1 && second->own == IR_OWNED);
    IrValue *parts[2] = {n, irb_copy(&b, field)};
    IrValue *made = irb_struct(&b, world_ty(cx, "M.S"), parts, 2);
    CHECK(made->own == IR_OWNED);
    uint32_t count = 0;
    IrValue *const *apart = irb_destructure(&b, made, &count);
    CHECK(count == 2 && apart[0]->own == IR_NONE && apart[1]->own == IR_OWNED);
    irb_destroy(&b, apart[1]);
    CHECK(one_clean_since(cx, 0) && !f->refused);

    uint32_t mark = one_mark(cx);
    REFUSED(irb_load(&b, object, IR_F_COPY));
    REFUSED(irb_field(&b, pair, world_named("M.C.n")));
    REFUSED(irb_struct(&b, world_ty(cx, "M.S"), parts, 1));
    REFUSED(irb_elem(&b, pair, 0));
    REFUSED(irb_enum(&b, world_ty(cx, "M.E"), world_named("M.E.a"), NULL));
    REFUSED(irb_cast(&b, IR_UPCAST_OP, NULL, world_ty(cx, "M.C")));
    REFUSED(irb_apply(&b, irb_func_ref(&b, g), NULL, NULL, 0, IR_F_NOTHROW));
    REFUSED(irb_apply(&b, irb_func_ref(&b, g), NULL, &object, 1, 0));             /* it can throw */
    REFUSED(irb_apply(&b, irb_func_ref(&b, g), NULL, &object, 1, IR_F_NOTHROW | IR_F_AWAIT));
    REFUSED(irb_global_addr(&b, NULL, false));
    REFUSED_ACTION(irb_store(&b, object, object, IR_F_INIT));
    REFUSED_ACTION(irb_destroy(&b, pair));
    REFUSED_ACTION(irb_return(&b, NULL));
    CHECK(f->refused);

    b = ir_builder(function(m, "again", "@convention(thin) (@guaranteed M.C) -> Swift.Int"));
    mark = one_mark(cx);
    IrBlock *ok = irb_block(&b), *bad_end = irb_block(&b);
    IrValue *result = irb_param(&b, ok, world_ty(cx, "Swift.Int"), false, IR_NONE);
    IrValue *error = irb_param(&b, bad_end, world_ty(cx, "any Swift.Error"), false, IR_OWNED);
    IrValue *callee = irb_func_ref(&b, g), *argument = entry(&b, 0);
    irb_try_apply(&b, callee, NULL, &argument, 1, 0, ok, bad_end);
    CHECK(!irb_reachable(&b));
    IrValue *nowhere = irb_int(&b, world_ty(cx, "Builtin.Int64"), 1);
    CHECK(nowhere && nowhere->ty == world_ty(cx, "Builtin.Int64") && nowhere->def->block == NULL);
    irb_at(&b, bad_end);
    irb_destroy(&b, error);
    irb_unreachable(&b);
    irb_at(&b, ok);
    irb_return(&b, result);
    CHECK(one_clean_since(cx, mark) && !b.f->refused);
    const IrInst *call = b.f->blocks.items[0]->last;
    CHECK(call->op == IR_TRY_APPLY_OP && ir_own_operands(call) == 2 && call->operand_count == 2);
    CHECK(ir_may_call(call) && !ir_may_suspend(call) && !ir_may_yield(call));
    world_free(cx);
}

static void edges_and_edits(void) {
    OneCx *cx = world_new();
    IrModule *m = ir_module_new(cx);
    IrB b = ir_builder(function(m, "f", "@convention(thin) (Builtin.Int1, Builtin.Int64) -> Builtin.Int64"));
    IrValue *flag = entry(&b, 0), *n = entry(&b, 1);
    const Ty *word = n->ty;
    IrBlock *yes = irb_block(&b), *no = irb_block(&b), *end = irb_block(&b);
    IrValue *a = irb_param(&b, yes, word, false, IR_NONE), *c = irb_param(&b, yes, word, false, IR_NONE);
    IrValue *d = irb_param(&b, no, word, false, IR_NONE), *e = irb_param(&b, end, word, false, IR_NONE);
    IrValue *one = irb_int(&b, word, 1), *two = irb_int(&b, word, 2);
    IrSucc succs[2] = {{yes, 1, 2}, {no, 3, 1}};
    IrValue *operands[4] = {flag, one, n, n};
    IrInst *branch = irb_inst(&b, IR_COND_BR_OP, operands, 4, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    CHECK(ir_own_operands(branch) == 1 && n->uses == 2);
    irb_at(&b, yes);
    IrValue *sum = irb_builtin(&b, "add_Int64", NULL, word, (IrValue *[]){a, c}, 2);
    irb_br(&b, end, &sum, 1);
    irb_at(&b, no);
    irb_br(&b, end, &d, 1);
    irb_at(&b, end);
    irb_return(&b, e);
    CHECK(one_clean_since(cx, 0));

    IrValue **by = ONE_NEW_N(cx->scratch, IrValue *, b.f->value_count);
    by[n->id] = two;
    by[c->id] = a;
    ir_replace_uses(b.f, by);
    CHECK(n->uses == 0 && two->uses == 2 && a->uses == 2 && c->uses == 0 && branch->operands[2] == two);
    IrInst *extra = ir_insert_before(sum->def, IR_BUILTIN_OP, (IrValue *[]){a, a}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("mul_Int64")}, &word, 1);
    CHECK(extra->next == sum->def && yes->first == extra && a->uses == 4);
    ir_remove(extra);
    CHECK(yes->first == sum->def && a->uses == 2 && sum->def->prev == NULL);

    uint32_t mark = one_mark(cx);
    b = ir_builder(function(m, "h", "@convention(thin) (Builtin.Int1) -> ()"));
    flag = entry(&b, 0);
    IrBlock *to = irb_block(&b);
    IrSucc wrong[2] = {{to, 1, 0}, {to, 0, 0}};
    REFUSED_ACTION(irb_inst(&b, IR_COND_BR_OP, &flag, 1, &(IrAttrs){.succs = wrong, .succ_count = 2}, NULL, 0));
    world_free(cx);
}

/* ---- Signatures and builtins ---- */

static const IrSig *sig_of(OneCx *cx, const char *text) {
    const char *why = NULL;
    const IrSig *sig = ir_parse_sig(cx, &text, &why);
    if (!CHECK(sig != NULL && !*text)) fprintf(stderr, "    %s\n", why ? why : text);
    return sig;
}
static void signatures(void) {
    OneCx *cx = world_new();
    const IrSig *generic = sig_of(cx, "@convention(method) <$0_0, $0_1 where $0_0: M.P> (@in_guaranteed $0_0, "
                                      "@guaranteed M.Box<$0_1>) -> (@out $0_1, @error any Swift.Error)");
    const char *text = "<M.S, Swift.Int>", *why = NULL;
    const Substs *subs = ty_parse_substs(cx, &text, generic->generics, NULL, &why);
    CHECK(subs != NULL);
    const IrSig *of_call = ir_sig_subst(cx, generic, subs, NULL);
    CHECK(of_call == sig_of(cx, "@convention(method) (@in_guaranteed M.S, @guaranteed M.Box<Swift.Int>) -> "
                                "(@out Swift.Int, @error any Swift.Error)"));
    CHECK(ir_sig_subst(cx, of_call, NULL, NULL) == of_call);
    CHECK(ir_sig_indirect_results(generic) == 1 && ir_sig_first_param(generic) == 1 && ir_sig_self(generic) == 1);
    CHECK(sig_of(cx, "@convention(c) (Swift.Int) -> ()") != sig_of(cx, "@convention(c) (@c_signed Swift.Int) -> ()"));
    CHECK(sig_of(cx, "@c_fixed(1) @convention(c) (Swift.Int) -> ()") ==
          sig_of(cx, "@c_fixed(1) @convention(c) (Swift.Int) -> ()"));
    CHECK(sig_of(cx, "@convention(c) (@c_auto Swift.Int) -> ()") == sig_of(cx, "@convention(c) (Swift.Int) -> ()"));
    static const struct { const char *name; IrBuiltin is; } builtins[] = {
        {"add_Int64", IR_BI_ADD}, {"sadd_with_overflow_Int64", IR_BI_SADD_O}, {"cmp_slt_Word", IR_BI_CMP},
        {"nothing_like_it", IR_BI_NONE}, {"", IR_BI_NONE}, {"add", IR_BI_NONE},
    };
    for (uint32_t i = 0; i < sizeof builtins / sizeof *builtins; i++) {
        CHECK(ir_find_builtin(sv_from_cstr(builtins[i].name)) == builtins[i].is);
    }
    for (uint32_t i = 1; i < IR_BI_COUNT; i++) {
        size_t len = strlen(ir_builtins[i].name);
        if (ir_builtins[i].name[len - 1] == '*') continue;
        CHECK(ir_find_builtin(sv_from_cstr(ir_builtins[i].name)) == (IrBuiltin)i);
    }
    world_free(cx);
}

/* ---- Speed ---- */

static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* Functions of 40 blocks with 25 instructions each. */
static void build_much(IrModule *m, uint32_t count) {
    OneCx *cx = m->cx;
    const IrSig *sig = sig_of(cx, "@convention(thin) (@guaranteed M.C, Builtin.Int64) -> Builtin.Int64");
    const Ty *word = world_ty(cx, "Builtin.Int64"), *pair = world_ty(cx, "(Builtin.Int64, Builtin.Int1)");
    const Dcl *next = world_named("M.C.next");
    for (uint32_t made = 0, f = 0; made < count; f++) {
        IrFunc *self = ir_func(m, one_printf(cx->arena, "$s1M4func%uyS2iF", f), IR_HIDDEN, sig, NULL);
        IrB b = ir_builder(self);
        IrValue *object = entry(&b, 0), *n = entry(&b, 1), *truth = irb_int(&b, world_ty(cx, "Builtin.Int1"), -1);
        for (uint32_t block = 0; block < 40; block++) {
            for (uint32_t i = 0; i < 3; i++) {
                IrValue *args[3] = {n, irb_int(&b, word, (int64_t)i), truth};
                IrValue *sum = irb_builtin(&b, "sadd_with_overflow_Int64", NULL, pair, args, 3);
                n = irb_elem(&b, sum, 0);
                irb_cond_fail(&b, irb_elem(&b, sum, 1), "arithmetic overflow");
            }
            IrValue *copy = irb_load(&b, irb_field(&b, object, next), IR_F_COPY);
            irb_destroy(&b, copy);
            IrValue *args[2] = {object, n};
            n = irb_apply(&b, irb_func_ref(&b, self), NULL, args, 2, 0);
            IrBlock *to = irb_block(&b);
            IrValue *passed = irb_param(&b, to, word, false, IR_NONE);
            irb_br(&b, to, &n, 1);
            irb_at(&b, to);
            n = passed;
            made += 21;
        }
        irb_return(&b, n);
    }
}
static uint32_t count_instructions(const IrModule *m) {
    uint32_t n = 0;
    for (uint32_t f = 0; f < m->funcs.count; f++) {
        for (uint32_t b = 0; b < m->funcs.items[f]->blocks.count; b++) {
            for (const IrInst *i = m->funcs.items[f]->blocks.items[b]->first; i; i = i->next) n++;
        }
    }
    return n;
}
static void speed(uint32_t count) {
    OneCx *cx = world_new();
    IrModule *m = ir_module_new(cx);
    double t0 = seconds();
    build_much(m, count);
    double t1 = seconds();
    const char *text = print_text(cx, m);
    double t2 = seconds();
    IrModule *back = read_text(cx, text);
    double t3 = seconds();
    if (CHECK(back != NULL)) CHECK(strcmp(print_text(cx, back), text) == 0);
    printf("%u instructions, %zu MB: built in %.3f s, printed in %.3f s, read in %.3f s\n", count_instructions(m),
           strlen(text) >> 20, t1 - t0, t2 - t1, t3 - t2);
    world_free(cx);
}

int main(int argc, char **argv) {
    if (argc < 2) return fprintf(stderr, "usage: ir_test <ops.ir> [instructions]\n"), 2;
    OneCx *cx = world_new();
    if (!strcmp(argv[1], "-p") && argc > 2) {
        IrModule *m = read_text(cx, read_file(argv[2]));
        if (m) fputs(print_text(cx, m), stdout);
        return m == NULL;
    }
    char *text = read_file(argv[1]);
    round_trip(cx, text);
    world_free(cx);
    if (argc > 2) { speed((uint32_t)strtoul(argv[2], NULL, 10)); free(text); return check_done("speed"); }
    refusals();
    builder();
    edges_and_edits();
    signatures();
    damaged(text, 3000);
    free(text);
    return check_done("ir");
}
