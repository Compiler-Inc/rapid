#include "../P27/ir_fixture.h"

/* Imported declarations for the classes and protocol defined in message.m. */
static Dcl *imported(OneCx *cx, DclKind kind, const Dcl *parent, const char *name, uint32_t flags) {
    Dcl *d = fx_decl(cx, kind, name, flags | (kind == DCL_MODULE ? 0 : DCL_F_OBJC), NULL);
    d->parent = parent;
    d->access = DCL_PUBLIC;
    d->file = UINT32_MAX;
    d->image = 1;
    d->image_id = d->id;
    return d;
}

const Dcl *dcl_nominal(OneCx *cx, const Dcl *d) {
    (void)cx;
    return d && d->kind == DCL_FUNC ? d->parent : NULL;
}

DclReach dcl_reach(OneCx *cx, const Dcl *d) {
    (void)cx;
    CHECK(d && (d->flags & DCL_F_OBJC));
    return DCL_OBJC;
}

const Dcl *ty_decl(const Ty *t) {
    if (ty_is(t, TY_SELF)) t = t->as.inner;
    return ty_is(t, TY_NOMINAL) ? t->as.nominal.decl : NULL;
}

const char *sym_objc_class(OneCx *cx, const Dcl *cls) {
    if (!cls || cls->kind != DCL_CLASS || !(cls->flags & DCL_F_OBJC)) return NULL;
    return one_printf(cx->arena, "OBJC_CLASS_$_%.*s", (int)cls->name.len, cls->name.ptr);
}

bool sym_link_data(OneCx *cx, const Dcl *d, const DclConf *conf, SymLink *out) {
    (void)cx;
    if (conf || !d || !(d->flags & DCL_F_OBJC)) return false;
    *out = (SymLink){.linkage = IR_EXTERNAL};
    return true;
}

static IrBlock *wrapper(IrModule *m, const char *name, IrSig sig) {
    sig.rep = IR_REP_C;
    IrBlock *bb = function(m, name, fx_sig(m->cx, &sig));
    for (uint32_t i = 0; i < sig.param_count; ++i)
        if (sig.params[i].conv == IR_IN_GUARANTEED) bb->params.items[i]->own = IR_GUARANTEED;
    return bb;
}

static const Ty *method_type(OneCx *cx, const IrSig *sig) {
    return fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = sig}, fx_fixed(8, 8));
}

static void send_and_return(IrBlock *bb, IrValue **args) {
    const IrSig *sig = args[0]->ty->as.lfunc;
    IrInst *apply = append(bb, IR_APPLY_OP, args, sig->param_count + 1);
    IrValue *result = value(bb, sig->results[0].ty, apply);
    if (sig->results[0].conv == IR_OUT_AUTORELEASED) result->own = IR_OWNED;
    append(bb, IR_RETURN_OP, &result, 1);
}

/* The C wrapper takes self first. The method signature takes it last. For
 * super, supply the receiver in both its lexical and its upcast types. */
static const IrSig *emit_send(IrModule *m, const char *name, const Dcl *method, const char *selector,
                              bool super_send, IrSig outer) {
    OneCx *cx = m->cx;
    IrBlock *bb = wrapper(m, name, outer);
    uint32_t first = super_send ? 1 : 0;
    uint32_t n = outer.param_count - first;
    IrSlotTy *slots = ONE_NEW_N(cx->arena, IrSlotTy, n);
    IrValue **p = bb->params.items, **args = ONE_NEW_N(cx->arena, IrValue *, n + 1);
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t index = i + 1 == n ? first : first + 1 + i;
        slots[i] = outer.params[index];
        args[i + 1] = p[index];
    }
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_OBJC_METHOD, .params = slots, .param_count = n,
                                .results = outer.results, .result_count = 1, .foreign = outer.foreign});
    IrInst *ref = append(bb, super_send ? IR_OBJC_SUPER_METHOD_OP : IR_OBJC_METHOD_OP, p, 1);
    ref->at = (IrAttrs){.decl = method, .sig = sig, .text = sv_from_cstr(selector)};
    args[0] = value(bb, method_type(cx, sig), ref);
    send_and_return(bb, args);
    return sig;
}

