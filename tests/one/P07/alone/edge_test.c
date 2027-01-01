/*
 * edge_test.c: IR at its edges: every attribute of every instruction with odd values, random signatures, odd and huge
 * texts. What cannot be written has to be refused by the reader; nothing may be lost in silence.
 *
 *     edge_test <ops.ir>            all but the huge ones
 *     edge_test <ops.ir> <size>     the huge ones, with their times
 */
#include "compare.h"

static uint64_t seed = 11;
static uint32_t below(uint32_t n) {
    seed = seed * 6364136223846793005u + 1442695040888963407u;
    return (uint32_t)(seed >> 33) % n;
}
static bool coin(void) { return below(2) != 0; }

/* ---- Signatures ---- */

static const Ty *some_type(OneCx *cx, uint32_t depth);

static IrSlotTy some_slot(OneCx *cx, const IrConv *convs, uint32_t count, uint32_t depth) {
    IrSlotTy s = {.ty = some_type(cx, depth), .conv = convs[below(count)], .isolated = !below(8), .sending = !below(8)};
    /* An object without a word is trivial, one with a word is not. */
    bool trivial = tl_class(cx, s.ty, NULL).trivial;
    if ((s.conv == IR_IN_TRIVIAL || s.conv == IR_OUT_TRIVIAL) && !trivial) {
        s.conv = s.conv == IR_IN_TRIVIAL ? IR_IN_GUARANTEED : IR_OUT_OWNED;
    }
    return s;
}

static AbiForeignSlot some_foreign(OneCx *cx) {
    AbiForeignSlot f = {.kind = (AbiForeignKind)below(5), .member_count = below(3)};
    AbiPiece *p = ONE_NEW_N(cx->arena, AbiPiece, 3);
    for (uint32_t i = 0; i < f.member_count; i++) {
        p[i] = (AbiPiece){.offset = below(70000), .size = (uint8_t)below(256), .width = (uint8_t)below(256),
                          .bits = (uint8_t)below(256), .cls = (AbiClass)below(4), .sign_extend = coin(),
                          .zero_extend = coin()};
    }
    f.members = p;
    return f;
}

static const IrSig *some_sig(OneCx *cx, uint32_t depth) {
    static const IrConv in[] = {IR_IN_OWNED, IR_IN_GUARANTEED, IR_IN_TRIVIAL, IR_INDIRECT_IN, IR_INDIRECT_IN_GUARANTEED,
                                IR_INDIRECT_INOUT, IR_INDIRECT_ALIASABLE, IR_PACK_GUARANTEED, IR_PACK_OWNED,
                                IR_PACK_INOUT};
    static const IrConv out[] = {IR_OUT_OWNED, IR_OUT_TRIVIAL, IR_OUT_UNOWNED, IR_OUT_AUTORELEASED,
                                 IR_OUT_INNER_POINTER, IR_INDIRECT_OUT, IR_PACK_OUT};
    static const IrConv failed[] = {IR_OUT_OWNED, IR_OUT_TRIVIAL, IR_INDIRECT_OUT};
    IrSlotTy params[4], results[4], yields[4], error;
    AbiForeignSlot c_params[4];
    IrSig s = {.rep = (IrRep)below(IR_REP_KEYPATH_HASH + 1), .coro = (IrCoro)below(3), .async = coin(),
               .sendable = coin(), .noescape = coin(), .pseudogeneric = !below(4), .erased_iso = !below(4),
               .param_count = below(4), .result_count = below(4), .yield_count = below(3),
               .params = params, .results = results, .yields = yields};
    for (uint32_t i = 0; i < 4; i++) {
        params[i] = some_slot(cx, in, 10, depth);
        results[i] = some_slot(cx, out, 7, depth);
        yields[i] = some_slot(cx, in, 10, depth);
        c_params[i] = some_foreign(cx);
    }
    error = some_slot(cx, failed, 3, depth);
    if (coin()) s.error = &error;
    s.caller_iso = s.param_count && !below(4);
    if (s.rep == IR_REP_WITNESS && coin()) s.witness_proto = world_named("M.P");
    AbiForeign f = {.params = coin() ? c_params : NULL, .fixed_args = below(3), .variadic = coin(),
                    .result = some_foreign(cx)};
    if (s.rep == IR_REP_C || s.rep == IR_REP_BLOCK || s.rep == IR_REP_OBJC_METHOD) s.foreign = coin() ? &f : NULL;
    return ir_sig(cx, &s);
}

