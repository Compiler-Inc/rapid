/*
 * lw_reabstract.c: one value under another abstraction or with another function type, and the body that all thunks
 * between Swift conventions share.
 *
 * lw_to_lowered is the only way from one lowered type to another. Functions inside of tuples and optionals are converted
 * where they are; a change of formal types is left to the conversions of the language. What a thunk does with its
 * parameters and results is the same thing once more, slot by slot.
 */
#include "lw.h"
#include "lw_foreign.h"
#include "lw_isolation.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P17 and P18); these lines go when they are there. */
bool lw_spread(LwFn *f, LwVal v, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *out);
bool lw_gather(LwFn *f, const LwVal *parts, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at,
               LwVal *out);
LwVal lw_recast(LwFn *f, LwVal v, IrOp op, const Ty *to);
LwVal lw_to_lowered(LwFn *f, LwVal v, const Ty *to);
TlPattern lw_pattern_here(LwFn *f, TlPattern pattern);
LwVal lw_partial(LwFn *f, const LwCallee *callee, IrValue *isolation, const LwVal *captures, uint32_t count,
                 const Ty *to);
LwVal lw_closure(LwFn *f, const TtBody *c, TlPattern pattern);
bool lw_closure_uses_generics(const TtBody *c);
IrValue *lw_none_object(LwFn *f, const Ty *optional);
bool lw_forward_call(LwFn *f, const LwCallee *callee, uint32_t own_tail, LwVal self);
bool lw_forward_pairs(LwFn *f, const LwCallee *callee, uint32_t own_tail, LwVal self, const TlSlotPair *pairs, uint32_t pair_count);
LwVal lw_look(LwFn *f, LwVal v);

static LwVal nothing(LwFn *f, OneWhy why, OneCap cap, const char *what) {
    lw_refuse(f, why, cap, f->b.loc, "%s", what);
    return lw_plain(NULL);
}

/* Types are held as the signature around them says: a T that is a class is an object. */
TlPattern lw_pattern_here(LwFn *f, TlPattern pattern) {
    if (!pattern.orig && !pattern.opaque && !pattern.sig) pattern.sig = f->sig;
    return pattern;
}

/* ---- Optionals ---- */

/* The cases of Optional: the one with a payload, and the other. */
static const Dcl *optional_case(LwFn *f, const Ty *optional, bool some) {
    const Dcl *decl = ty_decl(optional);
    DclList cases = {0};
    if (decl && dcl_cases(f->cx, decl, &cases)) {
        for (uint32_t i = 0; i < cases.count; i++) {
            const DclParam *payload;
            uint32_t count;
            if (dcl_params(f->cx, cases.items[i], &payload, &count) && (count != 0) == some) return cases.items[i];
        }
    }
    lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_OPTIONALS, f->b.loc, "the cases of an optional are not known");
    return NULL;
}

IrValue *lw_none_object(LwFn *f, const Ty *optional) {
    const Dcl *none = optional_case(f, optional, false);
    return none ? irb_enum(&f->b, optional, none, NULL) : NULL;
}

static bool is_object(LwFn *f, const Ty *t) { return ty_is_class(f->cx, t, f->sig) || ty_is_object_existential(t); }

/* The result of an override that was found in the entry of its superclass: that one returns `O?` or `O`, the override a P,
 * and never nil. The pointer is the same. Anything else comes back as it is. */
LwVal lw_narrowed(LwFn *f, LwVal v, const Ty *to) {
    const Ty *held = v.v ? ty_wrapped(f->cx, v.v->ty) : NULL;
    if (!v.v || v.v->ty == to || !is_object(f, to) || !is_object(f, held ? held : v.v->ty)) return v;
    if (v.v->is_addr) v = lw_finish(f, v, lw_want(LW_OWNED));
    if (held) {
        const Dcl *some = optional_case(f, v.v->ty, true);
        if (!some) return lw_plain(NULL);
        IrValue *whole = lw_forward(f, v);
        v = lw_own(f, irb_inst(&f->b, IR_UNCHECKED_ENUM_DATA_OP, &whole, 1, &(IrAttrs){.decl = some}, NULL, 0)->results[0]);
    }
    return ty_is(to, TY_EXIST) || ty_is(v.v->ty, TY_EXIST) ? v : lw_recast(f, v, IR_UNCHECKED_REF_CAST_OP, to);
}

static LwVal wrap_addr(LwFn *f, LwVal v, const Ty *to, const Dcl *some) {
    IrValue *memory = lw_temp(f, to);
    IrValue *slot = irb_inst(&f->b, IR_INIT_ENUM_DATA_ADDR_OP, &memory, 1, &(IrAttrs){.decl = some}, NULL, 0)->results[0];
    lw_put(f, v, slot);
    irb_inst(&f->b, IR_INJECT_ENUM_ADDR_OP, &memory, 1, &(IrAttrs){.decl = some}, NULL, 0);
    return lw_own(f, memory);
}

static LwVal wrap(LwFn *f, LwVal v, const Ty *to) {
    const Dcl *some = optional_case(f, to, true);
    v = lw_to_lowered(f, v, ty_wrapped(f->cx, to));
    if (!some || !v.v) return lw_plain(NULL);
    if (lw_class(f, to).address_only) return wrap_addr(f, v, to, some);
    return lw_own(f, irb_enum(&f->b, to, some, lw_forward(f, v)));
}

static LwVal to_lowered(LwFn *f, LwVal v, const Ty *to, const TyFunc *callback);

static LwVal map_optional_addr(LwFn *f, LwVal v, const Ty *to, const Dcl *some, const Dcl *none,
                               bool from_addr, bool to_addr, const TyFunc *callback) {
    IrB *b = &f->b;
    const Ty *from = v.v->ty;
    IrValue *whole = NULL;
    if (from_addr) {
        if (v.v->is_addr && v.cleanup.index) {
            lw_cleanup_off(f, v.cleanup);
            whole = v.v;
        } else {
            whole = lw_temp(f, from);
            lw_put(f, v, whole);
        }
    } else {
        whole = lw_forward(f, v);
    }
    IrBlock *blocks[2] = {irb_block(b), irb_block(b)}, *end = irb_block(b);
    const IrCase cases[2] = {{.decl = some}, {.decl = none}};
    const bool reachable = irb_reachable(b);
    IrValue *result = to_addr ? lw_temp(f, to)
                              : irb_param(b, end, to, false, lw_class(f, to).trivial ? IR_NONE : IR_OWNED);
    IrValue *payload = NULL;
    if (from_addr) {
        const IrAttrs at = {.cases = cases, .case_count = 2,
                            .succs = (IrSucc[]){{.block = blocks[0], .first = 1}, {.block = blocks[1], .first = 1}},
                            .succ_count = 2};
        irb_inst(b, IR_SWITCH_ENUM_ADDR_OP, &whole, 1, &at, NULL, 0);
    } else {
        payload = irb_param(b, blocks[0], ty_wrapped(f->cx, from), false, whole->own);
        irb_switch_enum(b, whole, cases, blocks, 2);
    }

    irb_at(b, blocks[0]);
    const LwScope scope = lw_scope(f);
    if (from_addr) {
        payload = irb_inst(b, IR_TAKE_ENUM_DATA_ADDR_OP, &whole, 1, &(IrAttrs){.decl = some}, NULL, 0)->results[0];
    }
    LwVal inner = to_lowered(f, lw_own(f, payload), ty_wrapped(f->cx, to), callback);
    if (!inner.v) return lw_plain(NULL);
    if (to_addr) {
        IrValue *slot = irb_inst(b, IR_INIT_ENUM_DATA_ADDR_OP, &result, 1, &(IrAttrs){.decl = some}, NULL, 0)->results[0];
        lw_put(f, inner, slot);
        irb_inst(b, IR_INJECT_ENUM_ADDR_OP, &result, 1, &(IrAttrs){.decl = some}, NULL, 0);
        lw_end_scope(f, scope);
        irb_br(b, end, NULL, 0);
    } else {
        IrValue *made = irb_enum(b, to, some, lw_forward(f, inner));
        lw_end_scope(f, scope);
        irb_br(b, end, &made, 1);
    }

    irb_at(b, blocks[1]);
    if (to_addr) {
        irb_inst(b, IR_INJECT_ENUM_ADDR_OP, &result, 1, &(IrAttrs){.decl = none}, NULL, 0);
        irb_br(b, end, NULL, 0);
    } else {
        IrValue *made = irb_enum(b, to, none, NULL);
        irb_br(b, end, &made, 1);
    }
    irb_at(b, reachable ? end : NULL);
    return lw_own(f, result);
}