static void optional(IrModule *m, const Dcl *method, IrSlotTy self, IrSlotTy word, IrSlotTy out) {
    OneCx *cx = m->cx;
    IrBlock *entry = wrapper(m, "probe_optional", (IrSig){.params = (IrSlotTy[]){self, word, word},
                                    .param_count = 3, .results = &out, .result_count = 1});
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_OBJC_METHOD, .params = (IrSlotTy[]){word, self},
                                    .param_count = 2, .results = &out, .result_count = 1});
    IrBlock *yes = block(entry->func), *no = block(entry->func);
    IrValue *fn = value(yes, method_type(cx, sig), NULL);
    IrValue *arg = value(yes, word.ty, NULL), *fallback = value(no, word.ty, NULL);
    IrInst *br = append(entry, IR_DYNAMIC_METHOD_BR_OP, entry->params.items, 3);
    br->at = (IrAttrs){.decl = method, .sig = sig, .text = sv_from_cstr("adjust:"),
                       .succ_count = 2, .succs = ONE_NEW_N(cx->arena, IrSucc, 2)};
    br->at.succs[0] = (IrSucc){.block = yes, .first = 1, .count = 1};
    br->at.succs[1] = (IrSucc){.block = no, .first = 2, .count = 1};
    *ONE_PUSH(cx->arena, &yes->preds) = entry;
    *ONE_PUSH(cx->arena, &no->preds) = entry;
    send_and_return(yes, (IrValue *[]){fn, arg, entry->params.items[0]});
    append(no, IR_RETURN_OP, &fallback, 1);
}

static const char *const mix_selector = "mix:scale:b:c:d:e:f:g:h:shift:";

static void ownership(IrModule *m, Dcl *module) {
    OneCx *cx = m->cx;
    Dcl *cls = imported(cx, DCL_CLASS, module, "P29Token", 0);
    const Ty *token = ty_nominal(cx, cls, NULL, 0);
    IrSlotTy meta = {.ty = fx_meta(cx, token, TY_META_OBJC), .conv = IR_IN_TRIVIAL};
    IrSlotTy owned = {.ty = token, .conv = IR_OUT_OWNED};
    IrSlotTy borrowed = {.ty = token, .conv = IR_OUT_AUTORELEASED};
    IrBlock *bb = wrapper(m, "probe_retained", (IrSig){
        .params = &meta, .param_count = 1, .results = &owned, .result_count = 1
    });
    const IrSig *factory = fx_sig(cx, &(IrSig){.rep = IR_REP_OBJC_METHOD,
        .params = &meta, .param_count = 1, .results = &borrowed, .result_count = 1});
    IrInst *ref = append(bb, IR_OBJC_METHOD_OP, bb->params.items, 1);
    ref->at = (IrAttrs){.decl = imported(cx, DCL_FUNC, cls, "token", DCL_F_STATIC),
                        .sig = factory, .text = sv_from_cstr("token")};
    send_and_return(bb, (IrValue *[]){value(bb, method_type(cx, factory), ref), bb->params.items[0]});
    IrSlotTy params[] = {{.ty = token, .conv = IR_IN_OWNED}, meta};
    const IrSig *consume = fx_sig(cx, &(IrSig){.rep = IR_REP_OBJC_METHOD,
        .params = params, .param_count = 2, .results = &borrowed, .result_count = 1});
    bb = function(m, "probe_autoreleased", consume);
    bb->params.items[0]->own = IR_OWNED;
    append(bb, IR_RETURN_OP, bb->params.items, 1);
}

