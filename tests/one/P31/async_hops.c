/*
 * Executor hops: `async_hops OUT.o` writes the functions that async_hops.swift calls from every kind of actor.
 */
#include "../P27/ir_fixture.h"
#include "em_internal.h"

static OneCx *cx;
static IrModule ir;
static const Ty *word, *bit, *executor, *anyone, *other, *isolated, *closure;
static IrFunc *pause_func, *at_func, *current_func, *borrowed_func, *other_func;
/* An actor behind a protocol of its own, behind two of them, behind its class and another protocol, and as itself. */
static struct { const char *symbol, *callee; const Ty *ty; IrFunc *at; } behind[] = {
    {"hop_named", "m_named", NULL, NULL}, {"hop_deep", "m_deep", NULL, NULL},
    {"hop_both", "m_both", NULL, NULL}, {"hop_own", "m_own", NULL, NULL}
};
enum { BEHIND = sizeof(behind) / sizeof(behind[0]) };
static const Dcl *own_class, *actor;
static Conf own_conf;

TyAnswer ty_conforms(OneCx *in, const Ty *t, const Dcl *proto, const GenSig *gen, const Conf **out) {
    (void)in; (void)gen;
    if (ty_decl(t) != own_class || proto != actor) return TY_NO;
    own_conf = (Conf){.kind = CONF_CONCRETE, .type = t, .proto = proto};
    *out = &own_conf;
    return TY_YES;
}

/* Actor belongs to a stable library, so the table is made when it is first needed. */
bool em_witness_table(EmFn *e, int reg, const Conf *conf) {
    CHECK(conf == &own_conf);
    em_const(e, 0, 0);
    em_runtime(e, "$s4hops3OwnCMa");
    em_lea(e, 1, (EmMem){0, 0});
    em_symbol(e, 0, "$s4hops3OwnCScAAAMc", true);
    em_const(e, 2, 0);
    em_runtime(e, "swift_getWitnessTable");
    em_lea(e, reg, (EmMem){0, 0});
    return em_ok(e);
}

#define SLOTS(...) (IrSlotTy[]){__VA_ARGS__}, (uint32_t)(sizeof((IrSlotTy[]){__VA_ARGS__}) / sizeof(IrSlotTy))

static const IrSig *sig(bool async, bool caller, const Ty *result, const IrSlotTy *params, uint32_t count) {
    IrSlotTy out = {.ty = result, .conv = IR_OUT_TRIVIAL};
    return fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .async = async, .caller_iso = caller, .params = params, .param_count = count,
                               .results = &out, .result_count = result != NULL});
}

static IrFunc *external(const char *symbol, const IrSig *s) {
    IrFunc *f = ONE_NEW(cx->arena, IrFunc);
    *f = (IrFunc){.module = &ir, .symbol = symbol, .linkage = IR_EXTERNAL, .sig = s, .is_declaration = true, .id = ir.funcs.count};
    *ONE_PUSH(cx->arena, &ir.funcs) = f;
    return f;
}

static IrValue *apply(IrBlock *b, IrFunc *f, IrValue *const *args, uint32_t count) {
    IrInst *ref = append(b, IR_FUNCTION_REF_OP, NULL, 0);
    ref->at.func = f;
    IrValue *in[4] = {value(b, fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = f->sig}, fx_fixed(8, 8)), ref)};
    for (uint32_t i = 0; i < count; ++i) in[i + 1] = args[i];
    IrInst *i = append(b, IR_APPLY_OP, in, count + 1);
    return f->sig->result_count ? value(b, f->sig->results[0].ty, i) : NULL;
}

static IrValue *number(IrBlock *b, uint32_t n) { return literal(b, word, one_printf(cx->arena, "%u", n)); }
static void hop(IrBlock *b, IrValue *v) { append(b, IR_HOP_TO_EXECUTOR_OP, &v, 1); }
static void at(IrBlock *b, IrValue *v, uint32_t step) { apply(b, at_func, (IrValue *[]){v, number(b, step)}, 2); }
static void leave(IrBlock *b) {
    IrValue *n = number(b, 0);
    apply(b, pause_func, &n, 1);
}
static IrValue *one(IrBlock *b, IrOp op, IrValue *v, const Ty *ty) { return value(b, ty, append(b, op, &v, 1)); }