static LwVal map_optional(LwFn *f, LwVal v, const Ty *to, const TyFunc *callback) {
    const Ty *from = v.v->ty;
    const Dcl *some = optional_case(f, from, true), *none = optional_case(f, from, false);
    if (!some || !none) return lw_plain(NULL);
    const bool from_addr = lw_class(f, from).address_only, to_addr = lw_class(f, to).address_only;
    if (from_addr || to_addr) return map_optional_addr(f, v, to, some, none, from_addr, to_addr, callback);
    IrB *b = &f->b;
    IrBlock *blocks[2] = {irb_block(b), irb_block(b)}, *end = irb_block(b);
    const IrCase cases[2] = {{.decl = some}, {.decl = none}};
    IrValue *whole = lw_forward(f, v);
    const bool reachable = irb_reachable(b);
    IrValue *payload = irb_param(b, blocks[0], ty_wrapped(f->cx, from), false, whole->own);
    IrValue *result = irb_param(b, end, to, false, lw_class(f, to).trivial ? IR_NONE : IR_OWNED);
    irb_switch_enum(b, whole, cases, blocks, 2);

    irb_at(b, blocks[0]);
    const LwScope scope = lw_scope(f);
    LwVal inner = to_lowered(f, lw_own(f, payload), ty_wrapped(f->cx, to), callback);
    if (!inner.v) return lw_plain(NULL);
    IrValue *made = irb_enum(b, to, some, lw_forward(f, inner));
    lw_end_scope(f, scope);
    irb_br(b, end, &made, 1);

    irb_at(b, blocks[1]);
    made = irb_enum(b, to, none, NULL);
    irb_br(b, end, &made, 1);
    irb_at(b, reachable ? end : NULL);
    return lw_own(f, result);
}

/* ---- Tuples ---- */

static IrSlotTy *slots_of(LwFn *f, const Ty *tuple) {
    IrSlotTy *slots = ONE_NEW_N(f->cx->arena, IrSlotTy, tuple->as.tuple.count + 1);
    for (uint32_t i = 0; i < tuple->as.tuple.count; i++) slots[i].ty = tuple->as.tuple.elems[i].type;
    return slots;
}

static LwVal *split(LwFn *f, LwVal v, const Ty *tuple) {
    const uint32_t n = tuple->as.tuple.count;
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, n + 1);
    uint32_t at = 0;
    return lw_spread(f, v, tuple, slots_of(f, tuple), n, &at, parts) ? parts : NULL;
}

static LwVal join(LwFn *f, const LwVal *parts, const Ty *tuple) {
    LwVal whole;
    uint32_t at = 0;
    return lw_gather(f, parts, tuple, slots_of(f, tuple), tuple->as.tuple.count, &at, &whole) ? whole : lw_plain(NULL);
}

static LwVal convert_tuple(LwFn *f, LwVal v, const Ty *to) {
    LwVal *parts = split(f, v, v.v->ty);
    if (!parts) return lw_plain(NULL);
    for (uint32_t i = 0; i < to->as.tuple.count; i++) {
        parts[i] = lw_to_lowered(f, parts[i], to->as.tuple.elems[i].type);
        if (!parts[i].v) return lw_plain(NULL);
    }
    return join(f, parts, to);
}

/* ---- Metatypes, classes, and conversions of the language ---- */

static bool is_metatype(const Ty *t) { return ty_is(t, TY_METATYPE) || ty_is(t, TY_EXIST_META); }

/* The formal type of a lowered one; NULL for functions, which do not remember theirs. */
static const Ty *formal_type(LwFn *f, const Ty *t) {
    if (!(t->flags & TY_HAS_LOWERED)) return t;
    return is_metatype(t) ? ty_metatype_as(f->cx, t, TY_META_NONE) : NULL;
}

static LwVal convert_metatype(LwFn *f, LwVal v, const Ty *formal, const Ty *to) {
    IrValue *held = lw_borrowed(f, v);
    if (held->ty->meta == TY_META_THIN || to->meta == TY_META_THIN) return lw_plain(lw_metatype(f, formal, to));
    const IrOp op = to->meta == TY_META_OBJC ? IR_THICK_TO_OBJC_META_OP : IR_OBJC_TO_THICK_META_OP;
    return lw_plain(irb_cast(&f->b, op, held, formal));
}

static bool is_superclass(LwFn *f, const Ty *t, const Ty *of) {
    if (!ty_is(t, TY_NOMINAL) || !ty_is_class(f->cx, t, f->sig) || !ty_is_class(f->cx, of, f->sig)) return false;
    if (ty_is(of, TY_EXIST)) return false;
    while (ty_known(of) && of != t) of = ty_superclass(f->cx, of, f->sig);
    return of == t;
}


static LwVal convert_formal(LwFn *f, LwVal v, const Ty *to) {
    const Ty *from = formal_type(f, v.v->ty), *wanted = formal_type(f, to);
    if (!from || !wanted || from == wanted) {
        return nothing(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, "a value has a type that nothing converts to the wanted one");
    }
    v = lw_to_lowered(f, v, tl_lower(f->cx, from, lw_pattern_here(f, tl_exact())));
    if (!v.v) return v;
    TtExpr *hole = tt_expr(f->cx, TT_E_PLACEHOLDER, from, f->b.loc);
    hole->as.hole = tt_new_hole(f->cx);
    lw_bind_hole(f, hole->as.hole, v);
    const TtExpr *converted = tt_convert(f->cx, hole, wanted, f->sig, false);
    LwVal out;
    if (!converted || !lw_expr(f, converted, lw_want(LW_OWNED), &out) || !out.v) return lw_plain(NULL);
    if (out.v->ty != tl_lower(f->cx, wanted, lw_pattern_here(f, tl_exact()))) {
        return nothing(f, ONE_WHY_BUG, ONE_CAP_CLOSURES, "a conversion gives another type than it was asked for");
    }
    return lw_to_lowered(f, out, to);
}

/* ---- Function values ---- */

static bool needs_signature(const Ty *t) { return (t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_PACK)) != 0; }

/* A thunk has the parameters of `to` and behind them the function that it stands in front of. One that makes an
 * @isolated(any) function has the actor between them. */
static const IrSig *thunk_sig(OneCx *cx, const IrSig *from, const IrSig *to, const GenSig *generics) {
    const Ty *inner = ty_lfunc(cx, from);
    const Ty *actor = to->erased_iso ? ir_isolation_type(cx) : NULL;
    if (to->erased_iso && !actor) return NULL;
    IrSlotTy *params = ONE_NEW_N(cx->arena, IrSlotTy, to->param_count + 2);
    uint32_t n = to->param_count;
    for (uint32_t i = 0; i < n; i++) params[i] = to->params[i];
    if (actor) params[n++] = (IrSlotTy){.ty = tl_lower(cx, actor, tl_exact()), .conv = IR_IN_GUARANTEED};
    params[n++] =
        (IrSlotTy){.ty = inner, .conv = tl_class(cx, inner, generics).trivial ? IR_IN_TRIVIAL : IR_IN_GUARANTEED};
    IrSig sig = *to;
    sig.rep = IR_REP_THIN;
    sig.sendable = sig.noescape = sig.erased_iso = false;
    sig.generics = generics;
    sig.params = params;
    sig.param_count = n;
    return ir_sig(cx, &sig);
}

/* The actor that a function value of the formal type `t` belongs to, borrowed. */
static LwVal actor_of(LwFn *f, LwVal func, const TyFunc *t, const Ty *any) {
    DclIso iso = {.kind = DCL_ISO_NONE};
    if (t->iso == TY_ISO_GLOBAL_ACTOR) iso = (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = t->global_actor};
    else if (t->iso == TY_ISO_ERASED) iso.kind = DCL_ISO_ERASED;
    else if (t->iso != TY_ISO_NONE) {
        return nothing(f, ONE_WHY_TODO, ONE_CAP_ISOLATION, "a function on the actor of a parameter or caller as one that carries its actor");
    }
    IrValue *actor = lw_actor_of(f, iso, iso.kind == DCL_ISO_ERASED ? lw_borrowed(f, func) : NULL);
    return actor ? lw_to_lowered(f, lw_plain(actor), tl_lower(f->cx, any, tl_exact())) : lw_plain(NULL);
}

typedef struct OpenedList { ONE_VEC(const Ty *) found; } OpenedList;

