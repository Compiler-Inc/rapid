#include "../P27/ir_fixture.h"

/* Two views of the same linked class, from a sibling file and from an
 * importing client. The method descriptors and thunks belong to Swift. */
typedef struct {
    Dcl *cls, *method[2];
    const Ty *self[2];
    const IrSig *sig[2];
    RtDecl rt;
} RootView;

static RootView sibling, imported;
static Dcl *branch_class;
static const RtDecl module = {.kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = "CallLayout"};
static const char *const descriptors[] = {
    "$s10CallLayout4RootC6changeys6UInt64VAFFTq", "$s10CallLayout4RootC12changeStaticys6UInt64VAFFZTq"
};
static const char *const thunks[] = {
    "$s10CallLayout4RootC6changeys6UInt64VAFFTj", "$s10CallLayout4RootC12changeStaticys6UInt64VAFFZTj"
};

const Dcl *dcl_nominal(OneCx *cx, const Dcl *d) {
    (void)cx;
    return d && d->parent && d->parent->kind == DCL_CLASS ? d->parent : NULL;
}

bool dcl_overridden(OneCx *cx, const Dcl *d, const Dcl **out) {
    const Dcl *owner = dcl_nominal(cx, d);
    *out = NULL;
    return owner == sibling.cls || owner == imported.cls;
}

DclReach dcl_reach(OneCx *cx, const Dcl *d) {
    (void)cx;
    return d->image ? DCL_EXTERNAL : DCL_SIBLING;
}

const Dcl *ty_decl(const Ty *t) {
    if (ty_is(t, TY_SELF)) t = t->as.inner;
    return ty_is(t, TY_NOMINAL) ? t->as.nominal.decl : NULL;
}

const RtDecl *sym_rt_decl(OneCx *cx, const Dcl *d) {
    (void)cx;
    if (d == sibling.cls) return &sibling.rt;
    if (d == imported.cls) return &imported.rt;
    return d == sibling.cls->parent || d == imported.cls->parent ? &module : NULL;
}

const char *sym_method_descriptor(OneCx *cx, const Dcl *d, bool allocating) {
    (void)cx;
    CHECK(!allocating);
    for (unsigned j = 0; j < 2; ++j)
        if (d == sibling.method[j] || d == imported.method[j]) return descriptors[j];
    return NULL;
}

const char *sym_dispatch_thunk(OneCx *cx, const Dcl *d, bool allocating) {
    (void)cx;
    CHECK(!allocating);
    for (unsigned j = 0; j < 2; ++j)
        if (d == imported.method[j]) return thunks[j];
    return NULL;
}

bool sym_link_data(OneCx *cx, const Dcl *d, const DclConf *conf, SymLink *out) {
    if (conf || (!sym_rt_decl(cx, d) && !sym_method_descriptor(cx, d, false))) return false;
    *out = (SymLink){.linkage = IR_EXTERNAL};
    return true;
}

bool sym_link(OneCx *cx, TlFuncRef ref, SymLink *out) {
    if (ref.entry != TL_ENTRY_SELF && ref.entry != TL_ENTRY_DISPATCH) return false;
    return sym_link_data(cx, ref.decl, NULL, out);
}

const IrSig *tl_sig_of(OneCx *cx, TlFuncRef ref) {
    (void)cx;
    if (ref.entry != TL_ENTRY_SELF && ref.entry != TL_ENTRY_DISPATCH) return NULL;
    for (unsigned j = 0; j < 2; ++j) {
        if (ref.decl == sibling.method[j]) return sibling.sig[j];
        if (ref.decl == imported.method[j]) return imported.sig[j];
    }
    return NULL;
}

bool em_metadata(EmFn *e, int reg, const Ty *type) {
    const RtDecl *d = sym_rt_decl(e->cx, ty_decl(type));
    CHECK(d && d->kind == RT_DECL_CLASS);
    const char *accessor = rt_symbol(e->em->rt, d, RT_SYM_ACCESSOR);
    CHECK(accessor && !strcmp(accessor, "_$s10CallLayout4RootCMa"));
    em_const(e, 0, 0);
    em_runtime(e, accessor + 1);
    em_lea(e, reg, (EmMem){0, 0});
    return em_ok(e);
}

static Dcl *declaration(OneCx *cx, const Dcl *parent, DclKind kind, const char *name, uint32_t flags) {
    Dcl *d = fx_decl(cx, kind, name, flags, NULL);
    d->parent = parent;
    d->access = kind == DCL_MODULE ? DCL_PUBLIC : DCL_OPEN;
    d->image = parent ? parent->image : 0;
    d->file = d->image ? UINT32_MAX : 1;
    return d;
}

