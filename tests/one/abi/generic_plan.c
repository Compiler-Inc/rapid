#include "fixture.h"

static const GenSig *single(OneCx *cx, const Dcl *proto) {
    GenReq req = {.kind = GEN_CONFORMS, .subject = ty_param(cx, 0, 0, false), .proto = proto};
    return fx_gen(cx, &(GenSig){
        .params = &(GenParam){0}, .param_count = 1, .depth_counts = &(uint32_t){1}, .depth_count = 1,
        .reqs = proto ? &req : NULL, .req_count = !!proto, .conf_count = !!proto
    });
}

static void free_arguments(OneCx *cx, const Dcl *alpha, const Dcl *beta) {
    const Ty *t = ty_param(cx, 0, 0, false), *u = ty_param(cx, 0, 1, false);
    const Dcl *marker = fx_decl(cx, DCL_PROTOCOL, "Marker", DCL_F_MARKER, NULL);
    GenReq reqs[] = {
        {.subject = t, .proto = alpha}, {.subject = t, .proto = beta},
        {.subject = t, .proto = marker}, {.subject = u, .proto = alpha}
    };
    const GenSig *g = fx_gen(cx, &(GenSig){
        .params = (GenParam[2]){{0}}, .param_count = 2, .depth_counts = &(uint32_t){2}, .depth_count = 1,
        .reqs = reqs, .req_count = 4, .conf_count = 4
    });
    IrSlotTy params[] = {
        {.ty = u, .conv = IR_INDIRECT_IN_GUARANTEED}, {.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED},
        {.ty = ty_builtin(cx, "Int64"), .conv = IR_IN_TRIVIAL}
    };
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = g,
                                          .params = params, .param_count = 3});
    const AbiCall *c = abi_call(cx, sig);
    CHECK(c && c->arg_count == 8 && c->generic_count == 5);
    CHECK(c->args[3].type == t && c->args[4].type == u);
    CHECK(c->generics[2].proto == alpha && c->generics[3].proto == beta);
    CHECK(c->generics[4].index == 3 && c->generics[4].type == u);
    for (uint32_t i = 0; i < 5; ++i) {
        const AbiArg *a = &c->args[3 + i];
        CHECK(a->kind == (i < 2 ? ABI_ARG_METADATA : ABI_ARG_WITNESS));
        CHECK(a->index == i && a->ir_index == UINT32_MAX && a->count == 1);
        CHECK(a->spots->where == ABI_X && a->spots->reg == 3 + i);
        CHECK(c->generics[i].arg == 3 + i && !c->generics[i].step_count);
        CHECK(i < 2 || (a->conf && a->conf->proto == c->generics[i].proto));
    }

    /* The substitutions affect the caller's words, never the declared locations. */
    Arena *arena = cx->module->arena;
    const Ty **types = ONE_NEW_N(arena, const Ty *, 2);
    types[0] = ty_builtin(cx, "Int16");
    types[1] = ty_builtin(cx, "Int64");
    const Conf **confs = ONE_NEW_N(arena, const Conf *, 4);
    for (uint32_t i = 0; i < 4; ++i) {
        Conf *conf = ONE_NEW(arena, Conf);
        conf->kind = i == 2 ? CONF_MARKER : CONF_BUILTIN;
        conf->type = types[i == 3];
        conf->proto = reqs[i].proto;
        confs[i] = conf;
    }
    Substs *subs = ONE_NEW(arena, Substs);
    *subs = (Substs){.sig = g, .types = types, .confs = confs};
    c = abi_call_with(cx, sig, subs, NULL);
    CHECK(c && c->sig == sig && c->applied->params[0].ty == types[1] && c->arg_count == 8);
    CHECK(c->args[0].kind == ABI_ARG_ADDRESS && c->args[0].spots->reg == 0);
    CHECK(c->generics[0].type == t && c->args[3].type == types[0] && c->args[4].type == types[1]);
    CHECK(c->args[5].conf == confs[0] && c->args[6].conf == confs[1] && c->args[7].conf == confs[3]);
}

