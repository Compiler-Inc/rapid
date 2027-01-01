/*
 * Methods that suspend or yield, found through a table: `methods OUT.o` writes the functions that methods.swift calls.
 * `Near` is the module of the program itself, `Far` a library with evolution.
 */
#include "../P27/ir_fixture.h"
#include "em_internal.h"

enum { GO, GET, SET, MODIFY, MEMBERS };
typedef struct {
    const char *name;
    Dcl *module, *cls, *proto, *in_class[MEMBERS], *in_proto[MEMBERS];
    const Ty *object;
    const GenSig *generics;
    RtDecl rt_module, rt_class;
} View;
static View views[2] = {{.name = "Near"}, {.name = "Far"}};
static const char *const member_names[MEMBERS] = {"2goys5Int64VAFYaF", "1ps5Int64Vvg", "1ps5Int64Vvs", "1ps5Int64VvM"};
static OneCx *cx;
static IrModule ir;
static const Ty *word, *token;
static Dcl *child;

static const View *view_of(const Dcl *d) {
    for (; d; d = d->parent)
        for (int k = 0; k < 2; ++k)
            if (d == views[k].module) return &views[k];
    return NULL;
}
static const char *name_of(const Dcl *d, const char *suffix) {
    const View *v = view_of(d);
    for (int k = 0; v && k < MEMBERS; ++k)
        if (d == v->in_class[k] || d == v->in_proto[k])
            return one_printf(cx->module->arena, "$s%zu%s4%s%s%s", strlen(v->name), v->name,
                              d == v->in_class[k] ? "RootC" : "StepP", member_names[k], suffix);
    return NULL;
}

const Dcl *dcl_nominal(OneCx *in, const Dcl *d) {
    (void)in;
    return d && d->parent && d->parent->kind != DCL_MODULE ? d->parent : NULL;
}
bool dcl_overridden(OneCx *in, const Dcl *d, const Dcl **out) { (void)in; (void)d; *out = NULL; return true; }
DclReach dcl_reach(OneCx *in, const Dcl *d) { (void)in; return view_of(d) == &views[1] ? DCL_EXTERNAL : DCL_SIBLING; }
const RtDecl *sym_rt_decl(OneCx *in, const Dcl *d) {
    (void)in;
    for (int k = 0; k < 2; ++k)
        if (d == views[k].cls || d == views[k].module) return d == views[k].cls ? &views[k].rt_class : &views[k].rt_module;
    return NULL;
}
const char *sym_method_descriptor(OneCx *in, const Dcl *d, bool allocating) { (void)in; (void)allocating; return name_of(d, "Tq"); }
const char *sym_dispatch_thunk(OneCx *in, const Dcl *d, bool allocating) { (void)in; (void)allocating; return name_of(d, "Tj"); }
bool sym_link_data(OneCx *in, const Dcl *d, const DclConf *conf, SymLink *out) {
    (void)in;
    *out = (SymLink){.linkage = IR_EXTERNAL};
    return !conf && view_of(d);
}
bool sym_link(OneCx *in, TlFuncRef ref, SymLink *out) { return sym_link_data(in, ref.decl, NULL, out); }

/* The lexical superclass of the call to super. */
bool em_metadata(EmFn *e, int reg, const Ty *type) {
    CHECK(ty_decl(type) == views[1].cls);
    em_const(e, 0, 0);
    em_runtime(e, "$s3Far4RootCMa");
    em_lea(e, reg, (EmMem){0, 0});
    return em_ok(e);
}

static Dcl *declare(DclKind kind, const char *name, Dcl *parent, uint32_t flags) {
    Dcl *d = fx_decl(cx, kind, name, flags, NULL);
    d->parent = parent;
    d->access = DCL_OPEN;
    d->image = parent ? parent->image : 0;
    d->file = d->image ? UINT32_MAX : 1;
    return d;
}

