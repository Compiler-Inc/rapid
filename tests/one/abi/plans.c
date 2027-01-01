#include "fixture.h"

static void check_x(const AbiArg *a, uint32_t index, unsigned reg) {
    CHECK(a->ir_index == index && a->count == 1);
    CHECK(a->spots[0].where == ABI_X && a->spots[0].reg == reg);
}

static void native_results(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64"), *byte = ty_builtin(cx, "Int8");
    IrSlotTy arg = {.ty = word, .conv = IR_IN_TRIVIAL};
    IrSlotTy results[] = {{.ty = word, .conv = IR_INDIRECT_OUT},
                          {.ty = word, .conv = IR_INDIRECT_OUT},
                          {.ty = byte, .conv = IR_OUT_TRIVIAL}};
    IrSig sig = {.rep = IR_REP_THIN, .params = &arg, .param_count = 1,
                 .results = results, .result_count = 1};
    const IrSig *single = fx_sig(cx, &sig);
    const AbiCall *cached = abi_call(cx, single);
    CHECK(cached && cached->arg_count == 2 && cached->args[0].kind == ABI_ARG_ADDRESS);
    check_x(&cached->args[0], 0, 8);
    check_x(&cached->args[1], 1, 0);

    sig.result_count = 2;
    const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->arg_count == 3 && !c->results.count);
    for (unsigned i = 0; i < 3; ++i) check_x(&c->args[i], i, i);

    /* The two direct bytes share one return register around an @out slot. */
    results[0] = results[2];
    sig.result_count = 3;
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->arg_count == 2 && c->args[0].index == 1);
    check_x(&c->args[0], 0, 0);
    check_x(&c->args[1], 1, 1);
    CHECK(c->results.count == 2 && c->results.piece_count == 1 && c->results.size == 2);
    CHECK(c->results.spots[0].where == ABI_X && c->results.spots[0].reg == 0);
    CHECK(c->results.slots[1].index == 2 && c->results.slots[1].offset == 1);
    CHECK(c->results.slots[1].first == 0 && c->results.slots[1].count == 1);
    const Ty *fields[] = {ty_builtin(cx, "FPIEEE16"),
                          fx_enum(cx, ty_builtin(cx, "Int16"), 2, 3, 2)};
    uint32_t offsets[] = {0, 2};
    const Ty *overlap = fx_record(cx, fx_decl(cx, DCL_STRUCT, "Overlap", 0, NULL),
                                  NULL, 0, fields, offsets, 2, 5, 2);
    const AbiPiece *pieces;
    uint32_t count;
    CHECK(!abi_explode(cx, overlap, NULL, &pieces, &count));
    arena_reset(cx->scratch);
    arena_reset(cx->arena);
    CHECK(abi_call(cx, single) == cached);
    check_x(&cached->args[0], 0, 8);
}

static const AbiResults *yield_plan(OneCx *cx, const Ty *type) {
    IrSlotTy slot = {.conv = IR_IN_GUARANTEED, .ty = type};
    IrSig sig = {.rep = IR_REP_THIN, .coro = IR_CORO_YIELD_ONCE, .yield_count = 1,
                 .yields = &slot};
    const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->resume && c->resume->continuation.reg == 0 && c->resume->size == 32);
    return &c->resume->yields;
}