static void nominal_arguments(OneCx *cx, const Dcl *alpha) {
    const GenSig *g = single(cx, alpha);
    const Ty *t = ty_param(cx, 0, 0, false);
    const Dcl *node = fx_decl(cx, DCL_CLASS, "Node", 0, g);
    const Ty *bound = ty_nominal(cx, node, &t, 1);
    const Dcl *outer = fx_decl(cx, DCL_CLASS, "Outer", 0, single(cx, NULL));
    const Ty *sources[] = {bound, fx_meta(cx, bound, TY_META_THICK), ty_nominal(cx, outer, &bound, 1),
                           fx_meta(cx, ty_dynamic_self(cx, bound), TY_META_THICK)};
    for (uint32_t i = 0; i < 4; ++i) {
        IrSlotTy p = {.ty = sources[i], .conv = i % 2 ? IR_IN_TRIVIAL : IR_IN_GUARANTEED};
        const AbiCall *c = abi_call(cx, fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = g,
                                                             .params = &p, .param_count = 1}));
        CHECK(c && c->arg_count == 1 && c->generic_count == 2);
        for (uint32_t j = 0; j < 2; ++j) {
            const AbiGeneric *key = &c->generics[j];
            CHECK(key->arg == 0 && key->of_instance == (i % 2 == 0));
            CHECK(key->step_count == (i == 2 ? 2u : 1u));
            if (i == 2) CHECK(key->steps[0].owner == outer && !key->steps[0].index);
            const AbiStep *last = &key->steps[key->step_count - 1];
            CHECK(last->owner == node && last->index == j && last->subject == UINT32_MAX);
            CHECK(last->kind == (j ? ABI_STEP_CONF_ARG : ABI_STEP_TYPE_ARG));
        }
    }
    IrSlotTy indirect = {.ty = bound, .conv = IR_INDIRECT_INOUT};
    const AbiCall *c = abi_call(cx, fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = g,
                                                         .params = &indirect, .param_count = 1}));
    CHECK(c && c->arg_count == 3 && c->args[1].kind == ABI_ARG_METADATA && c->args[2].conf);

    /* The later value metatype exposes both keys at fixed offsets. */
    const Dcl *cell = fx_decl(cx, DCL_STRUCT, "ValueCell", 0, g);
    const Ty *value = ty_nominal(cx, cell, &t, 1);
    IrSlotTy roots[] = {{.ty = bound, .conv = IR_IN_GUARANTEED},
                        {.ty = fx_meta(cx, value, TY_META_THICK), .conv = IR_IN_TRIVIAL},
                        {.ty = value, .conv = IR_INDIRECT_IN_GUARANTEED}};
    for (unsigned method = 0; method < 2; ++method) {
        if (method) roots[1] = (IrSlotTy){.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED};
        c = abi_call(cx, fx_sig(cx, &(IrSig){.rep = method ? IR_REP_METHOD : IR_REP_THIN,
            .generics = g, .params = roots, .param_count = 2 + method}));
        uint32_t source = method ? 3 : 1;
        CHECK(c && c->arg_count == source + 1 && c->generic_count == 2);
        if (method) {
            CHECK(c->args[2].spots->reg == 20 && c->args[3].kind == ABI_ARG_SELF_METADATA);
            CHECK(c->args[3].spots->reg == 2 && c->args[3].type == value);
        }
        for (uint32_t j = 0; j < 2; ++j) {
            const AbiGeneric *key = &c->generics[j];
            CHECK(key->arg == source && !key->of_instance && key->step_count == 1);
            CHECK(key->steps[0].owner == cell && key->steps[0].index == j);
            CHECK(key->steps[0].kind == (j ? ABI_STEP_CONF_ARG : ABI_STEP_TYPE_ARG));
        }
    }
}