static const Ty *some_type(OneCx *cx, uint32_t depth) {
    static const char *const names[] = {
        "Swift.Int", "M.C", "M.S", "()", "(Swift.Int, M.C)", "(a: M.C, bb1: Swift.Int)", "any M.P", "any Swift.Error",
        "$0_0", "@thick M.C.Type", "@objc_metatype M.C.Type", "@thick any M.P.Type", "Swift.Optional<M.C>",
        "@sil_weak Swift.Optional<M.C>", "@sil_unowned M.C", "M.Box<(Swift.Int) -> M.C>", "AnyObject", "M.Oops",
        "@opaque(M.shape(), 0)", "Pack{Swift.Int, M.C}", "any M.P & M.Obj", "@dynamic_self M.C",
    };
    if (depth && !below(5)) return ty_lfunc(cx, some_sig(cx, depth - 1));
    if (depth && !below(20)) return ty_block_storage(cx, ty_lfunc(cx, some_sig(cx, depth - 1)));
    if (depth && !below(20)) return ty_optional(cx, ty_lfunc(cx, some_sig(cx, depth - 1)));
    return world_ty(cx, names[below(sizeof names / sizeof *names)]);
}

static void random_signatures(uint32_t rounds) {
    OneCx *cx = world_new();
    uint32_t lost = 0;
    for (uint32_t r = 0; r < rounds; r++) {
        const IrSig *sig = some_sig(cx, 2);
        CHECK(ir_sig(cx, sig) == sig);
        OneText t = {.arena = cx->arena};
        ir_print_sig(&t, sig);
        const char *text = t.items, *why = NULL;
        const IrSig *back = ir_parse_sig(cx, &text, &why);
        if (!CHECK(back == sig && !*text) && lost++ < 6) {
            fprintf(stderr, "    %s\n    %s\n", t.items, why ? why : back ? "another one" : "no reason");
            if (back) { t.count = 0; ir_print_sig(&t, back); fprintf(stderr, "    %s\n", t.items); }
        }
    }
    world_free(cx);
}

/* ---- Deep ones ---- */

static void nested_signatures(uint32_t depth) {
    OneCx *cx = world_new();
    const Ty *inner = world_ty(cx, "M.C");
    IrSlotTy param = {.ty = inner, .conv = IR_IN_GUARANTEED};
    const IrSig *sig = NULL;
    for (uint32_t i = 0; i < depth; i++) {
        sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .param_count = 1, .params = &param});
        param = (IrSlotTy){.ty = ty_lfunc(cx, sig), .conv = IR_IN_TRIVIAL};
    }
    OneText t = {.arena = cx->arena};
    ir_print_sig(&t, sig);
    const char *text = t.items, *why = NULL;
    CHECK(ir_parse_sig(cx, &text, &why) == sig && !*text);
    world_free(cx);
}

/* ---- Every attribute of every instruction, changed ---- */

static IrInst *inst_number(const IrModule *m, uint32_t n) {
    for (uint32_t f = 0; f < m->funcs.count; f++) {
        for (uint32_t b = 0; b < m->funcs.items[f]->blocks.count; b++) {
            for (IrInst *i = m->funcs.items[f]->blocks.items[b]->first; i; i = i->next) if (!n--) return i;
        }
    }
    return NULL;
}

static const Substs *int_for_t(OneCx *cx) {
    const char *text = "<$0_0>", *why = NULL;
    return ty_substs(cx, ty_parse_sig(cx, &text, &why), &(const Ty *){world_ty(cx, "Swift.Int")}, NULL);
}

static void set_number(IrInst *i, uint64_t number) {
    i->at.number = number;
    if (i->op == IR_UNCHECKED_OWNERSHIP_OP && number <= IR_UNOWNED && i->operands[0]->own != IR_NONE) {
        i->results[0]->own = (IrOwn)number;
    }
    if (i->op != IR_METATYPE_OP || number > TY_META_OBJC) return;
    i->results[0]->ty = ty_metatype_as(i->block->func->module->cx, i->at.ty, (TyMetaRep)number);
}