static void collect_opened(OneCx *cx, OpenedList *c, const Ty *t) {
    if (!t || !(t->flags & TY_HAS_OPENED)) return;
    switch (t->kind) {
        case TY_OPENED:
            for (uint32_t i = 0; i < c->found.count; i++) {
                if (c->found.items[i]->as.opened.id == t->as.opened.id) return;
            }
            *ONE_PUSH(cx->scratch, &c->found) = t;
            return;
        case TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) collect_opened(cx, c, t->as.nominal.args[i]);
            return;
        case TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; i++) collect_opened(cx, c, t->as.tuple.elems[i].type);
            return;
        case TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) collect_opened(cx, c, t->as.func.params[i].type);
            collect_opened(cx, c, t->as.func.result);
            collect_opened(cx, c, t->as.func.thrown);
            return;
        case TY_LFUNC: {
            const IrSig *s = t->as.lfunc;
            for (uint32_t i = 0; i < s->param_count; i++) collect_opened(cx, c, s->params[i].ty);
            for (uint32_t i = 0; i < s->result_count; i++) collect_opened(cx, c, s->results[i].ty);
            for (uint32_t i = 0; i < s->yield_count; i++) collect_opened(cx, c, s->yields[i].ty);
            if (s->error) collect_opened(cx, c, s->error->ty);
            return;
        }
        case TY_METATYPE: case TY_EXIST_META: case TY_SELF: case TY_PACK_EXPANSION: case TY_BLOCK_STORAGE:
            collect_opened(cx, c, t->as.inner);
            return;
        case TY_ASSOC: collect_opened(cx, c, t->as.assoc.base); return;
        case TY_REF: collect_opened(cx, c, t->as.ref.type); return;
        case TY_PACK:
            for (uint32_t i = 0; i < t->as.pack.count; i++) collect_opened(cx, c, t->as.pack.elems[i]);
            return;
        default: return;
    }
}

static const Ty *opened_to_param(OneCx *cx, const Ty *t, const OpenedList *c, uint32_t depth) {
    if (!t || !(t->flags & TY_HAS_OPENED)) return t;
    for (uint32_t i = 0; i < c->found.count; i++) {
        t = ty_replace_opened(cx, t, c->found.items[i]->as.opened.id, ty_param(cx, depth, i, false));
    }
    return t;
}

static LwVal through_opened_thunk(LwFn *f, LwVal v, const IrSig *from, const IrSig *target, const Ty *to) {
    OneCx *cx = f->cx;
    OpenedList oc = {0};
    for (uint32_t i = 0; i < target->param_count; i++) collect_opened(cx, &oc, target->params[i].ty);
    for (uint32_t i = 0; i < target->result_count; i++) collect_opened(cx, &oc, target->results[i].ty);
    for (uint32_t i = 0; i < target->yield_count; i++) collect_opened(cx, &oc, target->yields[i].ty);
    if (target->error) collect_opened(cx, &oc, target->error->ty);
    if (!oc.found.count) return nothing(f, ONE_WHY_TODO, ONE_CAP_CLOSURES, "a function over an opened type with other conventions");

    const GenSig *outer = f->sig;
    const uint32_t od = outer ? outer->depth_count : 0;
    const uint32_t op = outer ? outer->param_count : 0;
    const uint32_t oreq = outer ? outer->req_count : 0;
    uint32_t *depths = ONE_NEW_N(cx->scratch, uint32_t, od + 1);
    for (uint32_t i = 0; i < od; i++) depths[i] = outer->depth_counts[i];
    depths[od] = oc.found.count;
    ONE_VEC(GenParam) gparams = {0};
    ONE_VEC(GenReq) greqs = {0};
    for (uint32_t i = 0; i < op; i++) *ONE_PUSH(cx->scratch, &gparams) = outer->params[i];
    for (uint32_t i = 0; i < oreq; i++) *ONE_PUSH(cx->scratch, &greqs) = outer->reqs[i];
    const Ty **sub_types = ONE_NEW_N(cx->scratch, const Ty *, op + oc.found.count);
    uint32_t si = 0;
    for (uint32_t d = 0; d < od; d++) {
        for (uint32_t idx = 0; idx < outer->depth_counts[d]; idx++, si++)
            sub_types[si] = ty_param(cx, d, idx, outer->params[si].is_pack);
    }
    for (uint32_t i = 0; i < oc.found.count; i++) {
        const Ty *ex = oc.found.items[i]->as.opened.exist;
        if (!ty_is(ex, TY_EXIST) || ex->as.exist.req_count) {
            return nothing(f, ONE_WHY_TODO, ONE_CAP_CLOSURES, "a function over an opened type with other conventions");
        }
        const Ty *gp = ty_param(cx, od, i, false);
        *ONE_PUSH(cx->scratch, &gparams) = (GenParam){
            .not_copyable = (ex->as.exist.inverses & TY_NOT_COPYABLE) != 0,
            .not_escapable = (ex->as.exist.inverses & TY_NOT_ESCAPABLE) != 0,
        };
        if (ex->as.exist.superclass) *ONE_PUSH(cx->scratch, &greqs) = (GenReq){.kind = GEN_SUPERCLASS, .subject = gp, .type = ex->as.exist.superclass};
        if (ex->as.exist.any_object) *ONE_PUSH(cx->scratch, &greqs) = (GenReq){.kind = GEN_ANY_OBJECT, .subject = gp};
        for (uint32_t p = 0; p < ex->as.exist.proto_count; p++)
            *ONE_PUSH(cx->scratch, &greqs) = (GenReq){.kind = GEN_CONFORMS, .subject = gp, .proto = ex->as.exist.protos[p]};
        sub_types[si++] = oc.found.items[i];
    }
    const GenSig *tsig = ty_sig(cx, depths, od + 1, gparams.items, greqs.items, greqs.count);
    const Substs *subs = tsig ? ty_substs(cx, tsig, sub_types, f->sig) : NULL;
    if (!tsig || !subs) return nothing(f, ONE_WHY_TODO, ONE_CAP_CLOSURES, "a function over an opened type with other conventions");

    IrSig raw = *target;
    IrSlotTy *ps = ONE_NEW_N(cx->arena, IrSlotTy, target->param_count + 1);
    for (uint32_t i = 0; i < target->param_count; i++) {
        ps[i] = target->params[i];
        ps[i].ty = opened_to_param(cx, ps[i].ty, &oc, od);
    }
    raw.params = ps;
    IrSlotTy *rs = ONE_NEW_N(cx->arena, IrSlotTy, target->result_count + 1);
    for (uint32_t i = 0; i < target->result_count; i++) {
        rs[i] = target->results[i];
        rs[i].ty = opened_to_param(cx, rs[i].ty, &oc, od);
    }
    raw.results = rs;
    IrSlotTy *ys = ONE_NEW_N(cx->arena, IrSlotTy, target->yield_count + 1);
    for (uint32_t i = 0; i < target->yield_count; i++) {
        ys[i] = target->yields[i];
        ys[i].ty = opened_to_param(cx, ys[i].ty, &oc, od);
    }
    raw.yields = ys;
    if (target->error) {
        IrSlotTy *err = ONE_NEW(cx->arena, IrSlotTy);
        *err = *target->error;
        err->ty = opened_to_param(cx, err->ty, &oc, od);
        raw.error = err;
    }
    const IrSig *gen_target = ir_sig(cx, &raw);
    const IrSig *sig = gen_target ? thunk_sig(cx, from, gen_target, tsig) : NULL;
    if (!sig) return nothing(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, "the signature of a thunk is not known");
    const char *symbol = one_printf(cx->arena, "%s$opened_thunk_%u", f->func->symbol, f->m->funcs.count);
    IrFunc *thunk = ir_func(f->m, symbol, IR_PRIVATE, sig, NULL);
    if (!thunk) return lw_plain(NULL);
    thunk->linkage = IR_PRIVATE;
    thunk->generics = tsig;
    thunk->loc = f->b.loc;
    thunk->is_thunk = thunk->is_transparent = true;
    LwFn *tf = lw_begin(f->m, thunk, f->b.loc);
    if (tf->b.block) {
        const LwCallee inner = {.func = lw_param(tf, sig->param_count - 1).v, .sig = from};
        if (!lw_forward_call(tf, &inner, 1, lw_plain(NULL))) { (void)lw_end(tf); return lw_plain(NULL); }
    }
    if (!lw_end(tf)) return lw_plain(NULL);
    const LwCallee callee = {.func = irb_func_ref(&f->b, thunk), .sig = sig, .subs = subs};
    return lw_partial(f, &callee, NULL, &v, 1, to);
}