static void methods(OneCx *cx, const Dcl *alpha, const Dcl *beta) {
    const Ty *t = ty_param(cx, 0, 0, false), *v = ty_param(cx, 1, 0, false);
    GenReq reqs[] = {{.subject = t, .proto = alpha}, {.subject = v, .proto = beta}};
    const GenSig *g = fx_gen(cx, &(GenSig){
        .params = (GenParam[2]){{0}}, .param_count = 2, .depth_counts = (uint32_t[]){1, 1},
        .depth_count = 2, .reqs = reqs, .req_count = 2, .conf_count = 2
    });
    const Dcl *cell = fx_decl(cx, DCL_STRUCT, "Cell", 0, single(cx, alpha));
    IrSlotTy slots[] = {
        {.ty = v, .conv = IR_INDIRECT_IN_GUARANTEED},
        {.ty = ty_nominal(cx, cell, &t, 1), .conv = IR_INDIRECT_IN_GUARANTEED}
    };
    IrSig sig = {.rep = IR_REP_METHOD, .params = slots, .param_count = 2, .generics = g};
    const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->arg_count == 5 && c->generic_count == 4);
    CHECK(c->args[1].spots->reg == 20 && c->args[2].kind == ABI_ARG_SELF_METADATA);
    CHECK(c->args[2].spots->reg == 1 && c->args[2].type == slots[1].ty);
    CHECK(c->generics[0].arg == 2 && c->generics[2].arg == 2 && c->generics[2].steps[0].owner == cell);
    CHECK(c->args[3].type == v && c->args[4].conf && c->args[4].conf->proto == beta);

    slots[1].ty = t;
    sig.rep = IR_REP_WITNESS;
    sig.witness_proto = alpha;
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->arg_count == 6 && c->generic_count == 4);
    CHECK(c->args[1].spots->reg == 20 && c->args[2].type == v && c->args[2].spots->reg == 1);
    CHECK(c->args[3].conf && c->args[3].conf->proto == beta && c->args[3].spots->reg == 2);
    CHECK(c->args[4].kind == ABI_ARG_SELF_METADATA && c->args[4].spots->reg == 3);
    CHECK(c->args[5].kind == ABI_ARG_SELF_WITNESS && c->args[5].spots->reg == 4);
    CHECK(c->generics[0].arg == 4 && c->generics[2].arg == 5 && c->args[5].conf->proto == alpha);
    sig.witness_proto = beta;
    CHECK(!abi_call(cx, fx_sig(cx, &sig)));
}

static void packs(OneCx *cx, const Dcl *alpha) {
    GenParam params[] = {{.is_pack = true}, {.is_value = true}, {.is_pack = true}, {.is_pack = true}};
    const Ty *a = ty_param(cx, 0, 0, true), *b = ty_param(cx, 0, 2, true);
    const Ty *c = ty_param(cx, 0, 3, true);
    GenReq reqs[] = {
        {.kind = GEN_SAME_SHAPE, .subject = c, .type = a},
        {.kind = GEN_CONFORMS, .subject = b, .proto = alpha}
    };
    const GenSig *g = fx_gen(cx, &(GenSig){
        .params = params, .param_count = 4, .depth_counts = &(uint32_t){4}, .depth_count = 1,
        .reqs = reqs, .req_count = 2, .conf_count = 1
    });
    const AbiCall *call = abi_call(cx, fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = g}));
    CHECK(call && call->generic_count == 7 && call->arg_count == 7);
    const AbiArg *args = call->args;
    CHECK(args[0].kind == ABI_ARG_PACK_LENGTH && call->generics[0].type == a);
    CHECK(args[1].kind == ABI_ARG_PACK_LENGTH && call->generics[1].type == b);
    CHECK(args[2].kind == ABI_ARG_METADATA_PACK && call->generics[2].type == a);
    CHECK(args[3].kind == ABI_ARG_GENERIC_VALUE && call->generics[3].index == 1);
    CHECK(call->generics[4].type == b && call->generics[5].type == c && args[6].kind == ABI_ARG_WITNESS_PACK);
    CHECK(args[6].conf && args[6].conf->proto == alpha && call->generics[6].index == 1);
    CHECK(call->generics[2].length_key == 0 && call->generics[4].length_key == 1 &&
          call->generics[5].length_key == 0);

    /* The incoming length is keyed by A. Forwarding C asks for C's
     * length and metadata, though only the length is shared with A. */
    const GenSig *target = fx_gen(cx, &(GenSig){
        .params = &(GenParam){.is_pack = true}, .param_count = 1,
        .depth_counts = &(uint32_t){1}, .depth_count = 1
    });
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = target,
        .params = &(IrSlotTy){.ty = a, .conv = IR_PACK_GUARANTEED}, .param_count = 1});
    Arena *arena = cx->module->arena;
    const Ty **types = ONE_NEW_N(arena, const Ty *, 1);
    types[0] = c;
    Substs *subs = ONE_NEW(arena, Substs);
    *subs = (Substs){.sig = target, .types = types};
    const AbiCall *forward = abi_call_with(cx, sig, subs, g);
    CHECK(forward && forward->arg_count == 3 && forward->generic_count == 2);
    CHECK(forward->args[0].kind == ABI_ARG_ADDRESS && forward->applied->params[0].ty == c);
    CHECK(forward->args[1].kind == ABI_ARG_PACK_LENGTH && forward->args[1].type == c);
    CHECK(forward->args[2].kind == ABI_ARG_METADATA_PACK && forward->args[2].type == c);
}