static void root_view(OneCx *cx, RootView *v, bool resilient, const Ty *word) {
    Dcl *mod = declaration(cx, NULL, DCL_MODULE, module.name, 0);
    if (v == &imported) mod->image = 1;
    v->cls = declaration(cx, mod, DCL_CLASS, "Root", resilient ? DCL_F_RESILIENT : 0);
    v->rt = (RtDecl){.kind = RT_DECL_CLASS, .name = "Root", .access = RT_ACCESS_OPEN,
                     .parent = &module, .resilient = resilient,
                     .origin = mod->image ? RT_ORIGIN_EXTERNAL : RT_ORIGIN_MODULE};
    v->self[0] = ty_nominal(cx, v->cls, NULL, 0);
    v->self[1] = fx_meta(cx, v->self[0], TY_META_THICK);
    v->method[0] = declaration(cx, v->cls, DCL_FUNC, "change", 0);
    v->method[1] = declaration(cx, v->cls, DCL_FUNC, "changeStatic", DCL_F_STATIC);
    IrSlotTy arg = {.ty = word, .conv = IR_IN_TRIVIAL}, out = {.ty = word, .conv = IR_OUT_TRIVIAL};
    for (unsigned j = 0; j < 2; ++j) {
        IrSlotTy self = {.ty = v->self[j], .conv = j ? IR_IN_TRIVIAL : IR_IN_GUARANTEED};
        v->sig[j] = fx_sig(cx, &(IrSig){.rep = IR_REP_METHOD, .params = (IrSlotTy[]){arg, self},
                                       .param_count = 2, .results = &out, .result_count = 1});
        const AbiCall *abi = abi_call(cx, v->sig[j]);
        CHECK(abi && abi->arg_count == 2 && abi->args[0].spots->reg == 0 && abi->args[1].spots->reg == 20);
    }
}

static void caller(IrModule *m, const char *name, const RootView *v, unsigned j, const Ty *lexical) {
    OneCx *cx = m->cx;
    const IrSig *sig = v->sig[j];
    /* Super lookup uses the type below the upcast. The method takes the
     * same value viewed as Root, supplied by the caller in both forms. */
    IrSlotTy params[] = {{.ty = lexical, .conv = sig->params[1].conv}, sig->params[1], sig->params[0]};
    const IrSig *outer = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = lexical ? params : params + 1,
        .param_count = lexical ? 3 : 2, .results = sig->results, .result_count = 1});
    IrBlock *bb = function(m, name, outer);
    IrValue **p = bb->params.items;
    IrValue *self = p[lexical ? 1 : 0];
    if (!j) {
        self->own = IR_GUARANTEED;
        if (lexical) p[0]->own = IR_GUARANTEED;
    }
    IrInst *ref = append(bb, lexical ? IR_SUPER_METHOD_OP : IR_CLASS_METHOD_OP, p, 1);
    ref->at = (IrAttrs){.decl = v->method[j], .sig = sig};
    const Ty *fn = fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = sig}, fx_fixed(8, 8));
    IrValue *args[] = {value(bb, fn, ref), p[outer->param_count - 1], self};
    IrValue *out = value(bb, sig->results[0].ty, append(bb, IR_APPLY_OP, args, 3));
    append(bb, IR_RETURN_OP, &out, 1);
}

int main(int argc, char **argv) {
    bool fixed = argc == 4 && !strcmp(argv[3], "--fixed");
    if ((!fixed && argc != 3) || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx(module.name);
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, module.name);
    IrModule m = {.cx = cx};
    const Ty *word = ty_builtin(cx, "Int64");
    root_view(cx, &sibling, false, word);
    root_view(cx, &imported, !fixed, word);
    branch_class = declaration(cx, sibling.cls->parent, DCL_CLASS, "Branch", 0);
    branch_class->access = DCL_INTERNAL;
    fx_bound(branch_class, imported.self[0]);
    const Ty *child = ty_nominal(cx, branch_class, NULL, 0);
    caller(&m, "probe_instance", &sibling, 0, NULL);
    caller(&m, "probe_metatype", &sibling, 1, NULL);
    caller(&m, "probe_super_instance", &imported, 0, child);
    caller(&m, "probe_super_metatype", &imported, 1, fx_meta(cx, child, TY_META_THICK));
    caller(&m, "probe_imported_instance", &imported, 0, NULL);
    caller(&m, "probe_imported_metatype", &imported, 1, NULL);

    EmModule *em = em_module_new(cx, &m, cg);
    bool ok = em != NULL, more = false;
    for (uint32_t i = 0; ok && i < m.funcs.count; ++i) {
        ok = em_function(em, m.funcs.items[i]);
        arena_reset(cx->scratch);
    }
    ok = ok && rq_run_write(em, &more) && !more && em_finish(em) && !cx->refusals.count;
    if (ok) {
        CHECK(!rq_count(cx->requests));
        for (unsigned j = 0; j < 2; ++j) {
            CHECK(me_find_sym(&cg->me, one_printf(cx->arena, "_%s", descriptors[j])) >= 0);
            bool have_thunk = me_find_sym(&cg->me, one_printf(cx->arena, "_%s", thunks[j])) >= 0;
            CHECK(have_thunk == !fixed);
        }
        ok = cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    }
    for (uint32_t i = 0; i < cx->refusals.count; ++i)
        fprintf(stderr, "%s %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