/* `is`: the formal type of `v`, NULL if only its signature is known. That says nothing about a global actor, so then neither
 * side may depend on one. An async function goes to its actor itself; the thunk does that for one that is not. */
static LwVal through_thunk(LwFn *f, LwVal v, const IrSig *from, const TyFunc *is, const Ty *to) {
    OneCx *cx = f->cx;
    IrSig escaping = *to->as.lfunc;
    if (escaping.rep != IR_REP_THICK || escaping.generics) {
        return nothing(f, ONE_WHY_TODO, ONE_CAP_CLOSURES, "a reabstraction thunk for a function that is not a closure");
    }
    const TyFunc erased = {.iso = TY_ISO_ERASED};
    if (from->erased_iso) is = &erased;
    if ((escaping.erased_iso && !is) || (from->erased_iso && !escaping.erased_iso && !from->async && !escaping.async)) {
        return nothing(f, ONE_WHY_TODO, ONE_CAP_ISOLATION, "a conversion between isolated function types");
    }
    if ((v.v->ty->flags | to->flags) & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT | TY_HAS_SELF)) {
        if ((to->flags & TY_HAS_OPENED) && !(v.v->ty->flags & TY_HAS_OPENED) &&
            !((v.v->ty->flags | to->flags) & (TY_HAS_PACK_ELEMENT | TY_HAS_SELF)) &&
            !escaping.erased_iso && !from->erased_iso && from->async == escaping.async) {
            escaping.noescape = false;
            return through_opened_thunk(f, v, from, ir_sig(cx, &escaping), to);
        }
        return nothing(f, ONE_WHY_TODO, ONE_CAP_CLOSURES, "a function over an opened type with other conventions");
    }
    escaping.noescape = false;
    const IrSig *target = ir_sig(cx, &escaping);
    const GenSig *generics = needs_signature(v.v->ty) || needs_signature(to) ? f->sig : NULL;
    const bool goes = is && is->iso == TY_ISO_GLOBAL_ACTOR && !from->async && target->async;
    const char *symbol = rq_reabstraction(cx, from, target, generics, goes ? is->global_actor : NULL, f->b.loc);
    if (!symbol) return nothing(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, "the symbol of a thunk is not known");
    const IrSig *sig = thunk_sig(cx, from, target, generics);
    IrFunc *thunk = sig ? ir_func(f->m, symbol, IR_SHARED, sig, NULL) : NULL;
    if (!thunk) return lw_plain(NULL);
    thunk->is_thunk = true;
    const LwCallee callee = {.func = irb_func_ref(&f->b, thunk), .sig = thunk->sig,
                             .subs = generics ? ty_substs_identity(cx, generics) : NULL};
    if (!target->erased_iso) return lw_partial(f, &callee, NULL, &v, 1, to);
    /* The closure carries the actor for whoever asks, and the thunk gets it as a parameter, as in stock. The function is
     * asked and then kept, so one in memory is read once. */
    if (v.v->is_addr) v = lw_own(f, lw_forward(f, v));
    LwVal actor = actor_of(f, v, is, ir_isolation_type(cx));
    if (!actor.v) return actor;
    actor = lw_copy(f, actor);
    const LwVal captures[2] = {lw_copy(f, actor), v};
    return lw_partial(f, &callee, lw_borrowed(f, actor), captures, 2, to);
}

/* The same function under another type. What stays with its owner is borrowed first, as in lw_recast. */
static LwVal retyped(LwFn *f, LwVal v, const IrSig *sig) {
    const bool ours = v.cleanup.index != 0;
    IrValue *held = ours ? lw_forward(f, v) : lw_borrowed(f, v);
    if (!ours && held->own == IR_OWNED) {
        held = irb_borrow(&f->b, held);
        lw_push_end_borrow(f, held);
    }
    IrValue *result = irb_inst(&f->b, IR_CONVERT_FUNCTION_OP, &held, 1, &(IrAttrs){.sig = sig}, NULL, 0)->results[0];
    return ours ? lw_own(f, result) : lw_plain(result);
}

static LwVal convert_function(LwFn *f, LwVal v, const TyFunc *is, const Ty *to) {
    const IrSig *from = v.v->ty->as.lfunc, *sig = to->as.lfunc;
    if (from->noescape && !sig->noescape) {
        return nothing(f, ONE_WHY_BUG, ONE_CAP_CLOSURES, "a closure that may not escape is used as one that may");
    }
    IrSig told = *from;                                      /* an async function goes to the actor that it carries itself */
    if (from->async) told.erased_iso = sig->erased_iso && from->erased_iso;
    if (!tl_same_abi(f->cx, ir_sig(f->cx, &told), sig)) return through_thunk(f, v, from, is, to);
    if (from->noescape || !sig->noescape) return retyped(f, v, sig);
    IrValue *held = lw_borrowed(f, v);                       /* whoever owns it keeps it for as long */
    return lw_plain(irb_inst(&f->b, IR_CONVERT_ESCAPE_OP, &held, 1, &(IrAttrs){.sig = sig}, NULL, 0)->results[0]);
}

/* ---- Any lowered type to another ---- */

static uint32_t optional_depth(OneCx *cx, const Ty *t) {
    uint32_t n = 0;
    while ((t = ty_wrapped(cx, t)) != NULL) n++;
    return n;
}

/* When forwarding a callback, keep its formal isolation through each optional payload. */
static LwVal to_lowered(LwFn *f, LwVal v, const Ty *to, const TyFunc *callback) {
    OneCx *cx = f->cx;
    if (!ty_known(to)) return nothing(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, "the type that a value should get is not known");
    if (!v.v) v = lw_plain(irb_tuple(&f->b, ty_void(cx), NULL, 0));
    const Ty *from = v.v->ty;
    if (from == to) return v;
    if (lw_as_self(f, &v, to)) return v;                     /* `Self.make()` in a class: the metatype in both, one of them named Self */
    if (ty_is(from, TY_LFUNC) && ty_is(to, TY_LFUNC)) return convert_function(f, v, callback, to);
    if (is_metatype(from) && is_metatype(to)) {
        const Ty *formal = formal_type(f, from);
        if (formal == formal_type(f, to)) return convert_metatype(f, v, formal, to);
    }
    if ((from->flags | to->flags) & TY_HAS_LOWERED) {
        if (ty_is(from, TY_TUPLE) && ty_is(to, TY_TUPLE) && from->as.tuple.count == to->as.tuple.count) {
            return convert_tuple(f, v, to);
        }
        const uint32_t have = optional_depth(cx, from), need = optional_depth(cx, to);
        if (need > have) return wrap(f, v, to);
        if (need && need == have) return map_optional(f, v, to, callback);
    }
    if (is_superclass(f, to, from)) return lw_recast(f, v, IR_UPCAST_OP, to);
    return convert_formal(f, v, to);
}

/* Gives an object or an address of type `to`; v NULL after a refusal. */
LwVal lw_to_lowered(LwFn *f, LwVal v, const Ty *to) { return to_lowered(f, v, to, NULL); }

LwVal lw_reabstract(LwFn *f, LwVal v, const Ty *formal, TlPattern from, TlPattern to) {
    (void)from;                                              /* the type of the value says it */
    return lw_to_lowered(f, v, tl_lower(f->cx, formal, lw_pattern_here(f, to)));
}

/* ---- The conversion of the tree ---- */

/* Nothing but marks differ, or one throws and the other never does: the pattern for one is right for the other. */
static bool same_values(const TyFunc *a, const TyFunc *b) {
    if (a->param_count != b->param_count || a->result != b->result) return false;
    if (a->thrown != b->thrown && (a->thrown || a->async || !ty_is(b->thrown, TY_EXIST))) return false;
    if (a->async != b->async || a->iso != b->iso) return false;
    for (uint32_t i = 0; i < a->param_count; i++) {
        if (a->params[i].type != b->params[i].type || a->params[i].own != b->params[i].own) return false;
    }
    return true;
}

/* A signature does not say which actor a function belongs to, so what depends on it needs the formal type. */
static bool needs_actor(const TyFunc *from, const TyFunc *to) {
    if (from->iso == TY_ISO_ERASED) return false;
    return to->iso == TY_ISO_ERASED || (from->iso == TY_ISO_GLOBAL_ACTOR && !from->async && to->async);
}