static void probes(IrModule *m) {
    OneCx *cx = m->cx;
    Dcl *module = imported(cx, DCL_MODULE, NULL, "MessageHost", 0);
    ownership(m, module);
    Dcl *cls = imported(cx, DCL_CLASS, module, "P29Counter", 0);
    Dcl *sub = imported(cx, DCL_CLASS, module, "P29Middle", 0);
    Dcl *proto = imported(cx, DCL_PROTOCOL, module, "P29Optional", 0);
    const Ty *counter = ty_nominal(cx, cls, NULL, 0);
    const Ty *middle = ty_nominal(cx, sub, NULL, 0);
    IrSlotTy self = {.ty = counter, .conv = IR_IN_GUARANTEED};
    IrSlotTy lexical = {.ty = middle, .conv = IR_IN_GUARANTEED};
    IrSlotTy meta = {.ty = fx_meta(cx, counter, TY_META_OBJC), .conv = IR_IN_TRIVIAL};
    IrSlotTy w = {.ty = ty_builtin(cx, "Int64"), .conv = IR_IN_TRIVIAL};
    IrSlotTy d = {.ty = ty_builtin(cx, "FPIEEE64"), .conv = IR_IN_TRIVIAL};
    IrSlotTy word = {.ty = w.ty, .conv = IR_OUT_TRIVIAL}, real = {.ty = d.ty, .conv = IR_OUT_TRIVIAL};
    IrSlotTy raw = {.ty = ty_builtin(cx, "RawPointer"), .conv = IR_OUT_TRIVIAL};
    IrBlock *bb = wrapper(m, "probe_selector", (IrSig){.results = &raw, .result_count = 1});
    IrInst *sel = append(bb, IR_OBJC_SELECTOR_OP, NULL, 0);
    sel->at.text = sv_from_cstr("change:");
    IrValue *ptr = value(bb, raw.ty, sel);
    append(bb, IR_RETURN_OP, &ptr, 1);

    Dcl *change = imported(cx, DCL_FUNC, cls, "change", 0);
    Dcl *class_change = imported(cx, DCL_FUNC, cls, "change", DCL_F_STATIC);
    emit_send(m, "probe_instance", change, "change:", false, (IrSig){
        .params = (IrSlotTy[]){self, w}, .param_count = 2, .results = &word, .result_count = 1});
    emit_send(m, "probe_class", class_change, "change:", false, (IrSig){
        .params = (IrSlotTy[]){meta, w}, .param_count = 2, .results = &word, .result_count = 1});
    emit_send(m, "probe_super", change, "change:", true, (IrSig){
        .params = (IrSlotTy[]){lexical, self, w}, .param_count = 3, .results = &word, .result_count = 1});
    IrSlotTy lexical_meta = {.ty = fx_meta(cx, middle, TY_META_OBJC), .conv = IR_IN_TRIVIAL};
    emit_send(m, "probe_class_super", class_change, "change:", true, (IrSig){
        .params = (IrSlotTy[]){lexical_meta, meta, w}, .param_count = 3, .results = &word, .result_count = 1});
    /* A method entry receives the implicit selector between self and x. */
    const IrSig *entry = fx_sig(cx, &(IrSig){.rep = IR_REP_OBJC_METHOD,
        .params = (IrSlotTy[]){w, self}, .param_count = 2, .results = &word, .result_count = 1});
    bb = function(m, "probe_entry", entry);
    bb->params.items[1]->own = IR_GUARANTEED;
    append(bb, IR_RETURN_OP, bb->params.items, 1);
    optional(m, imported(cx, DCL_FUNC, proto, "adjust", DCL_F_OPTIONAL), self, w, word);
    Dcl *blend = imported(cx, DCL_FUNC, cls, "blend", 0);
    emit_send(m, "probe_blend", blend, "blend:with:", false, (IrSig){
        .params = (IrSlotTy[]){self, d, w}, .param_count = 3, .results = &real, .result_count = 1});

    Dcl *mix = imported(cx, DCL_FUNC, cls, "mix", 0);
    Dcl *triple = fx_decl(cx, DCL_STRUCT, "Triple", 0, NULL);
    IrSlotTy record = {.ty = fx_record(cx, triple, NULL, 0, NULL, NULL, 0, 24, 8), .conv = IR_OUT_TRIVIAL};
    AbiForeign foreign = {.result = {.kind = ABI_F_RECORD}};
    const IrSig *wide = emit_send(m, "probe_wide", mix, mix_selector, false, (IrSig){
        .params = (IrSlotTy[]){self, w, d, w, w, w, w, w, w, w, d}, .param_count = 11,
        .results = &record, .result_count = 1, .foreign = &foreign});
    const AbiCall *plan = abi_call(cx, wide);
    CHECK(plan && plan->results.indirect && plan->arg_count == 13 && plan->stack_size == 16);
    const AbiArg *a = plan->args;
    CHECK(a[0].kind == ABI_ARG_RESULT_ADDRESS && a[0].spots->reg == 8);
    CHECK(a[1].ir_index == 10 && a[1].spots->where == ABI_X && a[1].spots->reg == 0);
    CHECK(a[2].kind == ABI_ARG_SELECTOR && a[2].spots->reg == 1);
    CHECK(a[3].spots->where == ABI_X && a[3].spots->reg == 2);
    CHECK(a[4].spots->where == ABI_D && a[4].spots->reg == 0);
    CHECK(a[10].spots->where == ABI_STACK && a[10].spots->offset == 0);
    CHECK(a[11].spots->where == ABI_STACK && a[11].spots->offset == 8);
    CHECK(a[12].spots->where == ABI_D && a[12].spots->reg == 1);
}

