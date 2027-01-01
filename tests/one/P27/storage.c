#include "ir_fixture.h"

static const IrSig *signature(OneCx *cx, const Ty *result, const IrSlotTy *arg) {
    IrSlotTy out = {.ty = result, .conv = IR_OUT_TRIVIAL};
    return fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = arg, .param_count = arg != NULL,
                               .results = &out, .result_count = 1});
}

static IrFunc *host(IrModule *m, const char *name, const IrSig *sig) {
    IrFunc *f = ONE_NEW(m->cx->arena, IrFunc);
    *f = (IrFunc){.module = m, .symbol = name, .linkage = IR_EXTERNAL, .sig = sig,
                  .is_declaration = true, .id = m->funcs.count};
    *ONE_PUSH(m->cx->arena, &m->funcs) = f;
    return f;
}

static IrFunc *string_function(IrModule *m, const IrSig *sig, const char *name, IrStrKind kind,
                               StrView bytes) {
    IrBlock *bb = function(m, name, sig);
    IrInst *lit = append(bb, IR_STRING_LITERAL_OP, NULL, 0);
    lit->at.number = kind;
    lit->at.text = arena_copy_sv(m->cx->arena, bytes);
    IrValue *p = value(bb, sig->results->ty, lit);
    append(bb, IR_RETURN_OP, &p, 1);
    return bb->func;
}

enum { FILLERS = 36, BLOB = 157 };

static void strings(IrModule *m, const IrSig *sig) {
    StrView bytes = sv_make("A\0B", 3);
    string_function(m, sig, "storage_raw", IR_STR_BYTES, bytes);
    string_function(m, sig, "storage_text", IR_STR_C, sv_from_cstr("pool"));
    string_function(m, sig, "storage_utf8", IR_STR_UTF8, sv_make("\xcf\x80\0\xc3\xb8", 5));
    string_function(m, sig, "storage_embedded", IR_STR_C, bytes);
    string_function(m, sig, "storage_empty", IR_STR_C, sv_empty());
    /* Force both a pool rehash and a section growth before looking up
     * the first keys again from fresh copies of their bytes. */
    for (unsigned n = 0; n < FILLERS; ++n) {
        char blob[BLOB] = {0};
        blob[BLOB - 1] = (char)(n + 1);
        const char *name = one_printf(m->cx->arena, "storage_blob_%u", n);
        string_function(m, sig, name, IR_STR_BYTES, sv_make(blob, BLOB))->linkage = IR_PRIVATE;
    }
    string_function(m, sig, "storage_raw_again", IR_STR_BYTES, bytes);
    string_function(m, sig, "storage_text_again", IR_STR_C, sv_from_cstr("pool"));
}

static IrGlobal *storage(IrModule *m, const char *symbol, const Ty *ty) {
    IrGlobal *g = ONE_NEW(m->cx->arena, IrGlobal);
    *g = (IrGlobal){.symbol = symbol, .linkage = IR_PRIVATE, .ty = ty, .id = m->globals.count};
    *ONE_PUSH(m->cx->arena, &m->globals) = g;
    return g;
}

static IrValue *address(IrBlock *bb, IrGlobal *g) {
    IrInst *i = append(bb, g->addressor ? IR_GLOBAL_INIT_ADDR_OP : IR_GLOBAL_ADDR_OP, NULL, 0);
    i->at.global = g;
    IrValue *slot = value(bb, g->ty, i);
    slot->is_addr = true;
    return slot;
}

static void reader(IrModule *m, IrGlobal *g, const char *name) {
    IrSlotTy arg = {.ty = g->ty, .conv = IR_IN_TRIVIAL};
    IrBlock *bb = function(m, name, signature(m->cx, g->ty, g->is_let ? NULL : &arg));
    IrValue *slot = address(bb, g);
    IrInst *load = append(bb, IR_LOAD_OP, &slot, 1);
    load->at.flags = IR_F_TRIVIAL;
    IrValue *old = value(bb, g->ty, load);
    if (!g->is_let)
        append(bb, IR_STORE_OP, (IrValue *[]){bb->params.items[0], slot}, 2)->at.flags = IR_F_TRIVIAL;
    append(bb, IR_RETURN_OP, &old, 1);
}