/* A thunk pairs the values of both sides by their number, since a tuple takes a slot for each element. Where a tuple becomes one
 * value, `((Int, Int), ())` an `(Any, Any)`, the numbers can agree and the pairs be wrong. Alone it is safe if its slots still
 * tell what it was: labels and tuples inside it are gone, and an `Any` must not get `(Int, Int, Int)` for `((Int, Int), Int)`. */
static bool slots_tell(const Ty *tuple) {
    for (uint32_t i = 0; i < tuple->as.tuple.count; i++) {
        if (tuple->as.tuple.elems[i].label.len || ty_is(tuple->as.tuple.elems[i].type, TY_TUPLE)) return false;
    }
    return tuple->as.tuple.count != 1;
}

/* The tuple in an Optional, or in Optionals around it; else NULL. */
static const Ty *optional_tuple(OneCx *cx, const Ty *t) {
    const Ty *inner = t;
    while (ty_wrapped(cx, inner)) inner = ty_wrapped(cx, inner);
    return inner != t && ty_is(inner, TY_TUPLE) ? inner : NULL;
}

static bool in_step(LwFn *f, const Ty *a, const Ty *b, bool alone);

static bool lists_in_step(LwFn *f, const TyFunc *a, const TyFunc *b) {
    const bool a_tuple = a->param_count == 1 && ty_is(a->params[0].type, TY_TUPLE);
    const bool b_tuple = b->param_count == 1 && ty_is(b->params[0].type, TY_TUPLE);
    if (a->param_count == b->param_count) {
        for (uint32_t i = 0; i < a->param_count; i++) {
            if (!in_step(f, a->params[i].type, b->params[i].type, a->param_count == 1)) return false;
        }
        return true;
    }
    if (a_tuple == b_tuple) return false;
    const TyFunc *list = a_tuple ? b : a;                    /* n values as one tuple of n */
    const Ty *tuple = (a_tuple ? a : b)->params[0].type;
    if (tuple->as.tuple.count != list->param_count) return false;
    for (uint32_t i = 0; i < list->param_count; i++) {
        if (!in_step(f, list->params[i].type, tuple->as.tuple.elems[i].type, false)) return false;
    }
    return true;
}

static bool in_step(LwFn *f, const Ty *a, const Ty *b, bool alone) {
    if (a == b) return true;
    if (ty_is(a, TY_FUNC) && ty_is(b, TY_FUNC)) {
        if (needs_actor(&a->as.func, &b->as.func) || needs_actor(&b->as.func, &a->as.func)) return false;
        return lists_in_step(f, &a->as.func, &b->as.func) && in_step(f, a->as.func.result, b->as.func.result, true);
    }
    const bool a_tuple = ty_is(a, TY_TUPLE), b_tuple = ty_is(b, TY_TUPLE);
    if (a_tuple && b_tuple) {
        if (a->as.tuple.count != b->as.tuple.count) return false;
        for (uint32_t i = 0; i < a->as.tuple.count; i++) {
            if (!in_step(f, a->as.tuple.elems[i].type, b->as.tuple.elems[i].type, false)) return false;
        }
        return true;
    }
    /* An optional destination retains the tuple's labels and nesting.
     * The thunk can gather its flattened slots using that payload type. */
    if (alone && (a_tuple || b_tuple)) {
        const Ty *wrapped = optional_tuple(f->cx, a_tuple ? b : a);
        if (wrapped) return in_step(f, a_tuple ? a : wrapped, b_tuple ? b : wrapped, false);
    }
    if ((a_tuple || b_tuple) && !(alone && slots_tell(a_tuple ? a : b))) return false;
    const Ty *in_a = ty_wrapped(f->cx, a), *in_b = ty_wrapped(f->cx, b);
    if (!in_b) return true;
    return in_step(f, in_a ? in_a : a, in_b, true);
}

bool lw_conv_func(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *inner = e->as.convert.expr;
    if (!ty_is(inner->ty, TY_FUNC) || !ty_is(e->ty, TY_FUNC)) {
        return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_CLOSURES, e->loc, "a function conversion of something else");
    }
    const TyFunc *from = &inner->ty->as.func, *to = &e->ty->as.func;
    if (from->rep != to->rep) {                 /* a closure as a block or C function, or one of those as a closure */
        if (needs_actor(from, to)) {
            return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_ISOLATION, e->loc, "a block or C function of an actor as a closure that says its actor");
        }
        if (to->rep == TY_REP_C && inner->kind == TT_E_CLOSURE && !inner->as.closure->capture_count &&
            inner->as.closure->sig && !lw_closure_uses_generics(inner->as.closure)) {
            TtBody plain = *inner->as.closure;
            plain.sig = NULL;
            *out = lw_closure(f, &plain, tl_exact());
            if (!out->v) return false;
            *out = lw_to_lowered(f, *out, tl_lower(f->cx, inner->ty, tl_exact()));
        } else if (!lw_expr(f, inner, lw_want(LW_ANY), out)) {
            return false;
        }
        *out = lw_function_as(f, *out, tl_lower(f->cx, e->ty, lw_pattern_here(f, tl_exact())));
        if (out->v) *out = lw_to_lowered(f, *out, tl_lower(f->cx, e->ty, lw_pattern_here(f, want.pattern)));
        return out->v != NULL;
    }
    if (!lists_in_step(f, from, to) || !in_step(f, from->result, to->result, true)) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_CLOSURES, e->loc, "a function conversion that makes one value of a tuple "
                         "among others, or changes the actor of a function that is a parameter or the result");
    }
    LwWant first = lw_want(LW_ANY);
    if (same_values(from, to)) first.pattern = want.pattern;
    if (!lw_expr(f, inner, first, out)) return false;
    const Ty *lowered = tl_lower(f->cx, e->ty, lw_pattern_here(f, want.pattern));
    if (f->heap_closure && ty_is(lowered, TY_LFUNC) && lowered->as.lfunc->noescape && lowered->as.lfunc->rep == IR_REP_THICK) {
        IrSig esc = *lowered->as.lfunc;
        esc.noescape = false;
        lowered = ty_lfunc(f->cx, ir_sig(f->cx, &esc));
    }
    const bool has_actor = needs_actor(from, to) && out->v && ty_is(out->v->ty, TY_LFUNC) && ty_is(lowered, TY_LFUNC);
    *out = has_actor ? convert_function(f, *out, from, lowered) : lw_to_lowered(f, *out, lowered);
    return out->v != NULL;
}

/* ---- withoutActuallyEscaping ---- */

/* The copy that may escape: a thunk of the same signature that holds the closure. */
static LwVal escapable(LwFn *f, LwVal closure) {
    IrSig sig = *closure.v->ty->as.lfunc;
    sig.noescape = false;
    return through_thunk(f, closure, closure.v->ty->as.lfunc, NULL, ty_lfunc(f->cx, ir_sig(f->cx, &sig)));
}

/* Runs on every way out, also with an error, as in stock. */
static void check_not_escaped(LwFn *f, void *closure, bool on_error) {
    IrValue *held = closure;
    (void)on_error;
    IrValue *escaped = irb_inst(&f->b, IR_DESTROY_NOT_ESCAPED_OP, &held, 1, NULL, NULL, 0)->results[0];
    irb_cond_fail(&f->b, escaped, "non-escaping closure has escaped");
}

/* Everything that the body made, copies of the closure too, is gone before the check. */
bool lw_expr_make_escapable(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const Ty *result = tl_lower(f->cx, e->ty, lw_pattern_here(f, want.pattern));
    IrValue *memory = want.use == LW_INTO ? want.into : lw_class(f, result).address_only ? lw_temp(f, result) : NULL;
    const LwScope outer = lw_scope(f);
    LwVal closure;
    if (!lw_expr(f, e->as.open.value, lw_want(LW_BORROWED), &closure)) return false;
    if (!closure.v || !ty_is(closure.v->ty, TY_LFUNC)) {
        return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_CLOSURES, e->loc, "what should not escape is no function");
    }
    closure = escapable(f, closure);
    if (!closure.v) return false;
    lw_cleanup_off(f, closure.cleanup);
    lw_push_cleanup(f, check_not_escaped, closure.v);
    lw_bind_hole(f, e->as.open.hole, lw_plain(closure.v));

    const LwScope scope = lw_scope(f);
    LwWant inner = memory ? lw_into(memory) : lw_want(LW_OWNED);
    inner.pattern = want.pattern;
    if (!lw_expr(f, e->as.open.body, inner, out)) return false;
    IrValue *v = memory ? memory : lw_forward(f, *out);
    lw_end_scope(f, scope);
    lw_end_scope(f, outer);
    *out = want.use == LW_INTO || !irb_reachable(&f->b) ? lw_plain(NULL) : lw_own(f, v);
    return true;
}