static const AbiCall *thin(OneCx *cx, const GenSig *g, IrSlotTy param) {
    return abi_call(cx, fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = g, .params = &param, .param_count = 1}));
}

static void objc_protocols(OneCx *cx) {
    const Dcl *oc = fx_decl(cx, DCL_PROTOCOL, "Oc", DCL_F_OBJC | DCL_F_CLASS_BOUND, NULL);
    IrSlotTy object = {.ty = ty_param(cx, 0, 0, false), .conv = IR_IN_GUARANTEED};
    const AbiCall *c = thin(cx, single(cx, oc), object);
    CHECK(c && c->arg_count == 2 && c->generic_count == 1 && c->args[1].kind == ABI_ARG_METADATA);
}

static void header_classes(OneCx *cx) {
    const Ty *t = ty_param(cx, 0, 0, false);
    const Dcl *cache = fx_decl(cx, DCL_CLASS, "Cache", DCL_F_OBJC, single(cx, NULL));
    const Dcl *outer = fx_decl(cx, DCL_CLASS, "Holder", 0, single(cx, NULL));
    fx_foreign(cache);
    const Ty *types[] = {ty_nominal(cx, cache, &t, 1), NULL};
    types[1] = ty_nominal(cx, outer, &types[0], 1);
    for (unsigned i = 0; i < 2; ++i) {
        const AbiCall *c = thin(cx, single(cx, NULL), (IrSlotTy){.ty = types[i], .conv = IR_IN_GUARANTEED});
        CHECK(c && c->arg_count == 2 && c->args[1].kind == ABI_ARG_METADATA && !c->generics[0].step_count);
    }
}

/* What an object knows about packs. */
static void pack_arguments(OneCx *cx, const Dcl *alpha) {
    const Ty *a = ty_param(cx, 0, 0, true), *b = ty_param(cx, 0, 1, true);
    GenReq shape = {.kind = GEN_SAME_SHAPE, .subject = b, .type = a};
    GenReq bound = {.kind = GEN_CONFORMS, .subject = a, .proto = alpha};
    GenSig s = {.params = (GenParam[2]){{.is_pack = true}, {.is_pack = true}}, .param_count = 1,
                .depth_counts = &(uint32_t){1}, .depth_count = 1, .reqs = &bound, .req_count = 1, .conf_count = 1};
    const GenSig *one = fx_gen(cx, &s);
    const Dcl *node = fx_decl(cx, DCL_CLASS, "PackNode", 0, one);
    const Ty *each = ty_pack_expansion(cx, a), *word = ty_builtin(cx, "Int64");
    const Ty *all = ty_pack(cx, &each, 1), *more = ty_pack(cx, (const Ty *[]){word, each}, 2);
    const AbiCall *c = thin(cx, one, (IrSlotTy){.ty = ty_nominal(cx, node, &all, 1), .conv = IR_IN_GUARANTEED});
    CHECK(c && c->arg_count == 1 && c->generic_count == 3);
    for (uint32_t i = 0; i < 3; ++i) CHECK(!c->generics[i].arg && c->generics[i].steps[0].index == i);
    c = thin(cx, one, (IrSlotTy){.ty = ty_nominal(cx, node, &more, 1), .conv = IR_IN_GUARANTEED});
    CHECK(c && c->arg_count == 4 && c->args[1].kind == ABI_ARG_PACK_LENGTH);

    /* The length of B is that of A. */
    s.param_count = 2;
    s.depth_counts = &(uint32_t){2};
    s.reqs = &shape;
    s.conf_count = 0;
    const Dcl *plain = fx_decl(cx, DCL_CLASS, "PlainPack", 0, fx_gen(cx, &(GenSig){
        .params = &(GenParam){.is_pack = true}, .param_count = 1, .depth_counts = &(uint32_t){1}, .depth_count = 1}));
    each = ty_pack_expansion(cx, b);
    all = ty_pack(cx, &each, 1);
    c = thin(cx, fx_gen(cx, &s), (IrSlotTy){.ty = ty_nominal(cx, plain, &all, 1), .conv = IR_IN_GUARANTEED});
    CHECK(c && c->arg_count == 2 && c->generic_count == 3);
    CHECK(c->args[1].kind == ABI_ARG_METADATA_PACK && c->generics[1].arg == 1 && c->generics[1].type == a);
    CHECK(!c->generics[0].arg && c->generics[0].kind == ABI_ARG_PACK_LENGTH && !c->generics[0].steps[0].index);
    CHECK(!c->generics[2].arg && c->generics[2].steps[0].index == 1);
}