static void yield_results(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64"), *real = ty_builtin(cx, "FPIEEE64");
    Dcl *d = fx_decl(cx, DCL_STRUCT, "Yielded", 0, NULL);
    const Ty *parts[] = {word, real, word, real, word};
    uint32_t offsets[] = {0, 8, 16, 24, 32};
    for (uint32_t n = 0; n <= 5; ++n) {
        const Ty *t = fx_record(cx, d, NULL, 0, parts, offsets, n, 8 * n, 8);
        const AbiResults *y = yield_plan(cx, t);
        CHECK(y->indirect == (n > 4) && y->size == n * 8 && y->align == 8);
        CHECK(y->piece_count == (n > 4 ? 1 : n));
        if (n) CHECK(y->spots[0].where == ABI_X && y->spots[0].reg == 1);
        if (n == 5) {
            CHECK(y->pieces[0].size == 8 && y->slots[0].count == 1);
            continue;
        }
        if (n >= 2) CHECK(y->spots[1].where == ABI_D && y->spots[1].reg == 0);
        if (n == 3) CHECK(y->spots[2].where == ABI_X && y->spots[2].reg == 2);
        if (n == 4)
            for (uint32_t i = 2; i < n; ++i)
                CHECK(y->spots[i].where == ABI_MEMORY && y->spots[i].reg == 2 &&
                      y->spots[i].offset == (i - 2) * 8);
    }
    const Ty *f32 = ty_builtin(cx, "FPIEEE32");
    const Ty *floats[] = {real, real, f32, f32};
    offsets[3] = 20;
    const AbiResults *y = yield_plan(cx, fx_record(cx, d, NULL, 0, floats, offsets, 4, 24, 8));
    CHECK(y->spots[2].reg == 1 && y->spots[2].where == ABI_MEMORY && !y->spots[2].offset);
    CHECK(y->spots[3].reg == 1 && y->spots[3].offset == 4);
    const Ty *wide = ty_builtin(cx, "Int128");
    const Ty *mixed[] = {real, wide, word};
    const uint32_t split[] = {0, 16, 32};
    y = yield_plan(cx, fx_record(cx, d, NULL, 0, mixed, split, 3, 40, 16));
    CHECK(y->spots[0].where == ABI_D && y->spots[0].reg == 0);
    CHECK(y->spots[1].where == ABI_MEMORY && y->spots[1].reg == 1 && !y->spots[1].offset);
    CHECK(y->spots[2].where == ABI_MEMORY && y->spots[2].reg == 1 && y->spots[2].offset == 16);
    mixed[0] = wide;
    y = yield_plan(cx, fx_record(cx, d, NULL, 0, mixed, split, 2, 32, 16));
    CHECK(y->spots[0].where == ABI_X && y->spots[0].reg == 1);
    CHECK(y->spots[1].where == ABI_MEMORY && y->spots[1].reg == 3 && !y->spots[1].offset);
    y = yield_plan(cx, fx_record(cx, d, NULL, 0, mixed, split, 3, 40, 16));
    CHECK(y->indirect && y->piece_count == 1 && y->spots[0].reg == 1 && y->size == 40);
}

/* An error travels in registers only beside a result that does so too. */
static void error_places(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64");
    const Ty *fields[] = {word, word, word, word, word};
    const uint32_t offsets[] = {0, 8, 16, 24, 32};
    const Ty *large = fx_record(cx, fx_decl(cx, DCL_STRUCT, "Large", 0, NULL), NULL, 0, fields, offsets, 5, 40, 8);
    const Ty *empty = fx_record(cx, fx_decl(cx, DCL_STRUCT, "Empty", 0, NULL), NULL, 0, NULL, NULL, 0, 0, 1);
    const Ty *errors[] = {empty, word};
    for (unsigned i = 0; i < 8; ++i) {
        IrSlotTy result = {.ty = i & 1 ? large : word, .conv = i & 2 ? IR_INDIRECT_OUT : IR_OUT_TRIVIAL};
        IrSlotTy error = {.ty = errors[i >> 2], .conv = IR_OUT_TRIVIAL};
        IrSig sig = {.rep = IR_REP_THIN, .results = &result, .result_count = 1, .error = &error};
        const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
        CHECK(c && c->error.indirect == ((i & 3) != 0) && c->arg_count == ((i & 3) ? 2u : 0u));
        if (!(i & 3)) continue;
        CHECK(c->args[0].spots->reg == 8 && c->args[1].kind == ABI_ARG_ERROR_ADDRESS);
        CHECK(c->args[1].temporary && c->args[1].ir_index == UINT32_MAX && !c->error.spots);
        CHECK(c->args[1].spots->where == ABI_X && c->args[1].spots->reg == 0);
    }
}

/* The buffer for large direct results has x8 only beside one formal address. */
static void result_buffer(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64");
    const Ty *fields[] = {word, word, word, word, word};
    const uint32_t offsets[] = {0, 8, 16, 24, 32};
    const Ty *large = fx_record(cx, fx_decl(cx, DCL_STRUCT, "Large", 0, NULL), NULL, 0, fields, offsets, 5, 40, 8);
    IrSlotTy results[] = {{.ty = large, .conv = IR_OUT_TRIVIAL}, {.ty = word, .conv = IR_INDIRECT_OUT},
                          {.ty = word, .conv = IR_INDIRECT_OUT}};
    for (uint32_t n = 1; n <= 3; ++n) {
        IrSig sig = {.rep = IR_REP_THIN, .results = results, .result_count = n};
        const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
        CHECK(c && c->results.indirect && c->arg_count == n && c->args[0].kind == ABI_ARG_RESULT_ADDRESS);
        CHECK(c->args[0].spots->reg == (n < 3 ? 8 : 0));
        for (uint32_t i = 1; i < n; ++i) check_x(&c->args[i], i - 1, n < 3 ? 0 : i);
    }
    /* The addresses of a pack are one formal address too. */
    for (uint32_t n = 1; n <= 2; ++n) {
        IrSlotTy packs[] = {{.ty = word, .conv = IR_PACK_OUT}, {.ty = word, .conv = IR_INDIRECT_OUT}};
        const AbiCall *c = abi_call(cx, fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .results = packs, .result_count = n}));
        CHECK(c && c->arg_count == n && c->args[0].kind == ABI_ARG_ADDRESS);
        check_x(&c->args[0], 0, n == 1 ? 8 : 0);
    }
}