/* What is changed. false: there is nothing more. */
static bool change(IrInst *i, uint32_t which) {
    static const uint32_t flags[] = {
        IR_F_TAKE, IR_F_COPY, IR_F_INIT, IR_F_ASSIGN, IR_F_TRIVIAL, IR_F_OBJC, IR_F_DYNAMIC, IR_F_ON_STACK, IR_F_NOTHROW,
        IR_F_AWAIT, IR_F_ALLOCATING, IR_F_MUTABLE, IR_F_EXACT, IR_F_THROWS, IR_F_NOESCAPE, IR_F_IMPLICIT,
        IR_F_ISOLATED_ANY, 1u << 31,
    };
    static const uint64_t numbers[] = {0, 1, 2, 3, 4, 5, 255, 1u << 16, 0xFFFFFFFFu, UINT64_MAX};
    static const char *const texts[] = {"", "\"", "\\", "bb1: %2 // }\n}", "\x01\x7f\xff", "a\0b", ", loc 1:2"};
    enum { FLAGS = sizeof flags / sizeof *flags, NUMBERS = sizeof numbers / sizeof *numbers,
           TEXTS = sizeof texts / sizeof *texts };
    const char *uses = ir_op_info[i->op].attributes;
    if (which < FLAGS) {
        i->at.flags ^= flags[which];
        if (i->op == IR_PARTIAL_APPLY_OP) i->results[0]->own = i->at.flags & IR_F_ON_STACK ? IR_NONE : IR_OWNED;
        return true;
    }
    which -= FLAGS;
    if (which < NUMBERS) { if (strchr(uses, 'N')) set_number(i, numbers[which]); return true; }
    which -= NUMBERS;
    if (which < TEXTS) {
        if (strchr(uses, 'X')) i->at.text = sv_make(texts[which], which == 5 ? 3 : (uint32_t)strlen(texts[which]));
        return true;
    }
    which -= TEXTS;
    switch (which) {
    case 0: i->loc = (SrcLoc){.line = 7, .col = 9}; return true;
    case 1: i->loc = (SrcLoc){.line = UINT32_MAX, .col = 0}; i->at.flags |= IR_F_IMPLICIT; return true;
    case 2: if (strchr(uses, 'I')) i->at.index = 5; return true;
    case 3: if (strchr(uses, 'S')) i->at.subs = i->at.subs ? NULL : int_for_t(i->block->func->module->cx); return true;
    default: return false;
    }
}

/* Changed, printed and read: either the reader refuses the text or it gives the same instruction. */
static void mutations(const char *text) {
    uint32_t seen[IR_OP_COUNT] = {0}, shown = 0;
    for (uint32_t n = 0;; n++) {
        IrOp op = IR_OP_NONE;
        for (uint32_t which = 0;; which++) {
            OneCx *cx = world_new();
            IrInst *i = inst_number(read_text(cx, text), n);
            if (!i) { world_free(cx); return; }
            op = i->op;
            if (seen[op] >= 2 || !change(i, which)) { world_free(cx); break; }
            const IrFunc *f = i->block->func;
            const char *printed = print_text(cx, f->module), *why = NULL;
            const IrModule *m = ir_parse(cx, printed, &why);
            const IrInst *j = m ? inst_number(m, n) : NULL;
            bool same = !m || (same_inst(i, j) && i->loc.line == j->loc.line && i->loc.col == j->loc.col);
            if (!CHECK(same) && shown++ < 40) {
                fprintf(stderr, "    %s, change %u: flags %x number %llx, read as flags %x number %llx\n",
                        ir_op_info[op].name, which, i->at.flags, (unsigned long long)i->at.number, j->at.flags,
                        (unsigned long long)j->at.number);
            }
            world_free(cx);
        }
        seen[op]++;
    }
}

/* ---- Functions and globals with all their properties ---- */