/* <T, U where T: Base<U>>, U: Alpha */
static void superclass_bounds(OneCx *cx, const Dcl *alpha) {
    const Ty *t = ty_param(cx, 0, 0, false), *u = ty_param(cx, 0, 1, false);
    const Dcl *base = fx_decl(cx, DCL_CLASS, "Base", 0, single(cx, alpha));
    const Dcl *box = fx_decl(cx, DCL_CLASS, "Box", 0, single(cx, NULL));
    GenReq reqs[] = {{.kind = GEN_SUPERCLASS, .subject = t, .type = ty_nominal(cx, base, &u, 1)},
                     {.kind = GEN_CONFORMS, .subject = u, .proto = alpha}};
    const GenSig *g = fx_gen(cx, &(GenSig){
        .params = (GenParam[2]){{0}}, .param_count = 2, .depth_counts = &(uint32_t){2}, .depth_count = 1,
        .reqs = reqs, .req_count = 2, .conf_count = 1});
    /* An object tells U but not T: it may be of a subclass of that. */
    const AbiCall *c = thin(cx, g, (IrSlotTy){.ty = t, .conv = IR_IN_GUARANTEED});
    CHECK(c && c->arg_count == 2 && c->generics[0].arg == 1 && c->args[1].type == t);
    CHECK(!c->generics[1].arg && c->generics[1].of_instance && c->generics[1].step_count == 1);
    CHECK(!c->generics[2].arg && c->generics[2].steps[0].owner == base && c->generics[2].steps[0].index == 1);
    c = thin(cx, g, (IrSlotTy){.ty = fx_meta(cx, t, TY_META_THICK), .conv = IR_IN_TRIVIAL});
    CHECK(c && c->arg_count == 2 && !c->generics[1].arg && !c->generics[1].of_instance);
    /* The argument of another type is T exactly. */
    c = thin(cx, g, (IrSlotTy){.ty = ty_nominal(cx, box, &t, 1), .conv = IR_IN_GUARANTEED});
    CHECK(c && c->arg_count == 1 && c->generics[0].step_count == 1 && c->generics[2].step_count == 2);
    CHECK(c->generics[2].steps[0].owner == box && c->generics[2].steps[1].owner == base);
    c = thin(cx, g, (IrSlotTy){.ty = t, .conv = IR_INDIRECT_INOUT});
    CHECK(c && c->arg_count == 4);
}