static void check_selector(OneCx *cx, MeBuilder *me, const char *name) {
    unsigned count = 0;
    for (uint32_t i = 0; i < rq_count(cx->requests); ++i) {
        const RqItem *r = rq_item(cx->requests, i);
        if (r->key.kind != RQ_OBJC_SELECTOR || strcmp(r->key.text, name)) continue;
        CHECK(r->state == RQ_DONE);
        int sym = me_find_sym(me, one_printf(cx->arena, "_%s", r->symbol));
        CHECK(sym >= 0 && me->syms[sym].sec_idx >= 0);
        CHECK(!strcmp(me->secs[me->syms[sym].sec_idx].sectname, "__objc_selrefs"));
        ++count;
    }
    CHECK(count == 1);
}

static IrFunc *declaration(IrModule *m, const char *name, IrSig sig) {
    IrFunc *f = ONE_NEW(m->cx->arena, IrFunc);
    *f = (IrFunc){.module = m, .symbol = name, .sig = fx_sig(m->cx, &sig),
                  .is_declaration = true, .stage = IR_CANONICAL, .linkage = IR_EXTERNAL,
                  .id = m->funcs.count};
    *ONE_PUSH(m->cx->arena, &m->funcs) = f;
    return f;
}

static IrValue *reference(IrBlock *bb, IrFunc *target) {
    IrInst *ref = append(bb, IR_FUNCTION_REF_OP, NULL, 0);
    ref->at.func = target;
    TlInfo info = fx_fixed(8, 8);
    if (target->sig->rep == IR_REP_BLOCK) {
        info.is.trivial = false;
        info.is.single_ref = true;
    }
    Ty type = {.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = target->sig};
    return value(bb, fx_type(target->module->cx, type, info), ref);
}

static void rejected(EmModule *em, IrBlock *entry) {
    uint32_t mark = em->cx->refusals.count;
    CHECK(!em_function(em, entry->func));
    CHECK(em->cx->refusals.count == mark + 1 && me_ok(em->me));
    const OneRefusal *r = &em->cx->refusals.items[mark];
    CHECK(r->why == ONE_WHY_UNKNOWN || r->why == ONE_WHY_UNSUPPORTED);
}

static void invalid_references(EmModule *em, IrSlotTy word, IrSlotTy out) {
    IrModule *m = em->ir;
    const Dcl *cls = imported(m->cx, DCL_CLASS, NULL, "Receiver", 0);
    IrSlotTy self = {.ty = ty_nominal(m->cx, cls, NULL, 0), .conv = IR_IN_GUARANTEED};
    IrSig sig = {.rep = IR_REP_OBJC_METHOD, .params = (IrSlotTy[]){word, self},
                 .param_count = 2, .results = &out, .result_count = 1};
    IrBlock *entry = wrapper(m, "joined_method", sig), *join = block(entry->func);
    IrValue *imp = reference(entry, declaration(m, "implementation", sig));
    /* Only a real selector may reach the message send through a block parameter. */
    IrValue *fn = value(join, imp->ty, NULL);
    branch(entry, join, NULL, &imp, 1);
    send_and_return(join, (IrValue *[]){fn, entry->params.items[0], entry->params.items[1]});
    rejected(em, entry);

    sig.rep = IR_REP_BLOCK;
    sig.param_count = 1;
    entry = wrapper(m, "bare_block", sig);
    fn = reference(entry, declaration(m, "invoke_body", sig));
    send_and_return(entry, (IrValue *[]){fn, entry->params.items[0]});
    rejected(em, entry);
}