/* ---- Slots over slots ----
 * Both sides flatten the same values, but one may hold a tuple in a single slot where the other has its elements. The
 * number of elements at the bottom tells where that is so. */

typedef struct SourcePart {
    LwVal value;
    const Ty *type;
    bool inout;
} SourcePart;

typedef struct Source {
    LwFn *f;
    ONE_VEC(SourcePart) parts;                              /* the next one is the last */
} Source;

bool lw_has_expansion(const Ty *t);                                      /* lw_pack.c */
IrValue *lw_pack_elem(LwFn *f, IrValue *pack, uint32_t index);          /* lw_pack.c */

static uint32_t leaves(const Ty *t) {
    if (ty_is(t, TY_PACK) && !lw_has_expansion(t)) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < t->as.pack.count; i++) n += leaves(t->as.pack.elems[i]);
        return n;
    }
    if (!ty_is(t, TY_TUPLE)) return 1;
    uint32_t n = 0;
    for (uint32_t i = 0; i < t->as.tuple.count; i++) n += leaves(t->as.tuple.elems[i].type);
    return n;
}

static uint32_t leaves_of(const IrSlotTy *slots, uint32_t count) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) n += leaves(slots[i].ty);
    return n;
}

/* Guaranteed memory stays as it is while the thunk runs: its value need not be copied to be looked at. */
LwVal lw_look(LwFn *f, LwVal v) {
    if (!v.v || !v.v->is_addr || v.cleanup.index || lw_class(f, v.v->ty).address_only) return v;
    if (lw_class(f, v.v->ty).trivial) return lw_plain(irb_load(&f->b, v.v, IR_F_COPY));
    IrValue *borrow = irb_load_borrow(&f->b, v.v);
    lw_push_end_borrow(f, borrow);
    return lw_plain(borrow);
}

static bool same_tuple_shape(const Ty *a, const Ty *b) {
    if (!ty_is(a, TY_TUPLE) || !ty_is(b, TY_TUPLE)) return !ty_is(a, TY_TUPLE) && !ty_is(b, TY_TUPLE);
    if (a->as.tuple.count != b->as.tuple.count) return false;
    for (uint32_t i = 0; i < a->as.tuple.count; i++)
        if (!same_tuple_shape(a->as.tuple.elems[i].type, b->as.tuple.elems[i].type)) return false;
    return true;
}

/* The next values as one of type `to`. */
static LwVal take(Source *s, const Ty *to, bool in_memory) {
    LwFn *f = s->f;
    const uint32_t need = leaves(to);
    for (;;) {
        const uint32_t n = s->parts.count;
        const Ty *ty = n ? s->parts.items[n - 1].type : NULL;
        const uint32_t have = ty ? leaves(ty) : 0;
        if (!need && (!ty || have)) {
            if (ty_is_void(to)) return lw_plain(irb_tuple(&f->b, to, NULL, 0));
            break;                                         /* ((), ()) still needs both elements */
        }
        if (!ty) return nothing(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, "a thunk lacks a value for a parameter or result");
        /* A generic parameter bound to () can still occupy a slot. Consume it before
         * deciding whether the next value must be assembled from several parts. */
        if (have && have < need) break;
        /* ((), T) and T both have one leaf. Rebuild the tuple around that leaf
         * in one direction and split the tuple before taking it in the other. */
        if (have == need && ty_is(to, TY_TUPLE) && !ty_is(ty, TY_TUPLE) && !ty_is(ty, TY_PACK)) break;
        const LwVal v = s->parts.items[--s->parts.count].value;
        if (have == need && !(ty_is(ty, TY_PACK) && !ty_is(to, TY_PACK) && !lw_has_expansion(ty)) &&
            same_tuple_shape(ty, to))
            return ty == to && in_memory && v.v ? v : lw_to_lowered(f, lw_look(f, v), to);
        if (!have) continue;
        if (ty_is(ty, TY_PACK) && !lw_has_expansion(ty)) {
            if (!v.v || !v.v->is_addr) return nothing(f, ONE_WHY_BUG, ONE_CAP_CLOSURES, "a pack value is not in memory");
            for (uint32_t i = ty->as.pack.count; i > 0; i--) {
                const Ty *elem = ty->as.pack.elems[i - 1];
                IrValue *addr = lw_pack_elem(f, v.v, i - 1);
                *ONE_PUSH(f->cx->arena, &s->parts) = (SourcePart){lw_plain(addr), elem, false};
            }
            continue;
        }
        if (!ty_is(ty, TY_TUPLE)) return nothing(f, ONE_WHY_BUG, ONE_CAP_CLOSURES, "the values of a thunk do not line up");
        LwVal *parts = split(f, lw_look(f, v), ty);
        if (!parts) return lw_plain(NULL);
        for (uint32_t i = ty->as.tuple.count; i > 0; i--)
            *ONE_PUSH(f->cx->arena, &s->parts) = (SourcePart){parts[i - 1], ty->as.tuple.elems[i - 1].type, false};
    }
    if (!ty_is(to, TY_TUPLE))
        return nothing(f, ONE_WHY_UNKNOWN, ONE_CAP_PACKS, "a thunk cannot assemble a pack from separate values");
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, to->as.tuple.count + 1);
    for (uint32_t i = 0; i < to->as.tuple.count; i++) {
        parts[i] = take(s, to->as.tuple.elems[i].type, false);
        if (!parts[i].v) return lw_plain(NULL);
    }
    return join(f, parts, to);
}

static bool is_shared_memory(IrConv c) { return c == IR_INDIRECT_INOUT || (c >= IR_PACK_GUARANTEED && c <= IR_PACK_INOUT); }

/* An inout access is exclusive. Move the value into the callee's
 * representation and back, even when the call throws. */
typedef struct InoutArgument { IrValue *original, *temporary; } InoutArgument;

static bool move_inout(LwFn *f, IrValue *from, IrValue *to) {
    const uint32_t mark = one_mark(f->cx);
    const LwScope scope = lw_scope(f);
    const TlClass storage = lw_class(f, from->ty);
    if (!storage.known) return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, f->b.loc, "the storage of an inout parameter");
    IrValue *taken = storage.address_only ? from : irb_load(&f->b, from, IR_F_TAKE);
    LwVal value = lw_to_lowered(f, lw_own(f, taken), to->ty);
    if (!one_clean_since(f->cx, mark)) return false;
    if (!value.v || value.v->ty != to->ty)
        return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, f->b.loc, "an inout value cannot be held in the requested representation");
    lw_put(f, value, to);
    lw_end_scope(f, scope);
    return one_clean_since(f->cx, mark);
}

static void return_inout(LwFn *f, void *data, bool on_error) {
    (void)on_error;
    const InoutArgument *arg = data;
    move_inout(f, arg->temporary, arg->original);
}

IrValue *lw_inout_temporary(LwFn *f, IrValue *original, const Ty *to) {
    IrValue *temp = lw_temp(f, to);
    if (!move_inout(f, original, temp)) return NULL;
    InoutArgument *arg = ONE_NEW(f->cx->arena, InoutArgument);
    *arg = (InoutArgument){original, temp};
    lw_push_cleanup(f, return_inout, arg);
    return temp;
}

static LwVal shared_argument(LwFn *f, SourcePart part, const IrSlotTy *to) {
    if (part.type == to->ty) return part.value;
    if (!part.inout || to->conv != IR_INDIRECT_INOUT || !part.value.v || !part.value.v->is_addr ||
        part.type->kind != to->ty->kind || !(part.type->flags & TY_HAS_LOWERED) || !(to->ty->flags & TY_HAS_LOWERED)) {
        return nothing(f, ONE_WHY_TODO, ONE_CAP_CLOSURES, "an inout parameter with another abstraction");
    }
    return lw_plain(lw_inout_temporary(f, part.value.v, to->ty));
}

/* All slots as the one value that their tuple became. */
static LwVal as_one(LwFn *f, const LwVal *given, const IrSlotTy *from, uint32_t count, const Ty *to) {
    TyElem *elems = ONE_NEW_N(f->cx->arena, TyElem, count);
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, count);
    for (uint32_t i = 0; i < count; i++) {
        elems[i].type = from[i].ty;
        parts[i] = lw_look(f, given[i]);
    }
    const LwVal whole = join(f, parts, ty_tuple(f->cx, elems, count));
    return whole.v ? lw_to_lowered(f, whole, to) : whole;
}