/* extension Cell { func f<X>() where T == (X, Int) }: the metadata of Cell<(X, Int)> does not lead to X. */
static void useless_self(OneCx *cx) {
    const Ty *t = ty_param(cx, 0, 0, false), *x = ty_param(cx, 1, 0, false);
    const Ty *pair = ty_tuple(cx, (TyElem[]){{.type = x}, {.type = ty_builtin(cx, "Int64")}}, 2);
    const Dcl *cell = fx_decl(cx, DCL_STRUCT, "Holder", 0, single(cx, NULL));
    for (unsigned i = 0; i < 2; ++i) {
        const Ty *is = i ? ty_nominal(cx, cell, &x, 1) : pair;
        GenReq same = {.kind = GEN_SAME_TYPE, .subject = t, .type = is};
        const GenSig *g = fx_gen(cx, &(GenSig){
            .params = (GenParam[2]){{0}}, .param_count = 2, .depth_counts = (uint32_t[]){1, 1}, .depth_count = 2,
            .reqs = &same, .req_count = 1});
        IrSlotTy self = {.ty = ty_nominal(cx, cell, &is, 1), .conv = IR_INDIRECT_IN_GUARANTEED};
        const AbiCall *c = abi_call(cx, fx_sig(cx, &(IrSig){.rep = IR_REP_METHOD, .generics = g,
                                                             .params = &self, .param_count = 1}));
        CHECK(c && c->arg_count == 2 && c->generic_count == 1 && c->generics[0].type == x);
        CHECK(c->args[1].kind == (i ? ABI_ARG_SELF_METADATA : ABI_ARG_METADATA));
        CHECK(c->generics[0].arg == 1 && c->generics[0].step_count == (i ? 2u : 0u));
    }
}

static const AbiCall *witness(OneCx *cx, const Dcl *proto, const GenSig *g, const IrSlotTy *slots, uint32_t n) {
    return abi_call(cx, fx_sig(cx, &(IrSig){.rep = IR_REP_WITNESS, .witness_proto = proto, .generics = g,
                                            .params = slots, .param_count = n}));
}

static void self_words(const AbiCall *c, uint32_t before) {
    CHECK(c && c->arg_count == before + 2);
    CHECK(c->args[before].kind == ABI_ARG_SELF_METADATA && c->args[before + 1].kind == ABI_ARG_SELF_WITNESS);
}