static void declarations(View *v, bool far) {
    static const RtDecl plain = {.access = RT_ACCESS_OPEN};
    v->module = declare(DCL_MODULE, v->name, NULL, 0);
    v->module->image = far;
    uint32_t flags = far ? DCL_F_RESILIENT : 0;
    v->cls = declare(DCL_CLASS, "Root", v->module, flags);
    v->proto = declare(DCL_PROTOCOL, "Step", v->module, flags);
    static DclReq reqs[2][MEMBERS];
    for (int k = 0; k < MEMBERS; ++k) {
        DclKind kind = k == GO ? DCL_FUNC : DCL_ACCESSOR;
        v->in_class[k] = declare(kind, k ? "p" : "go", v->cls, 0);
        v->in_proto[k] = declare(kind, k ? "p" : "go", v->proto, 0);
        reqs[far][k] = (DclReq){.kind = DCL_REQ_FUNC, .decl = v->in_proto[k]};
    }
    fx_requirements(v->proto, reqs[far], MEMBERS);
    v->object = ty_nominal(cx, v->cls, NULL, 0);
    fx_one_word(v->object);
    v->rt_module = plain;
    v->rt_module.kind = RT_DECL_MODULE;
    v->rt_module.name = v->name;
    v->rt_class = plain;
    v->rt_class.kind = RT_DECL_CLASS;
    v->rt_class.name = "Root";
    v->rt_class.parent = &v->rt_module;
    v->rt_class.resilient = far;
    v->rt_class.origin = far ? RT_ORIGIN_EXTERNAL : RT_ORIGIN_MODULE;
    v->generics = fx_gen(cx, &(GenSig){
        .params = &(GenParam){0}, .param_count = 1, .depth_counts = &(uint32_t){1}, .depth_count = 1, .conf_count = 1,
        .reqs = &(GenReq){.kind = GEN_CONFORMS, .subject = ty_param(cx, 0, 0, false), .proto = v->proto}, .req_count = 1});
}

/* One caller: of `go`, or of the accessor that lends `p`. */
static void caller(const View *v, bool step, bool super, int member) {
    const char *symbol = one_printf(cx->arena, "%s_%s_%s", v == views ? "near" : "far", super ? "super" : step ? "step" : "class",
                                    member == GO ? "go" : "add");
    const Ty *t = step ? ty_param(cx, 0, 0, false) : v->object;
    const GenSig *gen = step ? v->generics : NULL;
    const Substs *subs = step ? ty_substs_identity(cx, gen) : NULL;
    bool go = member == GO;
    IrSlotTy number = {.ty = word, .conv = IR_IN_TRIVIAL}, out = {.ty = word, .conv = IR_OUT_TRIVIAL};
    IrSlotTy self = {.ty = t, .conv = !step ? IR_IN_GUARANTEED : go ? IR_INDIRECT_IN_GUARANTEED : IR_INDIRECT_INOUT};
    IrSlotTy lent = {.ty = word, .conv = IR_INDIRECT_INOUT}, inner[] = {number, self};
    IrSig callee = {.rep = step ? IR_REP_WITNESS : IR_REP_METHOD, .generics = gen, .witness_proto = step ? v->proto : NULL};
    callee.params = go ? inner : &self;
    callee.param_count = go ? 2 : 1;
    if (go) { callee.async = true; callee.results = &out; callee.result_count = 1; }
    else { callee.coro = IR_CORO_YIELD_ONCE; callee.yields = &lent; callee.yield_count = 1; }
    const IrSig *method = fx_sig(cx, &callee);
    IrSlotTy outside[] = {self, self, number};
    if (super) outside[0].ty = ty_nominal(cx, child, NULL, 0);
    const IrSig *outer = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = gen, .async = go, .params = outside + !super,
                                             .param_count = super ? 3 : 2, .results = &out, .result_count = go});
    IrBlock *b = function(&ir, symbol, outer);
    b->func->generics = gen;
    IrValue **p = b->params.items, *object = p[super], *k = p[super + 1];
    IrInst *ref = step ? append(b, IR_WITNESS_METHOD_OP, NULL, 0) : append(b, super ? IR_SUPER_METHOD_OP : IR_CLASS_METHOD_OP, p, 1);
    ref->at = (IrAttrs){.decl = step ? v->in_proto[member] : v->in_class[member], .sig = method};
    if (step) {
        ref->at.ty = t;
        ref->at.confs = subs->confs;
        ref->at.conf_count = 1;
    }
    IrValue *f = value(b, fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = method}, fx_fixed(8, 8)), ref);
    if (go) {
        IrInst *apply = append(b, IR_APPLY_OP, (IrValue *[]){f, k, object}, 3);
        apply->at.subs = subs;
        IrValue *n = value(b, word, apply);
        append(b, IR_RETURN_OP, &n, 1);
        return;
    }
    IrInst *begin = append(b, IR_BEGIN_APPLY_OP, (IrValue *[]){f, object}, 2);
    begin->at.subs = subs;
    IrValue **results = ONE_NEW_N(cx->arena, IrValue *, 2);
    results[0] = value(b, word, begin);
    results[0]->is_addr = true;
    results[1] = value(b, token, begin);
    results[1]->index = 1;
    begin->results = results;
    begin->result_count = 2;
    IrInst *load = append(b, IR_LOAD_OP, &results[0], 1);
    load->at.flags = IR_F_TRIVIAL;
    IrValue *old = value(b, word, load);
    IrInst *add = append(b, IR_BUILTIN_OP, (IrValue *[]){old, k}, 2);
    add->at.text = sv_from_cstr("add_Int64");
    add->at.ty = word;
    IrValue *sum = value(b, word, add);
    append(b, IR_STORE_OP, (IrValue *[]){sum, results[0]}, 2)->at.flags = IR_F_TRIVIAL;
    append(b, IR_END_APPLY_OP, &results[1], 1);
    append(b, IR_RETURN_OP, NULL, 0);
}