static bool lay_over(LwFn *f, const LwVal *given, const IrSlotTy *from, uint32_t from_count, const IrSlotTy *to,
                     uint32_t to_count, LwVal *out) {
    /* A tuple that becomes something else, `(Int, Int)` an `Any`, changes the count: then the slots correspond, or all are one. */
    const bool other = leaves_of(from, from_count) != leaves_of(to, to_count), one_by_one = other && from_count == to_count;
    Source s = {.f = f};
    for (uint32_t i = from_count; i > 0; i--)
        *ONE_PUSH(f->cx->arena, &s.parts) = (SourcePart){given[i - 1], from[i - 1].ty, from[i - 1].conv == IR_INDIRECT_INOUT};
    const Ty *tuple = to_count == 1 && !is_shared_memory(to->conv) ? optional_tuple(f->cx, to->ty) : NULL;
    if (tuple && leaves(tuple) == leaves_of(from, from_count) && !(from_count == 1 && optional_tuple(f->cx, from->ty))) {
        const LwVal whole = take(&s, tuple, false);
        out[0] = whole.v ? lw_to_lowered(f, whole, to->ty) : whole;
        return out[0].v != NULL;
    }
    if (other && to_count == 1 && from_count > 1 && !is_shared_memory(to->conv)) {
        out[0] = as_one(f, given, from, from_count, to->ty);
        return out[0].v != NULL;
    }
    for (uint32_t i = 0; i < to_count; i++) {
        if (one_by_one || is_shared_memory(to[i].conv)) {
            if (!s.parts.count) return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, f->b.loc, "a thunk lacks an argument");
            const SourcePart part = s.parts.items[--s.parts.count];
            out[i] = is_shared_memory(to[i].conv) ? shared_argument(f, part, &to[i])
                                                 : lw_to_lowered(f, lw_look(f, part.value), to[i].ty);
        } else {
            out[i] = take(&s, to[i].ty, ir_conv_is_addr(to[i].conv));
        }
        if (!out[i].v) return false;
    }
    for (uint32_t i = 0; i < s.parts.count; i++) {
        if (leaves(s.parts.items[i].type)) {
            return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, f->b.loc, "a thunk has a value that nobody takes");
        }
    }
    return true;
}

/* ---- The body of a thunk ---- */

static IrValue *const *entry_values(LwFn *f) { return f->func->blocks.items[0]->params.items; }

static bool give_back(LwFn *f, LwVal result, const Ty *type) {
    const IrSig *own = f->func->sig;
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, own->result_count + 1);
    IrValue **direct = ONE_NEW_N(f->cx->arena, IrValue *, own->result_count + 1);
    const IrSlotTy whole = {.ty = type};
    if (!lay_over(f, &result, &whole, 1, own->results, own->result_count, parts)) return false;
    uint32_t n = 0, out = 0;
    for (uint32_t i = 0; i < own->result_count; i++) {
        if (ir_conv_is_addr(own->results[i].conv)) lw_put(f, parts[i], entry_values(f)[out++]);
        else direct[n++] = lw_forward(f, parts[i]);
    }
    lw_leave_to(f, 0, false);
    irb_return_all(&f->b, direct, n);
    return true;
}

static const Ty *whole_result(LwFn *f, const IrSig *sig) {
    TyElem *elems = ONE_NEW_N(f->cx->arena, TyElem, sig->result_count + 1);
    for (uint32_t i = 0; i < sig->result_count; i++) elems[i].type = sig->results[i].ty;
    return ty_tuple(f->cx, elems, sig->result_count);
}

static bool hop_to(LwFn *f, IrValue *actor) {
    irb_inst(&f->b, IR_HOP_TO_EXECUTOR_OP, &actor, 1, NULL, NULL, 0);
    return true;
}

static bool call_through(LwFn *f, const LwCallee *callee, const IrSig *sig, LwVal *args, uint32_t count) {
    const IrSig *own = f->func->sig;
    const bool throws = sig->error && !ty_is_never(f->cx, sig->error->ty);
    if (throws && !own->error) {
        return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_ERRORS, f->b.loc, "a thunk that does not throw calls a function that does");
    }
    const Ty *type = whole_result(f, sig);
    const bool in_place = own->result_count == 1 && sig->result_count == 1 && own->results[0].ty == type &&
                          own->results[0].conv == IR_INDIRECT_OUT && sig->results[0].conv == IR_INDIRECT_OUT;
    LwVal result;
    if (sig->caller_iso && !own->caller_iso && own->async) lw_hop(f, (DclIso){.kind = DCL_ISO_NONE}, NULL);
    const LwWant want = in_place ? lw_into(entry_values(f)[0]) : lw_want(LW_ANY);
    if (!lw_apply(f, callee, args, count, NULL, throws, type, want, &result)) return false;
    if (!irb_reachable(&f->b)) return true;
    if (own->caller_iso && sig->async && !sig->caller_iso) hop_to(f, lw_param(f, 0).v);
    if (!in_place) return give_back(f, result, type);
    lw_leave_to(f, 0, false);
    irb_return_all(&f->b, NULL, 0);
    return true;
}

static IrValue *operand(LwFn *f, LwVal v, const IrSlotTy *slot) {
    if (slot->conv == IR_IN_OWNED) return lw_forward(f, v);
    if (!ir_conv_is_addr(slot->conv)) return lw_borrowed(f, v);
    if (v.v->is_addr) return v.v;
    IrValue *memory = lw_temp(f, slot->ty);
    lw_put(f, v, memory);
    return lw_own(f, memory).v;
}

/* Lends the values. Afterwards the coroutine behind `token`, if there is one, learns how the caller went on: what was made
 * since `lent` ends before it, all else behind it. */
static void lend(LwFn *f, IrValue *const *yields, IrValue *token, LwScope lent) {
    IrB *b = &f->b;
    const uint32_t count = f->func->sig->yield_count;
    IrBlock *resume = irb_block(b), *unwind = irb_block(b);
    IrSucc succs[2] = {{resume, count, 0}, {unwind, count, 0}};
    irb_inst(b, IR_YIELD_OP, yields, count, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    for (uint32_t i = 0; i < 2; i++) {
        irb_at(b, succs[i].block);
        if (token) {
            lw_leave_to(f, lent, i == 1);
            irb_inst(b, i ? IR_ABORT_APPLY_OP : IR_END_APPLY_OP, &token, 1, NULL, NULL, 0);
            lw_leave_range(f, 0, lent, i == 1);
        } else {
            lw_leave_to(f, 0, i == 1);
        }
        if (i) irb_inst(b, IR_UNWIND_OP, NULL, 0, NULL, NULL, 0);
        else irb_return_all(b, NULL, 0);
    }
}

/* A coroutine lends what the other one lends. */
static bool yield_through(LwFn *f, const LwCallee *callee, const IrSig *sig, const LwVal *args, uint32_t count) {
    const IrSig *own = f->func->sig;
    IrB *b = &f->b;
    if (sig->coro != own->coro || sig->result_count || sig->error || sig->async || own->yield_count != sig->yield_count) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_ACCESSORS, b->loc, "a coroutine with other effects than the one it calls");
    }
    IrValue **operands = ONE_NEW_N(f->cx->arena, IrValue *, count + 1);
    operands[0] = callee->func;
    for (uint32_t i = 0; i < count; i++) operands[i + 1] = operand(f, args[i], &sig->params[i]);
    const IrInst *begun = irb_inst(b, IR_BEGIN_APPLY_OP, operands, count + 1, &(IrAttrs){.subs = callee->subs}, NULL, 0);
    if (begun->result_count != own->yield_count + 1) return false;
    IrValue *token = begun->results[own->yield_count];
    const LwScope lent = lw_scope(f);
    IrValue **yields = ONE_NEW_N(f->cx->arena, IrValue *, own->yield_count + 1);
    for (uint32_t i = 0; i < own->yield_count; i++) {
        const IrSlotTy *slot = &own->yields[i];
        LwVal v = lw_plain(begun->results[i]);
        /* Write a changed representation back before ending or aborting the
         * inner coroutine, while its exclusive access is still open. */
        if (slot->conv == IR_INDIRECT_INOUT) {
            SourcePart part = {v, v.v->ty, sig->yields[i].conv == IR_INDIRECT_INOUT};
            v = shared_argument(f, part, slot);
        } else {
            v = lw_to_lowered(f, v, slot->ty);
        }
        if (!v.v) return false;
        yields[i] = operand(f, v, slot);
    }
    lend(f, yields, token, lent);
    return true;
}