static void properties(void) {
    static const char *const names[] = {"f", "$s1M1fyyF", "a b", "", "\"q\"", "caf\xc3\xa9", "x//y", "-[C a:]", "a\nb", "\\"};
    OneCx *cx = world_new();
    const char *sig_text = "@convention(thin) () -> ()", *why = NULL;
    const IrSig *sig = ir_parse_sig(cx, &sig_text, &why);
    for (uint32_t r = 0; r < 3000; r++) {
        IrModule *m = ir_module_new(cx);
        IrFunc *f = ir_func(m, names[below(10)], (IrLinkage)below(7), sig, NULL);
        if (coin()) { IrB b = ir_builder(f); irb_return(&b, NULL); }
        f->is_thunk = coin(); f->is_transparent = coin(); f->is_dynamic_replaceable = coin(); f->refused = coin();
        f->stage = (IrStage)below(2);
        if (coin()) f->loc = (SrcLoc){.line = 3, .col = 4};
        if (coin()) f->end = (SrcLoc){.line = 5, .col = 6};
        if (coin()) f->generics = ty_parse_sig(cx, &(const char *){"<$0_0>"}, &why);
        if (coin()) f->decl = world_named(coin() ? "M.C.n" : "M.shape()");
        IrGlobal *g = ir_global(m, one_printf(cx->arena, "g%s", names[below(10)]), (IrLinkage)below(7),
                                world_ty(cx, "M.S"), coin() ? world_named("M.counter") : NULL);
        g->is_let = coin(); g->is_static = coin(); g->is_declaration = coin();
        if (coin()) g->addressor = f;
        if (coin()) g->init_once = f;
        if (coin()) g->token = names[below(10)];
        if (coin()) { g->bytes = (const uint8_t *)"\0\xff\"\\"; g->byte_count = 4; }
        const char *printed = print_text(cx, m);
        const IrModule *n = ir_parse(cx, printed, &why);
        if (!CHECK(n != NULL)) { fprintf(stderr, "    %s\n%s", why, printed); break; }
        const IrFunc *f2 = n->funcs.items[0];
        const IrGlobal *g2 = n->globals.items[0];
        bool same = same_func(f, f2) && f->refused == f2->refused && f->loc.line == f2->loc.line &&
                    f->end.col == f2->end.col && f->is_dynamic_replaceable == f2->is_dynamic_replaceable &&
                    g->linkage == g2->linkage && g->is_let == g2->is_let && g->is_static == g2->is_static &&
                    g->is_declaration == g2->is_declaration && g->byte_count == g2->byte_count &&
                    !g->addressor == !g2->addressor && !g->init_once == !g2->init_once && g->decl == g2->decl &&
                    (g->token ? g2->token && !strcmp(g->token, g2->token) : !g2->token) && !strcmp(g->symbol, g2->symbol) &&
                    (!g->byte_count || !memcmp(g->bytes, g2->bytes, g->byte_count));
        if (!CHECK(same)) { fprintf(stderr, "%s%s", printed, print_text(cx, n)); break; }
        CHECK(!strcmp(printed, print_text(cx, n)));
    }
    world_free(cx);
}

/* ---- Odd texts ---- */