/* The function of an async closure: the type of its first argument and the table are only in the context. */
static void forwarder(const View *v) {
    const GenSig *gen = v->generics;
    const Ty *t = ty_param(cx, 0, 0, false);
    const Substs *subs = ty_substs_identity(cx, gen);
    IrSlotTy number = {.ty = word, .conv = IR_IN_TRIVIAL}, out = {.ty = word, .conv = IR_OUT_TRIVIAL};
    IrSlotTy self = {.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED};
    IrSlotTy outside[] = {self, number, {.ty = ty_builtin(cx, "Int8"), .conv = IR_INDIRECT_ALIASABLE}}, inside[] = {number, self};
    IrSig sig = {.rep = IR_REP_THIN, .async = true, .generics = gen, .params = outside, .param_count = 2, .results = &out, .result_count = 1};
    const IrSig *callee = fx_sig(cx, &sig);
    IrSig closure = sig;
    closure.rep = IR_REP_THICK;
    closure.generics = NULL;
    closure.noescape = true;
    const AbiBox *box = abi_context(cx, &(AbiContext){.callee = callee, .closure = fx_sig(cx, &closure), .subs = subs, .in = gen,
                                                      .on_stack = true});
    CHECK(box && box->generic_count == 2 && box->generics_offset == 16);
    IrSig entry = sig;
    entry.rep = IR_REP_METHOD;
    entry.generics = NULL;
    entry.param_count = 3;
    IrBlock *b = function(&ir, "context_forward", fx_sig(cx, &entry));
    IrFunc *forward = b->func;
    forward->linkage = IR_PRIVATE;
    forward->is_thunk = true;
    forward->context = box;
    forward->generics = box->plan.callee->generics;
    IrSig method = {.rep = IR_REP_WITNESS, .async = true, .generics = gen, .witness_proto = v->proto,
                    .params = inside, .param_count = 2, .results = &out, .result_count = 1};
    const IrSig *go = fx_sig(cx, &method);
    IrInst *ref = append(b, IR_WITNESS_METHOD_OP, NULL, 0);
    ref->at = (IrAttrs){.ty = t, .decl = v->in_proto[GO], .sig = go, .confs = subs->confs, .conf_count = 1};
    IrValue *f = value(b, fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = go}, fx_fixed(8, 8)), ref);
    IrInst *apply = append(b, IR_APPLY_OP, (IrValue *[]){f, b->params.items[1], b->params.items[0]}, 3);
    apply->at.subs = subs;
    IrValue *n = value(b, word, apply);
    append(b, IR_RETURN_OP, &n, 1);

    outside[2].conv = IR_INDIRECT_INOUT;
    sig.param_count = 3;
    b = function(&ir, "context_go", fx_sig(cx, &sig));
    b->func->generics = gen;
    n = call(b, forward, b->params.items);
    append(b, IR_RETURN_OP, &n, 1);
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    cx = one_test_cx("Near");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "Near");
    ir.cx = cx;
    word = ty_builtin(cx, "Int64");
    token = ty_builtin(cx, "SILToken");
    for (int k = 0; k < 2; ++k) declarations(&views[k], k == 1);
    child = declare(DCL_CLASS, "FarChild", views[0].module, 0);
    fx_bound(child, views[1].object);
    fx_one_word(ty_nominal(cx, child, NULL, 0));
    for (int k = 0; k < 2; ++k)
        for (int step = 0; step < 2; ++step) {
            caller(&views[k], step, false, GO);
            caller(&views[k], step, false, MODIFY);
        }
    caller(&views[1], false, true, GO);
    forwarder(&views[0]);
    EmModule *em = em_module_new(cx, &ir, cg);
    bool ok = em != NULL, more = false;
    for (uint32_t i = 0; ok && i < ir.funcs.count; ++i) ok = em_function(em, ir.funcs.items[i]);
    ok = ok && rq_run_write(em, &more) && !more && em_finish(em) && !cx->refusals.count && cg_mod_write_obj(cg, argv[1], CG_PLAT_MACOS);
    for (uint32_t i = 0; i < cx->refusals.count; ++i) fprintf(stderr, "%s %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