static void globals(IrModule *m, const IrSig *pointer) {
    OneCx *cx = m->cx;
    const Ty *word = ty_builtin(cx, "Int64");
    static const uint8_t initial[] = {0x11, 0, 0x33, 0x44, 0, 0x66, 0x77, 0x88};
    IrGlobal *data = storage(m, "stored_word", word);
    data->is_static = true;
    data->bytes = initial;
    data->byte_count = sizeof initial;
    reader(m, data, "storage_swap");
    IrGlobal *constant = storage(m, "stored_let", word);
    constant->is_static = constant->is_let = true;
    constant->bytes = initial;
    constant->byte_count = sizeof initial;
    reader(m, constant, "storage_constant");

    /* Make a real gap before the sixteen-byte object. */
    storage(m, "stored_byte", ty_builtin(cx, "Int8"));
    const Ty *vec = fx_type(cx, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr("Vec2xInt64")},
                            fx_fixed(16, 16));
    IrGlobal *aligned = storage(m, "stored_vector", vec);
    IrSlotTy arg = {.ty = vec, .conv = IR_INDIRECT_INOUT};
    IrFunc *visit = host(m, "storage_visit", signature(cx, word, &arg));
    IrBlock *bb = function(m, "storage_aligned", signature(cx, word, NULL));
    append(bb, IR_ALLOC_GLOBAL_OP, NULL, 0)->at.global = aligned;
    IrValue *slot = address(bb, aligned);
    IrValue *old = call(bb, visit, &slot);
    append(bb, IR_RETURN_OP, &old, 1);

    IrGlobal *lazy = storage(m, "storage_opaque", word);
    lazy->is_declaration = true;
    lazy->linkage = IR_EXTERNAL;
    lazy->addressor = host(m, "storage_addressor", pointer);
    reader(m, lazy, "storage_lazy_swap");
}

static void inspect(EmModule *em) {
    CgModule *cg = em->cg;
    MeBuilder *m = em->me;
    const MeSec *cs = &m->secs[cg->secs.cstring], *bss = &m->secs[cg->secs.bss];
    CHECK(cs->len == 6 && !memcmp(cs->data, "pool\0", 6));
    CHECK(bss->is_zerofill && bss->len == 32 && bss->align_p2 >= 4);
    int vector = me_find_sym(m, "_stored_vector");
    CHECK(vector >= 0 && m->syms[vector].sec_idx == cg->secs.bss && m->syms[vector].sec_off == 16);
    CHECK(m->secs[cg->secs.data].len == 8);
    CHECK(me_find_sym(m, "_storage_opaque") < 0);
    int addr = me_find_sym(m, "_storage_addressor");
    CHECK(addr >= 0 && m->syms[addr].sec_idx < 0);
    uint32_t ends[ME_MAX_SECS] = {0}, constants = 0;
    for (uint32_t i = 0; i < em->ranges.count; ++i) {
        const EmRange *r = &em->ranges.items[i];
        int si = r->section;
        CHECK(si >= 0 && si < m->nsecs && r->start == ends[si] && r->end > r->start);
        ends[si] = r->end;
        if (r->kind == EM_RANGE_PAD) {
            CHECK(!r->symbol);
            continue;
        }
        CHECK((r->kind == EM_RANGE_CODE) == (si == cg->secs.text));
        int sym = me_find_sym(m, r->symbol);
        CHECK(sym >= 0 && m->syms[sym].sec_idx == si && m->syms[sym].sec_off == r->start);
        if (si == cg->secs.text_const) {
            /* Raw bytes are not NUL terminated. UTF-8 and C strings are. */
            if (constants < 3) {
                const uint32_t lengths[] = {3, 6, 4};
                CHECK(r->end - r->start == lengths[constants]);
            }
            ++constants;
        }
    }
    for (int si = 0; si < m->nsecs; ++si) CHECK(ends[si] == m->secs[si].len);
    CHECK(constants == FILLERS + 4); /* raw, UTF-8, embedded C, immutable word */
}