#define F "sil [ossa] @f : $@convention(thin) (Builtin.Int1, @owned M.C) -> () {\n"
typedef struct Case { const char *text; const char *want; } Case;     /* want: NULL: it is read; else the refusal begins so */
static const Case odd[] = {
    {"", NULL}, {"\n\n  // nothing\n", NULL}, {"// no end of line", NULL},
    {"sil @f : $@convention(thin) () -> ()", NULL},
    {"decls { struct A {} }\ndecls { struct B {} }\n", "2:"},
    {"decls { /* } */ struct A {} }\n", NULL},
    {"decls { func f(_ s: Swift.String = \"\"\"\n } \" }\n \"\"\") }\n", NULL},
    {"sil @\"a\\x00b\" : $@convention(thin) () -> ()\n", "1:"},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\r\n  destroy_value %1\r\n  return\r\n}\r\n", NULL},
    {F "bb0(%a : $Builtin.Int1, %4000000000 : @owned $M.C):\n  destroy_value %4000000000 : $M.C // x\n  return\n}", NULL},
    {F "bb0(%0 : $Builtin.Int1, %00 : @owned $M.C):\n  destroy_value %00\n  return\n}", NULL},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  br bb2\nbb3:\n  destroy_value %2\n  return\nbb2:\n"
       "  %2 = move_value %1\n  br bb3\n}", NULL},                                       /* order of the text */
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  br bb1\nbb1:\n  br bb1\nbb2:\n  br bb3\nbb3:\n  br bb2\n}", NULL},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  br bb1\nbb1:\n  destroy_value %3\n  return\nbb2:\n"
       "  %3 = move_value %1\n  br bb1\n}", "5:"},                                       /* not on every way */
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  %1 = move_value %1\n  return\n}", "3:"},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  %2 = move_value %1 junk\n  return\n}", "3:"},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\nbb0:\n  return\n}", "3:"},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  br bb2000\nbb2000:\n  br bb1023\nbb1023:\n  br bb2000\n}", NULL},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  %2000 = move_value %1\n  %1023 = move_value %2000\n"
       "  %2000 = move_value %1023\n  return\n}", "5:"},                 /* taken, although the list has grown to it */
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  destroy_value [implicit] %1, loc 3:4\n  return [implicit], loc 4:5\n}", NULL},
    {F "}\n", NULL}, {F "}", NULL}, {F "  return\n}\n", "2:"},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  destroy_value [flags=0x100000000] %1\n  return\n}", "3:"},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  destroy_value [flags=0x1] %1\n  return\n}", "3:"},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  destroy_value %1, loc 4294967296:1\n  return\n}", "3:"},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  %2 = begin_borrow %1\n  end_borrow %1\n  return\n}", "4:"},
    {F "bb0(%0 : $Builtin.Int1, %1 : @owned $M.C):\n  %2 = tuple $(bb1: Builtin.Int1, bb2: Builtin.Int1) (%0, %0)\n"
       "  cond_br %0, bb1, bb2\nbb1:\n  %3 = tuple_extract %2, 1\n  return\nbb2:\n  return\n}", NULL},
    {"sil_global @g : $Swift.Int, bytes \"0\"\n", "1:"},
    {"sil_global [addressor=@nobody] @g : $Swift.Int\n", "1:"},
    {"sil_global @g : $Swift.Int\nsil @g : $@convention(thin) () -> ()\n", "2:"},
    {"sil_keypath 1 $M.C to $Swift.Int {\n}\n", "1:"},
    {"sil_keypath 0 $M.C to $Swift.Int {\n}\n", NULL},
    {"sil_keypath 0 $M.C to $Swift.Int {\n  stored : $Swift.Int, args ($Swift.Int) conforms ()\n}\n", "2:"},
};

/* ---- What the builder has to refuse ---- */

#define T0 "sil [ossa] @g : $@convention(thin) (@inout M.C, @inout Swift.Int, @owned M.C, Swift.Int, @guaranteed M.C) -> () {\n" \
    "bb0(%0 : $*M.C, %1 : $*Swift.Int, %2 : @owned $M.C, %3 : $Swift.Int, %4 : @guaranteed $M.C):\n"
#define T1 "\n  unreachable\n}\n"
#define OPAQUE "opaque @\"M.shape()\" { \"M.C\" }\n" \
    "sil [ossa] @h : $@convention(thin) (@owned (a: @opaque(M.shape(), 0), b: Swift.Int)) -> () {\n"