/* A coroutine around a plain function, like the `_read` of a requirement around a getter: it keeps the result and lends it. */
static bool yield_result(LwFn *f, const LwCallee *callee, const IrSig *sig, LwVal *args, uint32_t count) {
    const IrSig *own = f->func->sig;
    if ((sig->error && !ty_is_never(f->cx, sig->error->ty)) || sig->async) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_ACCESSORS, f->b.loc, "a coroutine around a function that throws or waits");
    }
    const Ty *type = whole_result(f, sig);
    const IrSlotTy whole = {.ty = type};
    LwVal result, *parts = ONE_NEW_N(f->cx->arena, LwVal, own->yield_count + 1);
    if (!lw_apply(f, callee, args, count, NULL, false, type, lw_want(LW_ANY), &result)) return false;
    if (!irb_reachable(&f->b)) return true;
    if (!lay_over(f, &result, &whole, 1, own->yields, own->yield_count, parts)) return false;
    IrValue **yields = ONE_NEW_N(f->cx->arena, IrValue *, own->yield_count + 1);
    for (uint32_t i = 0; i < own->yield_count; i++) {
        if (own->yields[i].conv == IR_INDIRECT_INOUT) {
            return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_ACCESSORS, f->b.loc, "the result of a function is lent to be changed");
        }
        yields[i] = operand(f, parts[i], &own->yields[i]);
    }
    lend(f, yields, NULL, lw_scope(f));
    return true;
}

/* Match the flattened parameters of tl_add_param. Empty tuples contribute no
 * slots. A function or a pack expansion always occupies one slot. */
static const Ty *parameter_part(const Ty *type, uint32_t *slot) {
    if (!ty_is(type, TY_TUPLE)) {
        if (!*slot) return type;
        (*slot)--;
        return NULL;
    }
    for (uint32_t i = 0; i < type->as.tuple.count; i++) {
        const Ty *part = parameter_part(type->as.tuple.elems[i].type, slot);
        if (part) return part;
    }
    return NULL;
}

/* Lowered signatures erase global actors. The requirement still says which
 * actor to carry in a callback passed to an @isolated(any) witness parameter. */
static const TyFunc *callback_at(LwFn *f, uint32_t slot, const Ty *from, const Ty *to) {
    if (from == to || !ty_is(f->given.orig, TY_FUNC)) return NULL;
    uint32_t depth = 0;
    while (!ty_is(from, TY_LFUNC)) {
        from = ty_wrapped(f->cx, from);
        to = ty_wrapped(f->cx, to);
        if (!from || !to) return NULL;
        depth++;
    }
    if (from->as.lfunc->erased_iso || !ty_is(to, TY_LFUNC) || !to->as.lfunc->erased_iso) return NULL;
    const TyFunc *formal = &f->given.orig->as.func;
    for (uint32_t i = 0; i < formal->param_count; i++) {
        const TyParam *p = &formal->params[i];
        if (p->variadic || p->own == TY_OWN_INOUT) {
            if (!slot) return NULL;
            slot--;
            continue;
        }
        const Ty *part = parameter_part(p->type, &slot);
        if (!part) continue;
        for (uint32_t j = 0; j < depth; j++) part = ty_wrapped(f->cx, part);
        return ty_is(part, TY_FUNC) ? &part->as.func : NULL;
    }
    return NULL;
}

/* The function being made passes its parameters on, all but the last `own_tail`, and gives back what it gets. `self` is
 * the last argument of the call; empty: the callee has none. */
/* `pairs`: which slots belong together; NULL: they line up by themselves. */
bool lw_forward_pairs(LwFn *f, const LwCallee *callee, uint32_t own_tail, LwVal self, const TlSlotPair *pairs, uint32_t pair_count) {
    const uint32_t mark = one_mark(f->cx);
    const IrSig *own = f->func->sig;
    const IrSig *sig = callee->subs ? ir_sig_subst(f->cx, callee->sig, callee->subs, f->sig) : callee->sig;
    const uint32_t own_first = own->caller_iso ? 1u : 0u, first = sig && sig->caller_iso ? 1u : 0u;
    const uint32_t tail = self.v ? 1u : 0u;
    if (!sig || own->param_count < own_first + own_tail || sig->param_count < first + tail) {
        return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, f->b.loc, "the signature behind a thunk is not known");
    }
    if (own->foreign || sig->foreign || sig->rep == IR_REP_C || sig->rep == IR_REP_OBJC_METHOD || sig->rep == IR_REP_BLOCK) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_OBJC_CALLS, f->b.loc, "a thunk around a C or Objective-C function");
    }
    const uint32_t given_count = own->param_count - own_first - own_tail, count = sig->param_count - first;
    LwVal *given = ONE_NEW_N(f->cx->arena, LwVal, given_count + 1);
    LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, count + 1);
    for (uint32_t i = 0; i < given_count; i++) {
        given[i] = lw_param(f, own_first + i);
        if (given_count != count - tail || pairs || !f->given.orig) continue;
        const IrSlotTy *src = &own->params[own_first + i], *dst = &sig->params[first + i];
        if (is_shared_memory(src->conv) || is_shared_memory(dst->conv)) continue;
        const TyFunc *formal = callback_at(f, i, src->ty, dst->ty);
        if (!formal) continue;
        given[i] = to_lowered(f, lw_look(f, given[i]), dst->ty, formal);
        if (!given[i].v) return false;
    }
    const TlSlotPair all = {given_count, count - tail};
    if (!pairs) {
        pairs = &all;
        pair_count = 1;
    }
    uint32_t from = 0, to = 0;
    for (uint32_t i = 0; i < pair_count; i++) {
        const TlSlotPair p = pairs[i];
        if (p.given > given_count - from || p.taken > count - tail - to) break;
        if (!lay_over(f, &given[from], &own->params[own_first + from], p.given, &sig->params[first + to], p.taken, &args[to])) return false;
        from += p.given;
        to += p.taken;
    }
    if (from != given_count || to != count - tail) {
        return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_CLASSES, f->b.loc, "the parameters of a thunk and of what it calls do not correspond");
    }
    if (tail) {
        args[count - 1] = lw_to_lowered(f, self, sig->params[sig->param_count - 1].ty);
        if (!args[count - 1].v) return false;
    }
    const bool ok = own->coro == IR_CORO_NONE ? call_through(f, callee, sig, args, count)
                  : sig->coro == IR_CORO_NONE ? yield_result(f, callee, sig, args, count)
                                              : yield_through(f, callee, sig, args, count);
    return ok && one_clean_since(f->cx, mark);
}

bool lw_forward_call(LwFn *f, const LwCallee *callee, uint32_t own_tail, LwVal self) {
    return lw_forward_pairs(f, callee, own_tail, self, NULL, 0);
}

/* ---- The maker ---- */

/* Who calls an async function leaves it to the function to go to the actor that its isolated parameter gets. */
static void hop_to_argument(LwFn *f, const IrSig *to) {
    for (uint32_t i = 0; i < to->param_count; i++) {
        if (to->params[i].isolated) lw_hop(f, (DclIso){.kind = DCL_ISO_PARAM, .param = i}, lw_borrowed(f, lw_param(f, i)));
    }
}

bool lw_make_reabstraction(IrModule *m, RqItem *item) {
    const RqKey *key = &item->key;
    IrFunc *func = ir_func(m, item->symbol, item->link.linkage, thunk_sig(m->cx, key->from, key->to, key->sig), NULL);
    if (!func) return false;
    func->linkage = item->link.linkage;
    func->generics = key->sig;
    func->loc = item->loc;
    func->is_thunk = func->is_transparent = true;
    LwFn *f = lw_begin(m, func, item->loc);
    if (f->b.block) {
        const uint32_t tail = key->to->erased_iso ? 2 : 1;
        const LwCallee callee = {.func = lw_param(f, func->sig->param_count - 1).v, .sig = key->from};
        if (key->type) lw_hop(f, (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = key->type}, NULL);
        else if (key->from->async || !key->to->async) { /* it goes there itself, or is there */ }
        else if (!key->from->erased_iso) hop_to_argument(f, key->to);
        else if (tail == 2) hop_to(f, lw_param(f, func->sig->param_count - 2).v);
        else lw_hop(f, (DclIso){.kind = DCL_ISO_ERASED}, callee.func);
        lw_forward_call(f, &callee, tail, lw_plain(NULL));
    }
    return lw_end(f);
}