static void witnesses(OneCx *cx, const Dcl *alpha, const Dcl *beta) {
    const Dcl *proto = fx_decl(cx, DCL_PROTOCOL, "Reader", 0, NULL);
    const Ty *t = ty_param(cx, 0, 0, false), *v = ty_param(cx, 1, 0, false);
    const Dcl *box = fx_decl(cx, DCL_CLASS, "Box", 0, single(cx, NULL));
    /* A type that is not generic. */
    IrSlotTy self = {.ty = ty_nominal(cx, fx_decl(cx, DCL_STRUCT, "Plain", 0, NULL), NULL, 0),
                     .conv = IR_INDIRECT_IN_GUARANTEED};
    const AbiCall *c = witness(cx, proto, NULL, &self, 1);
    self_words(c, 1);
    CHECK(!c->generic_count && c->args[1].type == self.ty && c->args[1].spots->reg == 0);

    /* extension Cell: Reader where T: Beta { func f<V: Beta>(_: Box<V>) }, Cell<T: Alpha>. T and its
     * first table come from Self, the second one from the conformance; V is passed although the box has it. */
    GenReq reqs[] = {{.subject = t, .proto = alpha}, {.subject = t, .proto = beta}, {.subject = v, .proto = beta}};
    const GenSig *g = fx_gen(cx, &(GenSig){
        .params = (GenParam[2]){{0}}, .param_count = 2, .depth_counts = (uint32_t[]){1, 1}, .depth_count = 2,
        .reqs = reqs, .req_count = 3, .conf_count = 3});
    const Dcl *cell = fx_decl(cx, DCL_STRUCT, "Cell", 0, single(cx, alpha));
    fx_conditions(cell, fx_gen(cx, &(GenSig){.params = (GenParam[1]){{0}}, .param_count = 1, .depth_counts = (uint32_t[]){1},
                                             .depth_count = 1, .reqs = reqs, .req_count = 2, .conf_count = 2}));
    IrSlotTy slots[] = {{.ty = ty_nominal(cx, box, &v, 1), .conv = IR_IN_GUARANTEED},
                        {.ty = ty_nominal(cx, cell, &t, 1), .conv = IR_INDIRECT_IN_GUARANTEED}};
    c = witness(cx, proto, g, slots, 2);
    self_words(c, 4);
    CHECK(c->args[2].kind == ABI_ARG_METADATA && c->args[2].type == v && c->args[3].conf->proto == beta);
    const AbiGeneric *k = c->generics;
    CHECK(c->generic_count == 5 && k[0].arg == 4 && k[0].steps[0].owner == cell && k[1].arg == 2);
    CHECK(k[2].arg == 4 && k[2].steps[0].kind == ABI_STEP_CONF_ARG && k[2].steps[0].index == 1);
    CHECK(k[3].arg == 5 && k[3].step_count == 1 && k[3].steps[0].kind == ABI_STEP_COND_CONF);
    CHECK(!k[3].steps[0].index && k[3].steps[0].owner == proto && k[4].arg == 3 && !k[4].step_count);

    /* struct Named<X: Alpha>; extension Outer: Reader where T == Named<U>, U: Alpha, V: Beta: the metadata tells the
     * table for U as well, but that for V stays the second one. */
    const Ty *a = ty_param(cx, 0, 1, false), *z = ty_param(cx, 0, 2, false);
    const Ty *named = ty_nominal(cx, fx_decl(cx, DCL_STRUCT, "Named", 0, single(cx, alpha)), &a, 1);
    GenReq told[] = {{.kind = GEN_SAME_TYPE, .subject = t, .type = named}, {.subject = a, .proto = alpha},
                     {.subject = z, .proto = beta}};
    GenSig three = {.params = (GenParam[3]){{0}}, .param_count = 3, .depth_counts = (uint32_t[]){3}, .depth_count = 1};
    const Dcl *outer = fx_decl(cx, DCL_STRUCT, "Outer", 0, fx_gen(cx, &three));
    three.reqs = told, three.req_count = 3, three.conf_count = 2;
    g = fx_gen(cx, &three);
    fx_conditions(outer, g);
    self = (IrSlotTy){.ty = ty_nominal(cx, outer, (const Ty *[]){named, a, z}, 3), .conv = IR_INDIRECT_IN_GUARANTEED};
    c = witness(cx, proto, g, &self, 1);
    self_words(c, 1);
    CHECK(c->generic_count == 4 && c->generics[2].type == a && c->generics[2].arg == 1);
    CHECK(c->generics[2].step_count == 2 && c->generics[2].steps[1].kind == ABI_STEP_CONF_ARG);
    CHECK(c->generics[3].type == z && c->generics[3].arg == 2 && c->generics[3].steps[0].kind == ABI_STEP_COND_CONF);
    CHECK(c->generics[3].steps[0].index == 1);

    /* An open class: Self is any subclass of Box<U>. */
    GenReq super = {.kind = GEN_SUPERCLASS, .subject = t, .type = slots[0].ty};
    g = fx_gen(cx, &(GenSig){.params = (GenParam[2]){{0}}, .param_count = 2, .depth_counts = (uint32_t[]){1, 1},
                             .depth_count = 2, .reqs = &super, .req_count = 1});
    self = (IrSlotTy){.ty = t, .conv = IR_IN_GUARANTEED};
    c = witness(cx, proto, g, &self, 1);
    self_words(c, 1);
    CHECK(c->generics[0].arg == 1 && !c->generics[0].step_count && c->args[1].type == t);
    CHECK(c->generics[1].arg == 1 && c->generics[1].steps[0].owner == box);
}

void abi_test_generics(OneCx *cx) {
    const Dcl *alpha = fx_decl(cx, DCL_PROTOCOL, "Alpha", 0, NULL);
    const Dcl *beta = fx_decl(cx, DCL_PROTOCOL, "Beta", 0, NULL);
    free_arguments(cx, alpha, beta);
    nominal_arguments(cx, alpha);
    methods(cx, alpha, beta);
    packs(cx, alpha);
    objc_protocols(cx);
    header_classes(cx);
    pack_arguments(cx, alpha);
    superclass_bounds(cx, alpha);
    useless_self(cx);
    witnesses(cx, alpha, beta);

    uint32_t n = 257;
    const GenSig *g = fx_gen(cx, &(GenSig){
        .params = ONE_NEW_N(cx->module->arena, GenParam, n), .param_count = n,
        .depth_counts = &n, .depth_count = 1
    });
    const AbiCall *c = abi_call(cx, fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = g}));
    CHECK(c && c->generic_count == n && c->arg_count == n);
    CHECK(c->args[n - 1].spots->where == ABI_STACK && c->args[n - 1].spots->offset == 8 * (n - 9));
}