static void bodies(void) {
    IrSlotTy actor = {.ty = anyone, .conv = IR_IN_GUARANTEED}, number_slot = {.ty = word, .conv = IR_IN_TRIVIAL};

    IrBlock *b = function(&ir, "hop_visit", sig(true, false, NULL, SLOTS(actor, actor)));
    IrValue **p = b->params.items;
    hop(b, p[0]); at(b, p[0], 1);
    hop(b, p[1]); at(b, p[1], 2);
    hop(b, p[0]); leave(b);
    hop(b, p[0]); at(b, p[0], 3);
    append(b, IR_RETURN_OP, NULL, 0);

    b = function(&ir, "hop_pair", sig(true, false, NULL, SLOTS(actor)));
    hop(b, one(b, IR_EXTRACT_EXECUTOR_OP, b->params.items[0], executor));
    at(b, b->params.items[0], 4);
    append(b, IR_RETURN_OP, NULL, 0);

    /* Synchronous: the register that holds the actor for the runtime belongs to the caller. */
    b = function(&ir, "hop_here", sig(false, false, bit, SLOTS(actor)));
    IrValue *e = one(b, IR_EXTRACT_EXECUTOR_OP, b->params.items[0], executor);
    IrValue *yes = apply(b, current_func, &e, 1);
    append(b, IR_RETURN_OP, &yes, 1);

    b = function(&ir, "hop_isolated", sig(true, false, NULL, SLOTS({.ty = isolated, .conv = IR_IN_GUARANTEED})));
    IrValue *whose = one(b, IR_FUNC_ISOLATION_OP, b->params.items[0], anyone);
    hop(b, whose);
    at(b, whose, 5);
    append(b, IR_RETURN_OP, NULL, 0);

    b = function(&ir, "hop_other", sig(true, false, NULL, SLOTS({.ty = other, .conv = IR_IN_GUARANTEED})));
    hop(b, b->params.items[0]);
    apply(b, other_func, b->params.items, 1);
    append(b, IR_RETURN_OP, NULL, 0);

    for (uint32_t i = 0; i < BEHIND; ++i) {
        b = function(&ir, behind[i].symbol, sig(true, false, NULL, SLOTS({.ty = behind[i].ty, .conv = IR_IN_GUARANTEED})));
        hop(b, b->params.items[0]);
        apply(b, behind[i].at, b->params.items, 1);
        leave(b);
        hop(b, one(b, IR_EXTRACT_EXECUTOR_OP, b->params.items[0], executor));
        apply(b, behind[i].at, b->params.items, 1);
        append(b, IR_RETURN_OP, NULL, 0);
    }

    /* A closure, called on an actor and with the function after it on another. */
    b = function(&ir, "hop_call", sig(true, false, word, SLOTS(actor, {.ty = closure, .conv = IR_IN_GUARANTEED}, number_slot)));
    p = b->params.items;
    hop(b, p[0]);
    IrValue *first = value(b, word, append(b, IR_APPLY_OP, (IrValue *[]){p[1], p[2]}, 2));
    hop(b, p[0]); at(b, p[0], 6);
    IrValue *second = value(b, word, append(b, IR_APPLY_OP, (IrValue *[]){p[1], first}, 2));
    append(b, IR_RETURN_OP, &second, 1);

    /* The caller's actor comes first, is passed on, and is where the function returns. */
    b = function(&ir, "hop_borrowed", sig(true, true, word, SLOTS(actor, number_slot)));
    p = b->params.items;
    IrValue *n = apply(b, borrowed_func, p, 2);
    leave(b);
    hop(b, p[0]);
    n = apply(b, borrowed_func, (IrValue *[]){p[0], n}, 2);
    append(b, IR_RETURN_OP, &n, 1);
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    cx = one_test_cx("Hops");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "Hops");
    ir.cx = cx;
    word = ty_builtin(cx, "Int64");
    bit = ty_builtin(cx, "Int1");
    executor = fx_type(cx, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr("Executor")}, fx_fixed(16, 8));
    TlInfo two = fx_fixed(16, 8);
    two.is.trivial = false;
    actor = fx_decl(cx, DCL_PROTOCOL, "Actor", DCL_F_CLASS_BOUND | DCL_F_RESILIENT, NULL);
    fx_actor(actor);
    /* nil included: the fixture knows no Optional */
    anyone = fx_type(cx, (Ty){.kind = TY_EXIST, .as.exist = {.protos = &actor, .proto_count = 1, .any_object = true}}, two);
    other = ty_nominal(cx, fx_decl(cx, DCL_ACTOR, "Other", DCL_F_DEFAULT_ACTOR, NULL), NULL, 0);
    static const Dcl *apart, *named, *deep;
    apart = fx_decl(cx, DCL_PROTOCOL, "Apart", 0, NULL);
    named = fx_decl(cx, DCL_PROTOCOL, "Named", 0, NULL);
    deep = fx_decl(cx, DCL_PROTOCOL, "Deep", 0, NULL);
    own_class = fx_decl(cx, DCL_ACTOR, "Own", 0, NULL);
    static DclReq first = {.kind = DCL_REQ_BASE}, both[2] = {{.kind = DCL_REQ_BASE}, {.kind = DCL_REQ_BASE}};
    first.proto = actor;
    both[0].proto = apart;
    both[1].proto = named;
    fx_requirements(named, &first, 1);
    fx_requirements(deep, both, 2);
    const Ty *own = ty_nominal(cx, own_class, NULL, 0);
    fx_one_word(own);
    behind[0].ty = fx_type(cx, (Ty){.kind = TY_EXIST, .as.exist = {.protos = &named, .proto_count = 1}}, two);
    behind[1].ty = fx_type(cx, (Ty){.kind = TY_EXIST, .as.exist = {.protos = &deep, .proto_count = 1}}, two);
    behind[2].ty = fx_type(cx, (Ty){.kind = TY_EXIST, .as.exist = {.protos = &apart, .proto_count = 1, .superclass = own}}, two);
    behind[3].ty = own;
    const IrSig *plain = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK, .erased_iso = true});
    isolated = fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = plain}, two);
    IrSlotTy in = {.ty = word, .conv = IR_IN_TRIVIAL}, out = {.ty = word, .conv = IR_OUT_TRIVIAL};
    const IrSig *thick = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK, .async = true, .params = &in, .param_count = 1, .results = &out, .result_count = 1});
    closure = fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = thick}, two);
    IrSlotTy a = {.ty = anyone, .conv = IR_IN_GUARANTEED}, n = {.ty = word, .conv = IR_IN_TRIVIAL};
    pause_func = external("m_pause", sig(true, false, NULL, &n, 1));
    at_func = external("m_at", sig(false, false, NULL, SLOTS(a, n)));
    current_func = external("m_current", sig(false, false, bit, SLOTS({.ty = executor, .conv = IR_IN_TRIVIAL})));
    other_func = external("m_other", sig(false, false, NULL, SLOTS({.ty = other, .conv = IR_IN_GUARANTEED})));
    for (uint32_t i = 0; i < BEHIND; ++i)
        behind[i].at = external(behind[i].callee, sig(false, false, NULL, SLOTS({.ty = behind[i].ty, .conv = IR_IN_GUARANTEED})));
    borrowed_func = external("m_borrowed", sig(true, true, word, SLOTS(a, n)));
    bodies();
    EmModule *em = em_module_new(cx, &ir, cg);
    bool ok = em != NULL;
    if (ok) em_async_module(em)->poison = true;
    for (uint32_t i = 0; ok && i < ir.funcs.count; ++i) ok = em_function(em, ir.funcs.items[i]);
    ok = ok && em_finish(em) && cg_mod_write_obj(cg, argv[1], CG_PLAT_MACOS);
    for (uint32_t i = 0; i < cx->refusals.count; ++i) fprintf(stderr, "%s %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