static const Case ways[] = {
    {OPAQUE "bb0(%0 : @owned $(a: M.C, b: Swift.Int)):\n  destroy_value %0\n  return\n}\n", NULL},
    {OPAQUE "bb0(%0 : @owned $(b: M.C, a: Swift.Int)):\n  destroy_value %0\n  return\n}\n", "3:"},
    {T0 "  %5 = load [take] %0" T1, NULL},          {T0 "  %5 = load [trivial] %1" T1, NULL},
    {T0 "  %5 = load %0" T1, "3:"},                 {T0 "  %5 = load [take] [copy] %0" T1, "3:"},
    {T0 "  %5 = load [trivial] %0" T1, "3:"},       {T0 "  %5 = load [copy] %1" T1, "3:"},
    {T0 "  store %2 to [assign] %0" T1, NULL},      {T0 "  store %3 to [trivial] %1" T1, NULL},
    {T0 "  store %2 to %0" T1, "3:"},               {T0 "  store %2 to [init] [assign] %0" T1, "3:"},
    {T0 "  store %2 to [trivial] %0" T1, "3:"},     {T0 "  store %3 to [init] %1" T1, "3:"},
    {T0 "  %5 = function_ref @h : $@convention(thin) (@owned M.C) -> ()\n"
        "  %6 = partial_apply %5(%2) : $@convention(thin) (@owned M.C) -> ()" T1, NULL},
    {T0 "  %5 = function_ref @h : $@convention(thin) (@guaranteed M.C) -> ()\n"
        "  %6 = partial_apply %5(%4) : $@convention(thin) (@guaranteed M.C) -> ()" T1, "4:"},
    {T0 "  %5 = function_ref @h : $@convention(thin) (@guaranteed M.C) -> ()\n"
        "  %6 = partial_apply [on_stack] %5(%4) : $@convention(thin) (@guaranteed M.C) -> ()" T1, NULL},
    {T0 "  %5 = function_ref @h : $@convention(thin) () -> ()\n"
        "  try_apply %5() : $@convention(thin) () -> (), normal bb1, error bb2\nbb1:\n  unreachable\n"
        "bb2(%6 : @owned $any Swift.Error):" T1, "4:"},
    {T0 "  %5 = function_ref @h : $@convention(thin) () -> ()\n"
        "  %6 = begin_apply %5() : $@convention(thin) () -> ()" T1, "4:"},
    {T0 "  %5 = function_ref @h : $@yield_once @convention(thin) () -> (@yields Swift.Int)\n"
        "  apply %5() : $@yield_once @convention(thin) () -> (@yields Swift.Int)" T1, "4:"},
    {T0 "  %5 = alloc_stack $@sil_weak Swift.Optional<M.C>\n  %6 = load_ref [flags=0x2] %5\n"
        "  store_ref %6 to [flags=0x8] %5" T1, "5:"},
    {T0 "  %5 = alloc_stack $@sil_weak Swift.Optional<M.C>\n  %6 = load_ref [flags=0x2] %5\n"
        "  store_ref [flags=0x8] %6 to %5" T1, NULL},
    {T0 "  %5 = function_ref @h : $@convention(thin) () -> ()\n  apply [flags=0x200] %5() : $@convention(thin) () -> ()"
        T1, "4:"},
};

static void read_all(const Case *odd, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        OneCx *cx = world_new();
        const char *why = NULL;
        IrModule *m = ir_parse(cx, odd[i].text, &why);
        bool ok = odd[i].want ? !m && why && !strncmp(why, odd[i].want, strlen(odd[i].want)) : m != NULL;
        if (!CHECK(ok)) fprintf(stderr, "    odd text %u: %s\n%s\n", i, m ? "it was read" : why, odd[i].text);
        if (m) {
            const char *printed = print_text(cx, m);
            if (!strstr(printed, "decls")) {
                IrModule *again = read_text(cx, printed);
                CHECK(again && !strcmp(print_text(cx, again), printed));
            }
        }
        world_free(cx);
    }
}