/* An i128 on either path widens the lane that both paths use. */
static void shared_lanes(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64"), *quad = ty_builtin(cx, "Int128");
    const Ty *fp = ty_builtin(cx, "FPIEEE64");
    const Ty *words[] = {word, fp, word, word}, *quads[] = {quad, word};
    const Ty *a = fx_record(cx, fx_decl(cx, DCL_STRUCT, "Words", 0, NULL), NULL, 0, words,
                            (uint32_t[]){0, 8, 16, 24}, 4, 32, 8);
    const Ty *q = fx_record(cx, fx_decl(cx, DCL_STRUCT, "Quads", 0, NULL), NULL, 0, quads,
                            (uint32_t[]){0, 16}, 2, 24, 16);
    for (unsigned flip = 0; flip < 2; ++flip) {
        const Ty *w = fx_record(cx, fx_decl(cx, DCL_STRUCT, "Plain", 0, NULL), NULL, 0,
                                (const Ty *[]){word, word, word}, (uint32_t[]){0, 8, 16}, 3, 24, 8);
        IrSlotTy result = {.ty = flip ? q : a, .conv = IR_OUT_TRIVIAL};
        IrSlotTy error = {.ty = flip ? w : q, .conv = IR_OUT_TRIVIAL};
        IrSig sig = {.rep = IR_REP_THIN, .results = &result, .result_count = 1, .error = &error};
        const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
        CHECK(c && !c->arg_count && !c->results.indirect && !c->error.indirect);
        const AbiResults *plain = flip ? &c->error : &c->results, *wide = flip ? &c->results : &c->error;
        unsigned at = 0;
        for (uint32_t i = 0; i < plain->piece_count; ++i) {
            if (plain->pieces[i].cls == ABI_FLOAT) { CHECK(plain->spots[i].where == ABI_D && !plain->spots[i].reg); continue; }
            CHECK(plain->spots[i].where == ABI_X && plain->spots[i].reg == at);
            at += at ? 1 : 2;
        }
        CHECK(at == 4 && wide->piece_count == 2 && !wide->spots[0].reg && wide->spots[1].reg == 2);
    }
}

/* References and handles of the runtime are plain words. */
static void handles(OneCx *cx) {
    const Ty *object = ty_nominal(cx, fx_decl(cx, DCL_CLASS, "Object", 0, NULL), NULL, 0);
    static const struct { const char *name; TyRefKind kind; uint32_t size, pieces; } cases[] = {
        {"Job", 0, 8, 1}, {"RawUnsafeContinuation", 0, 8, 1}, {"Executor", 0, 16, 2}, {"Executor", 0, 8, 0},
        {NULL, TY_REF_UNOWNED, 8, 1}, {NULL, TY_REF_UNMANAGED, 16, 2}, {NULL, TY_REF_WEAK, 8, 0}
    };
    for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        Ty t = {.kind = TY_REF, .as.ref = {.kind = cases[i].kind, .type = object}};
        if (cases[i].name) t = (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr(cases[i].name)};
        const AbiPiece *pieces;
        uint32_t count;
        bool known = abi_explode(cx, fx_type(cx, t, fx_fixed(cases[i].size, 8)), NULL, &pieces, &count);
        CHECK(known == (cases[i].pieces != 0) && (!known || count == cases[i].pieces));
        for (uint32_t j = 0; known && j < count; ++j)
            CHECK(pieces[j].cls == ABI_WORD && pieces[j].offset == 8 * j && pieces[j].size == 8);
    }
}

int main(void) {
    Arena module, file, scratch;
    arena_init(&module, 32768);
    arena_init(&file, 8192);
    arena_init(&scratch, 8192);
    OneModule m = {.arena = &module};
    OneCx cx = {.module = &m, .arena = &file, .scratch = &scratch};
    native_results(&cx);
    yield_results(&cx);
    error_places(&cx);
    result_buffer(&cx);
    shared_lanes(&cx);
    handles(&cx);
    abi_test_generics(&cx);
    abi_test_contexts(&cx);
    abi_test_printing(&cx);
    abi_test_foreign(&cx);
    arena_free(&scratch);
    arena_free(&file);
    arena_free(&module);
    puts("ABI plan checks passed");
    return 0;
}