static void refusals(void) {
    OneCx *cx = one_test_cx("RejectedStorage");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "RejectedStorage");
    IrModule ir = {.cx = cx};
    EmModule *em = em_module_new(cx, &ir, cg);
    CHECK(em);
    const IrSig *p = signature(cx, ty_builtin(cx, "RawPointer"), NULL);
    IrFunc *bad = string_function(&ir, p, "selector", IR_STR_OBJC_SELECTOR, sv_from_cstr("run"));
    CHECK(!em_function(em, bad) && cx->refusals.count == 1);
    CHECK(cx->refusals.items[0].cap == ONE_CAP_OBJC_CALLS && !em->strings);
    IrGlobal *g = storage(&ir, "truncated", ty_builtin(cx, "Int64"));
    g->is_static = true;
    g->byte_count = 1;
    g->bytes = (const uint8_t *)"x";
    CHECK(!em_global(em, g) && cx->refusals.count == 2);
    CHECK(cx->refusals.items[1].cap == ONE_CAP_GLOBALS && me_find_sym(&cg->me, "_truncated") < 0);
    g->is_declaration = true;
    g->linkage = IR_EXTERNAL_WEAK;
    CHECK(!em_global(em, g) && cx->refusals.count == 3);
    CHECK(cx->refusals.items[2].why == ONE_WHY_UNSUPPORTED);
    IrGlobal *lazy = storage(&ir, "invalid_lazy", ty_builtin(cx, "Int64"));
    lazy->addressor = host(&ir, "invalid_addressor", signature(cx, lazy->ty, NULL));
    reader(&ir, lazy, "read_invalid");
    CHECK(!em_function(em, ir.funcs.items[ir.funcs.count - 1]) && cx->refusals.count == 4);
    CHECK(cx->refusals.items[3].why == ONE_WHY_UNSUPPORTED);
    CHECK(me_find_sym(&cg->me, "_invalid_addressor") < 0);

    const Dcl *d = fx_decl(cx, DCL_STRUCT, "Opaque", 0, NULL);
    const Ty *unknown = fx_type(cx, (Ty){.kind = TY_NOMINAL, .as.nominal.decl = d}, (TlInfo){0});
    IrBlock *bb = function(&ir, "missing_home", fx_sig(cx, &(IrSig){.rep = IR_REP_THIN}));
    IrValue *addr = value(bb, unknown, append(bb, IR_ALLOC_STACK_OP, NULL, 0));
    addr->is_addr = true;
    append(bb, IR_DEALLOC_STACK_OP, &addr, 1);
    append(bb, IR_RETURN_OP, NULL, 0);
    CHECK(!em_function(em, bb->func) && cx->refusals.count == 5);
    CHECK(strstr(cx->refusals.items[4].text, "allocation 0 (struct, unknown layout)"));
    CHECK(me_find_sym(&cg->me, "_missing_home") < 0);
    CHECK(!em_global(em, storage(&ir, "missing_global", unknown)) && cx->refusals.count == 6);
    CHECK(strstr(cx->refusals.items[5].text, "missing_global (struct, unknown layout)"));
    CHECK(me_find_sym(&cg->me, "_missing_global") < 0);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) {
        fprintf(stderr, "usage: storage --native-only output.o\n");
        return 2;
    }
    refusals();
    OneCx *cx = one_test_cx("Storage");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "Storage");
    IrModule ir = {.cx = cx};
    const IrSig *pointer = signature(cx, ty_builtin(cx, "RawPointer"), NULL);
    strings(&ir, pointer);
    globals(&ir, pointer);
    EmModule *em = em_module_new(cx, &ir, cg);
    bool ok = em != NULL;
    for (uint32_t n = 0; ok && n < ir.funcs.count; ++n) {
        ok = em_function(em, ir.funcs.items[n]);
        arena_reset(cx->scratch);
    }
    for (uint32_t n = 0; ok && n < ir.globals.count; ++n)
        ok = em_global(em, ir.globals.items[n]);
    ok = ok && em_finish(em);
    if (ok) {
        inspect(em);
        ok = cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    }
    for (uint32_t n = 0; n < cx->refusals.count; ++n) {
        const OneRefusal *r = &cx->refusals.items[n];
        fprintf(stderr, "%s %s: %s\n", r->place, r->symbol ? r->symbol : "-", r->text);
    }
    if (!ok && !cx->refusals.count)
        fprintf(stderr, "%s\n", me_error(&cg->me) ? me_error(&cg->me) : "object emission failed");
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