/* ---- Huge ones ---- */

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void huge(const char *name, void (*write)(OneText *, uint32_t), uint32_t n) {
    double at[2];
    for (uint32_t k = 0; k < 2; k++) {
        OneCx *cx = world_new();
        OneText t = {.arena = cx->arena};
        write(&t, k ? n : n / 8);
        double t0 = now();
        IrModule *m = read_text(cx, t.items);
        double t1 = now();
        const char *printed = m ? print_text(cx, m) : "";
        double t2 = now();
        if (CHECK(m != NULL)) {
            m = read_text(cx, printed);
            CHECK(m && !strcmp(print_text(cx, m), printed));
        }
        at[k] = t2 - t0;
        if (k) printf("%-14s %u: %u MB, read %.3f s, printed %.3f s, %.1f times the time of an eighth\n", name, n,
                      t.count >> 20, t1 - t0, t2 - t1, at[1] / at[0]);
        world_free(cx);
    }
}
static void line(OneText *t, const char *s) { irt_str(t, s); }
static void num(OneText *t, const char *before, uint32_t n, const char *after) {
    irt_str(t, before); irt_number(t, n); irt_str(t, after);
}
#define OPEN "sil [ossa] @f : $@convention(thin) (Builtin.Int64) -> () {\nbb0(%0 : $Builtin.Int64):\n"
static void one_block(OneText *t, uint32_t n) {
    line(t, OPEN);
    for (uint32_t i = 1; i < n; i++) num(t, "  %", i, " = integer_literal $Builtin.Int64, 7\n");
    line(t, "  return\n}\n");
}
static void many_blocks(OneText *t, uint32_t n) {            /* the last one first */
    line(t, OPEN "  br bb1\n");
    for (uint32_t i = n; i; i--) {
        num(t, "bb", i, ":\n");
        if (i == n) line(t, "  return\n"); else num(t, "  br bb", i + 1, "\n");
    }
    line(t, "}\n");
}
static void wide_switch(OneText *t, uint32_t n) {
    line(t, OPEN "  switch_value %0");
    for (uint32_t i = 0; i < n; i++) { num(t, ", case ", i, ": bb"); num(t, "", i + 2, ""); }
    line(t, ", default bb1\nbb1:\n  return\n");
    for (uint32_t i = 0; i < n; i++) num(t, "bb", i + 2, ":\n  br bb1\n");
    line(t, "}\n");
}
static void wide_edge(OneText *t, uint32_t n) {
    line(t, OPEN "  br bb1(%0");
    for (uint32_t i = 1; i < n; i++) line(t, ", %0");
    line(t, ")\nbb1(%x : $Builtin.Int64");
    for (uint32_t i = 1; i < n; i++) num(t, ", %y", i, " : $Builtin.Int64");
    line(t, "):\n  return\n}\n");
}
static void wide_tuple(OneText *t, uint32_t n) {
    line(t, OPEN "  %1 = tuple (%0");
    for (uint32_t i = 1; i < n; i++) line(t, ", %0");
    line(t, ")\n  return\n}\n");
}
static void many_functions(OneText *t, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        num(t, "sil [ossa] @f", i, " : $@convention(thin) (Builtin.Int64) -> () {\nbb0(%named : $Builtin.Int64):\n");
        num(t, "  %f = function_ref @f", n - 1 - i, " : $@convention(thin) (Builtin.Int64) -> ()\n");
        line(t, "  apply %f(%named) : $@convention(thin) (Builtin.Int64) -> ()\n  return\n}\n");
    }
}
static void many_names(OneText *t, uint32_t n) {             /* one large function with names, then small ones */
    line(t, OPEN);
    for (uint32_t i = 1; i < n; i++) num(t, "  %v", i, " = integer_literal $Builtin.Int64, 7\n");
    line(t, "  return\n}\n");
    for (uint32_t i = 0; i < n / 8; i++) {
        num(t, "sil [ossa] @g", i, " : $@convention(thin) (Builtin.Int64) -> () {\nbb0(%v : $Builtin.Int64):\n  return\n}\n");
    }
}
static void many_params(OneText *t, uint32_t n) {
    line(t, "sil @f : $@convention(thin) (Swift.Int");
    for (uint32_t i = 1; i < n; i++) line(t, i % 2 ? ", @guaranteed M.C" : ", Swift.Int");
    line(t, ") -> ()\n");
}
static void long_string(OneText *t, uint32_t n) {
    line(t, OPEN "  %1 = string_literal utf8 \"");
    for (uint32_t i = 0; i < n; i++) line(t, i % 9 ? "bb1 " : "\\x00\\\"");
    line(t, "\"\n  return\n}\n");
}

int main(int argc, char **argv) {
    if (argc < 2) return fprintf(stderr, "usage: edge_test <ops.ir> [size]\n"), 2;
    if (argc > 2) {
        uint32_t n = (uint32_t)strtoul(argv[2], NULL, 10);
        huge("one block", one_block, n);
        huge("blocks", many_blocks, n);
        huge("switch", wide_switch, n);
        huge("edge", wide_edge, n);
        huge("tuple", wide_tuple, n);
        huge("functions", many_functions, n / 4);
        huge("names", many_names, n);
        huge("parameters", many_params, n);
        huge("string", long_string, n * 4);
        return check_done("huge");
    }
    char *text = read_file(argv[1]);
    read_all(odd, sizeof odd / sizeof *odd);
    read_all(ways, sizeof ways / sizeof *ways);
    properties();
    random_signatures(20000);
    nested_signatures(500);
    mutations(text);
    free(text);
    return check_done("edges");
}