static IrBlock *expanded(IrFunc *host, const char *name, IrSig sig, const AbiForeign *facts) {
    IrBlock *bb = wrapper(host->module, name, sig);
    IrValue *args[] = {reference(bb, host), bb->params.items[0], bb->params.items[1]};
    IrInst *apply = append(bb, IR_APPLY_OP, args, 3);
    sig.foreign = facts;
    apply->at.sig = fx_sig(host->module->cx, &sig);
    IrValue *result = value(bb, sig.results[0].ty, apply);
    append(bb, IR_RETURN_OP, &result, 1);
    return bb;
}

/* Keep intentionally rejected bodies and unresolved imports out of the object. */
static void foreign_edges(OneCx *cx) {
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cg);
    cg_mod_init(cg, "ForeignEdges");
    IrModule m = {.cx = cx};
    EmModule *em = em_module_new(cx, &m, cg);
    CHECK(em);
    IrSlotTy word = {.ty = ty_builtin(cx, "Int64"), .conv = IR_IN_TRIVIAL};
    IrSlotTy byte = {.ty = ty_builtin(cx, "Int8"), .conv = IR_IN_TRIVIAL};
    IrSlotTy out = {.ty = word.ty, .conv = IR_OUT_TRIVIAL};
    AbiForeignSlot slots[] = {{.kind = ABI_F_SIGNED}, {0}};
    AbiForeign facts = {.params = slots, .variadic = true, .fixed_args = 1};
    IrSig sig = {.rep = IR_REP_C, .params = (IrSlotTy[]){byte, word}, .param_count = 1,
                 .results = &out, .result_count = 1, .foreign = &facts};
    IrFunc *host = declaration(&m, "variadic_host", sig);
    sig.param_count = 2;
    const AbiCall *plan = abi_call(cx, fx_sig(cx, &sig));
    CHECK(plan && plan->arg_count == 2 && plan->stack_size == 16);
    CHECK(plan->args[0].pieces[0].sign_extend && plan->args[0].spots->where == ABI_X &&
          plan->args[0].spots->reg == 0);
    CHECK(plan->args[1].spots->where == ABI_STACK && plan->args[1].spots->offset == 0);

    /* The wrapper has two named parameters. Only its callee is variadic. */
    sig.foreign = &(AbiForeign){.params = slots};
    CHECK(em_function(em, expanded(host, "explicit_boundary", sig, &facts)->func));
    CHECK(em_function(em, expanded(host, "inferred_boundary", sig, NULL)->func));
    CHECK(em->ranges.count == 2);
    const EmRange *a = em->ranges.items, *b = a + 1;
    CHECK(a->section == cg->secs.text && b->section == a->section);
    CHECK(a->end - a->start == b->end - b->start);
    CHECK(!memcmp(em->me->secs[a->section].data + a->start,
                  em->me->secs[b->section].data + b->start, a->end - a->start));

    rejected(em, expanded(host, "missing_ellipsis", sig, sig.foreign));
    AbiForeign bad = facts;
    bad.fixed_args = 2;
    rejected(em, expanded(host, "wrong_boundary", sig, &bad));
    bad = facts;
    bad.params = (AbiForeignSlot[]){{.kind = ABI_F_UNSIGNED}, {0}};
    rejected(em, expanded(host, "wrong_signedness", sig, &bad));
    invalid_references(em, word, out);
    cg_mod_free(cg);
    free(cg);
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx("MessageCalls");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "MessageCalls");
    IrModule m = {.cx = cx};
    probes(&m);
    EmModule *em = em_module_new(cx, &m, cg);
    bool ok = em != NULL, more = false;
    for (uint32_t i = 0; ok && i < m.funcs.count; ++i) {
        ok = em_function(em, m.funcs.items[i]);
        arena_reset(cx->scratch);
    }
    ok = ok && rq_run_write(em, &more) && !more && em_finish(em) && !cx->refusals.count;
    if (ok) {
        check_selector(cx, &cg->me, "change:");
        check_selector(cx, &cg->me, "adjust:");
        check_selector(cx, &cg->me, "blend:with:");
        check_selector(cx, &cg->me, mix_selector);
        check_selector(cx, &cg->me, "respondsToSelector:");
        check_selector(cx, &cg->me, "token");
        ok = cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    }
    for (uint32_t i = 0; i < cx->refusals.count; ++i)
        fprintf(stderr, "%s %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    if (ok) foreign_edges(cx);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
