/*
 * lw_keypath.c: key path literals, the functions behind their computed parts, and what is read and written with a key
 * path. rec_keypath.c writes the records, em_keypath.c the literal's code.
 *
 * Measured with the stock compiler (6.4.4):
 * - A stored property is a stored part if memory holds the value in the form that generic code expects. Functions, metatypes
 *   and weak or unowned references are not held so: they get accessors.
 * - Accessors take everything as generic code does: `(base, arguments) -> @out value`, `(value, base, arguments)`, arguments
 *   as one tuple. Equality looks at all arguments, the hash value at the first one only.
 * - `x[keyPath: k] = v` evaluates x, k, v in this order.
 *
 * The runtime calls an accessor with pointers to the base, the value and the arguments, and with the size of the
 * arguments. A thin function has the pointers in the same registers and ignores the size. Generic arguments come at the
 * end of the arguments instead of in registers: the body of a generic accessor is a function of its own then, and the symbol that
 * the runtime calls is a few instructions in front of it, which rec_keypath.c writes.
 */
#include "keypath.h"
#include "lw_place.h"
#include "rq.h"
#include "sym.h"
#include "tl.h"

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_KEYPATHS, f->b.loc, "%s", what);
}
static bool todo(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_KEYPATHS, f->b.loc, "%s", what);
}
static bool bug(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_KEYPATHS, f->b.loc, "%s", what);
}

/* ---- What a part means ---- */

/* The way to the accessors of a property or subscript. The record needs it too, and a part does not say it. */
TtDispatch keypath_dispatch(OneCx *cx, const Dcl *d) {
    const Dcl *in = d->parent;
    if (!in || in->kind == DCL_MODULE) return TT_DIRECT;
    if (in->kind == DCL_PROTOCOL) return in->flags & DCL_F_OBJC ? TT_OBJC : TT_WITNESS;
    const Dcl *owner = dcl_nominal(cx, d);
    if (!owner || (owner->kind != DCL_CLASS && owner->kind != DCL_ACTOR)) return TT_DIRECT;
    const bool is_final = d->flags & DCL_F_FINAL, in_extension = in->kind == DCL_EXTENSION;
    if (d->flags & DCL_F_DYNAMIC || dcl_reach(cx, d) == DCL_OBJC) return TT_OBJC;
    if (in_extension) return d->flags & DCL_F_OBJC && !is_final ? TT_OBJC : TT_DIRECT;
    return is_final ? TT_DIRECT : TT_CLASS;
}

const Ty *keypath_base(const IrKeyPath *kp, uint32_t part) { return part ? kp->parts[part - 1].ty : kp->root; }

static bool keypath_owner_is_protocol(OneCx *cx, const Dcl *d) {
    const Dcl *owner = dcl_nominal(cx, d);
    return owner && owner->kind == DCL_PROTOCOL;
}

/* The conformance of the base that a requirement is asked of. */
static const Conf *self_conf(const Substs *subs, const Dcl *proto) {
    uint32_t at = 0;
    for (uint32_t i = 0; subs && i < subs->sig->req_count; i++) {
        const GenReq *r = &subs->sig->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        const bool is_self = ty_is(r->subject, TY_PARAM) && !r->subject->as.param.depth && !r->subject->as.param.index;
        if (is_self && r->proto == proto) return subs->confs[at];
        at++;
    }
    return NULL;
}

/* Inside the module a path can set even what `private(set)` hides from this code: only the type of the path says no. */
static bool has_setter(LwFn *f, const Dcl *storage, const DclStorage *st) {
    if (!st->settable) return false;
    const Dcl *set = dcl_accessor(f->cx, storage, DCL_SET);  /* NULL: memory without a setter of its own, or `_modify` alone */
    if (!set || dcl_module_of(storage) == dcl_this_module(f->cx) || set->access >= DCL_PUBLIC) return true;
    return set->access == DCL_PACKAGE && dcl_in_package(storage);
}

static bool is_resilient_below(OneCx *cx, const Ty *cls, const GenSig *sig) {
    while ((cls = ty_superclass(cx, cls, sig)) && ty_known(cls)) {
        if (ty_decl(cls) && ty_decl(cls)->flags & DCL_F_RESILIENT) return true;
    }
    return false;
}

bool keypath_is_plain(OneCx *cx, const Dcl *storage, const Ty *value, const Ty *base, const GenSig *sig) {
    if (tl_lower(cx, value, tl_of_decl(cx, storage)) != tl_lower(cx, value, tl_opaque())) return false;
    /* Neither a record nor the metadata tells such an offset; stock asks accessors as well. */
    const Dcl *owner = dcl_nominal(cx, storage);
    const GenSig *owner_sig = NULL;
    const bool generic = (owner && dcl_sig(cx, owner, &owner_sig) && owner_sig) ||
                         (ty_is(base, TY_NOMINAL) && base->as.nominal.arg_count);
    return !(ty_is_class(cx, base, sig) && generic && is_resilient_below(cx, base, sig));
}

static bool member_part(LwFn *f, const TtKeyPathPart *p, const Ty *base, IrKeyPathPart *out) {
    DclStorage st;
    if (!dcl_storage(f->cx, p->ref.decl, &st)) return unknown(f, "it is not known how a property is stored");
    out->decl = p->ref.decl;
    out->subs = p->ref.subs;
    if (p->kind == TT_KP_STORED && !st.is_ref && keypath_is_plain(f->cx, p->ref.decl, p->type, base, f->sig)) { out->kind = IR_KP_STORED; return true; }
    if (st.get_mutating) return bug(f, "a key path to a property whose getter changes the value around it");
    out->kind = has_setter(f, p->ref.decl, &st) ? IR_KP_SETTABLE : IR_KP_GETTABLE;
    if (!p->arg_count) return true;
    const Ty **types = ONE_NEW_N(f->cx->arena, const Ty *, p->arg_count);
    for (uint32_t i = 0; i < p->arg_count; i++) {
        if (p->args[i].kind == TT_ARG_PACK || !p->args[i].expr) return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_PACKS, f->b.loc, "a parameter pack in a key path");
        types[i] = p->args[i].expr->ty;
    }
    out->arg_types = types;
    out->arg_count = p->arg_count;
    out->hashable = p->hashable;
    return p->hashable != NULL || bug(f, "the arguments of a key path cannot be compared");
}

static bool make_part(LwFn *f, const TtKeyPathPart *p, const Ty *base, IrKeyPathPart *out) {
    *out = (IrKeyPathPart){.ty = p->type, .index = p->index};
    switch (p->kind) {
    case TT_KP_STORED: case TT_KP_COMPUTED: return member_part(f, p, base, out);
    case TT_KP_CHAIN: out->kind = IR_KP_CHAIN; return true;
    case TT_KP_FORCE: out->kind = IR_KP_FORCE; return true;
    case TT_KP_WRAP: out->kind = IR_KP_WRAP; return true;
    case TT_KP_TUPLE: out->kind = IR_KP_TUPLE; return true;
    }
    return bug(f, "a part of a key path has no kind");
}

static bool depends(const Ty *t) { return ty_is_dependent(t) || t->flags & TY_HAS_PACK; }

/* The type argument `i` of a part as the code around it sees it: behind a box the part has the type in it. */
static const Ty *argument_outside(OneCx *cx, const IrKeyPathPart *p, const Ty *base, uint32_t i) {
    return ty_is(base, TY_EXIST) ? ty_replace_opened(cx, p->subs->types[i], 0, base) : p->subs->types[i];
}

static bool part_depends(OneCx *cx, const IrKeyPathPart *p, const Ty *base) {
    if (depends(p->ty)) return true;
    for (uint32_t i = 0; p->subs && i < p->subs->sig->param_count; i++) if (depends(argument_outside(cx, p, base, i))) return true;
    for (uint32_t i = 0; i < p->arg_count; i++) if (depends(p->arg_types[i])) return true;
    return false;
}

/* The parameters of the function around it matter only if some type names one. */
static bool find_generics(LwFn *f, IrKeyPath *kp) {
    bool any = depends(kp->root);
    uint32_t flags = kp->root->flags;
    for (uint32_t i = 0; i < kp->part_count; i++) {
        const IrKeyPathPart *p = &kp->parts[i];
        const Ty *base = keypath_base(kp, i);
        any |= part_depends(f->cx, p, base);
        flags |= p->ty->flags;
        for (uint32_t k = 0; k < p->arg_count; k++) flags |= p->arg_types[k]->flags;
        for (uint32_t k = 0; p->subs && k < p->subs->sig->param_count; k++) flags |= argument_outside(f->cx, p, base, k)->flags;
    }
    if (flags & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT)) return todo(f, "a key path to a type that is known only while the function runs");
    if (flags & TY_HAS_SELF) return todo(f, "a key path from the dynamic Self");
    if (any && flags & TY_HAS_PACK) return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_PACKS, f->b.loc, "a parameter pack in a key path");
    kp->generics = any ? f->sig : NULL;
    return !any || f->sig || bug(f, "a key path names a generic parameter that nobody has");
}

/* ---- The literal ---- */

static bool add_functions(LwFn *f, const IrKeyPath *kp, uint32_t part, IrKeyPathPart *p) {
    const SrcLoc loc = f->b.loc;
    if (p->kind != IR_KP_GETTABLE && p->kind != IR_KP_SETTABLE) return true;
    if (!(p->getter = keypath_accessor(f->m, kp, part, RQ_KP_GET, loc))) return false;
    if (p->kind == IR_KP_SETTABLE && !(p->setter = keypath_accessor(f->m, kp, part, RQ_KP_SET, loc))) return false;
    if (!p->arg_count) return true;
    p->equals = keypath_accessor(f->m, kp, part, RQ_KP_EQUALS, loc);
    p->hash = p->equals ? keypath_accessor(f->m, kp, part, RQ_KP_HASH, loc) : NULL;
    return p->hash != NULL;
}

typedef ONE_VEC(LwVal) Captured;

static bool capture(LwFn *f, const TtKeyPathPart *p, Captured *all) {
    for (uint32_t i = 0; i < p->arg_count; i++) {
        LwWant want = lw_want(LW_OWNED);
        LwVal v;
        want.pattern = tl_opaque();
        if (!lw_expr(f, p->args[i].expr, want, &v)) return false;
        /* `()` has no value of its own, but the record counts it as an argument. */
        if (!v.v) v = lw_plain(irb_tuple(&f->b, ty_void(f->cx), NULL, 0));
        *ONE_PUSH(f->cx->arena, all) = v;
    }
    return true;
}

bool lw_expr_keypath(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtKeyPath *k = e->as.keypath;
    IrKeyPath *kp = ONE_NEW(f->cx->arena, IrKeyPath);
    IrKeyPathPart *parts = ONE_NEW_N(f->cx->arena, IrKeyPathPart, k->part_count + 1u);
    Captured args = {0};
    *kp = (IrKeyPath){.root = k->root, .value = k->value, .parts = parts, .part_count = k->part_count};
    for (uint32_t i = 0; i < k->part_count; i++) {
        if (!make_part(f, &k->parts[i], i ? k->parts[i - 1].type : k->root, &parts[i])) return false;
        if (!capture(f, &k->parts[i], &args)) return false;
    }
    if (!find_generics(f, kp)) return false;
    for (uint32_t i = 0; i < k->part_count; i++) if (!add_functions(f, kp, i, &parts[i])) return false;

    IrValue **ops = ONE_NEW_N(f->cx->arena, IrValue *, args.count + 1u);
    for (uint32_t i = 0; i < args.count; i++) {
        if (!(ops[i] = lw_forward(f, args.items[i]))) return false;
        if (ops[i]->is_addr) return todo(f, "an argument in a key path whose size is known only while the function runs");
    }
    const IrAttrs at = {.ty = lw_type(f, e->ty), .number = ir_add_keypath(f->m, kp),
                        .subs = kp->generics ? ty_substs_identity(f->cx, kp->generics) : NULL};
    const IrInst *i = irb_inst(&f->b, IR_KEYPATH_OP, ops, args.count, &at, NULL, 0);
    *out = lw_finish(f, lw_own(f, i->results[0]), want);
    return true;
}

/* ---- Accessors: signatures ---- */

static IrSlotTy looked_at(const Ty *lowered) { return (IrSlotTy){.ty = lowered, .conv = IR_INDIRECT_IN_GUARANTEED}; }

static const Ty *arguments_type(OneCx *cx, const IrKeyPathPart *p) {
    TyElem *elems = ONE_NEW_N(cx->arena, TyElem, p->arg_count + 1u);
    for (uint32_t i = 0; i < p->arg_count; i++) elems[i].type = p->arg_types[i];
    return ty_tuple(cx, elems, p->arg_count);
}

bool keypath_changes_base(OneCx *cx, const IrKeyPath *kp, uint32_t part) {
    const Ty *base = keypath_base(kp, part);
    const Dcl *decl = kp->parts[part].decl;
    DclStorage st;
    if (ty_is(base, TY_METATYPE) || ty_is(base, TY_EXIST_META)) return false;
    if (ty_is_class(cx, base, kp->generics) && !(ty_is(base, TY_EXIST) && keypath_owner_is_protocol(cx, decl)))
        return false;
    return !dcl_storage(cx, decl, &st) || !st.set_nonmutating;
}

static const IrSig *accessor_sig(OneCx *cx, const IrKeyPath *kp, uint32_t part, uint32_t which) {
    const IrKeyPathPart *p = &kp->parts[part];
    const Ty *base = tl_lower(cx, keypath_base(kp, part), tl_opaque()), *value = tl_lower(cx, p->ty, tl_opaque());
    IrSlotTy *params = ONE_NEW_N(cx->arena, IrSlotTy, 3), *result = ONE_NEW(cx->arena, IrSlotTy);
    IrSig sig = {.rep = IR_REP_THIN, .generics = kp->generics, .params = params, .results = result};
    const IrSlotTy args = p->arg_count ? looked_at(tl_lower(cx, arguments_type(cx, p), tl_opaque())) : (IrSlotTy){0};
    if (which == RQ_KP_GET || which == RQ_KP_SET) {
        if (which == RQ_KP_SET) params[sig.param_count++] = looked_at(value);
        params[sig.param_count] = looked_at(base);
        if (which == RQ_KP_SET && keypath_changes_base(cx, kp, part)) params[sig.param_count].conv = IR_INDIRECT_INOUT;
        sig.param_count++;
        *result = (IrSlotTy){.ty = value, .conv = IR_INDIRECT_OUT};
        sig.result_count = which == RQ_KP_GET;
    } else {
        const Dcl *type = dcl_known(cx, which == RQ_KP_EQUALS ? DCL_K_BOOL : DCL_K_INT);
        if (!type || !p->arg_count) return NULL;
        if (which == RQ_KP_EQUALS) params[sig.param_count++] = args;
        *result = (IrSlotTy){.ty = ty_nominal(cx, type, NULL, 0), .conv = IR_OUT_TRIVIAL};
        sig.result_count = 1;
    }
    if (p->arg_count) params[sig.param_count++] = args;
    return ir_sig(cx, &sig);
}

const char *keypath_body_symbol(OneCx *cx, const IrKeyPath *kp, const char *symbol) {
    return kp->generics ? one_printf(cx->arena, "%s.body", symbol) : symbol;
}

static IrFunc *declare(IrModule *m, const IrKeyPath *kp, uint32_t part, uint32_t which, const char *symbol, SrcLoc loc) {
    const IrSig *sig = accessor_sig(m->cx, kp, part, which);
    if (!sig) {
        one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_KEYPATHS, loc, "the signature of a function for a key path is not known");
        return NULL;
    }
    return ir_func(m, keypath_body_symbol(m->cx, kp, symbol), kp->generics ? IR_PRIVATE : IR_SHARED, sig, NULL);
}

IrFunc *keypath_accessor(IrModule *m, const IrKeyPath *kp, uint32_t part, uint32_t which, SrcLoc loc) {
    const char *symbol = rq_keypath_accessor(m->cx, kp, part, (RqKeyPathFunc)which, loc);
    return symbol ? declare(m, kp, part, which, symbol, loc) : NULL;
}

/* ---- Accessors: bodies ----
 * The member is written as the tree of `base.member`, whose base and indexes are placeholders. So it is read and written
 * like any other: through the memory, the vtable or a witness, with thunks for functions, weak references and all. */

enum { HOLE_BASE = 0, HOLE_ARG };       /* in an accessor; other code has holes of its own */

static const TtExpr *placeholder(LwFn *f, uint32_t hole, const Ty *ty, bool lvalue) {
    TtExpr *e = ONE_NEW(f->cx->arena, TtExpr);
    *e = (TtExpr){.kind = TT_E_PLACEHOLDER, .ty = ty, .lvalue = lvalue, .loc = f->b.loc};
    e->as.hole = hole;
    return e;
}

/* The type in which the member's own functions know the base: the class that declares it, not one below. */
static const Ty *declared_base(LwFn *f, const Ty *base, const Dcl *storage) {
    const Dcl *owner = dcl_nominal(f->cx, storage);
    if (!owner || (owner->kind != DCL_CLASS && owner->kind != DCL_ACTOR)) return base;
    const bool is_meta = ty_is(base, TY_METATYPE);
    const Ty *t = is_meta ? base->as.inner : base;
    while (ty_known(t) && ty_decl(t) != owner) t = ty_superclass(f->cx, t, f->sig);
    if (ty_known(t)) return is_meta ? ty_metatype_as(f->cx, ty_metatype(f->cx, t), base->meta) : t;
    unknown(f, "the class that declares a property in a key path is not above its base");
    return NULL;
}

/* A value of the caller's: an object of our own if it can be one. */
static LwVal take_copy(LwFn *f, IrValue *addr) {
    return lw_class(f, addr->ty).address_only ? lw_plain(addr) : lw_own(f, irb_load(&f->b, addr, IR_F_COPY));
}

static bool bind_arguments(LwFn *f, const IrKeyPathPart *p, IrValue *args, TtCall *call) {
    TtArg *made = ONE_NEW_N(f->cx->arena, TtArg, p->arg_count + 1u);
    for (uint32_t i = 0; i < p->arg_count; i++) {
        LwVal v = take_copy(f, p->arg_count == 1 ? args : irb_elem(&f->b, args, i));
        if (!place_adapt(f, &v, p->arg_types[i], tl_opaque(), tl_exact())) return false;
        lw_bind_hole(f, HOLE_ARG + i, v);
        made[i].expr = (TtExpr *)(uintptr_t)placeholder(f, HOLE_ARG + i, p->arg_types[i], false);
    }
    call->args = made;
    call->arg_count = p->arg_count;
    return true;
}

/* The same member of the type `opened`, which stands in it as ty_opened(0, box). */
static const Substs *opened_substs(LwFn *f, const Substs *subs, const Ty *opened) {
    if (!subs) return NULL;
    const Ty **types = ONE_NEW_N(f->cx->arena, const Ty *, subs->sig->param_count);
    for (uint32_t i = 0; i < subs->sig->param_count; i++) types[i] = ty_replace_opened(f->cx, subs->types[i], 0, opened);
    return ty_substs(f->cx, subs->sig, types, f->sig);
}

typedef struct WriteBackClassExist {
    IrValue *dest, *slot;
    const Ty *exist;
    const Conf **confs;
    uint32_t conf_count;
} WriteBackClassExist;

static void writeback_class_exist(LwFn *f, void *data, bool on_error) {
    const WriteBackClassExist *wb = data;
    IrValue *val = irb_load(&f->b, wb->slot, IR_F_TAKE);
    if (on_error) {
        irb_destroy(&f->b, val);
        return;
    }
    const IrAttrs at = {.ty = wb->exist, .confs = wb->confs, .conf_count = wb->conf_count};
    IrValue *wrapped = irb_inst(&f->b, IR_INIT_EXISTENTIAL_REF_OP, &val, 1, &at, NULL, 0)->results[0];
    irb_store(&f->b, wrapped, wb->dest, IR_F_ASSIGN);
}

static bool open_existential_base(LwFn *f, const Ty *from, const Ty *opened, bool lvalue, LwVal *base) {
    if (!lvalue || lw_class(f, base->v->ty).address_only) return lw_open_box(f, *base, from, opened, lvalue, base);
    if (!from->as.exist.any_object && !from->as.exist.superclass) {
        const LwVal copy = take_copy(f, base->v);
        return lw_open_box(f, copy, from, opened, false, base);
    }
    const uint32_t count = from->as.exist.proto_count;
    const Conf **confs = ONE_NEW_N(f->cx->arena, const Conf *, count + 1u);
    for (uint32_t i = 0; i < count; i++) {
        if (ty_conforms(f->cx, opened, from->as.exist.protos[i], f->sig, &confs[i]) == TY_YES) continue;
        return unknown(f, "it is not known how a value conforms to a protocol of its existential");
    }
    LwVal opened_val;
    const LwVal copy = take_copy(f, base->v);
    if (!lw_open_box(f, copy, from, opened, false, &opened_val)) return false;
    IrValue *slot = lw_temp(f, opened_val.v->ty);
    lw_put(f, opened_val, slot);
    WriteBackClassExist *wb = ONE_NEW(f->cx->arena, WriteBackClassExist);
    *wb = (WriteBackClassExist){.dest = base->v, .slot = slot, .exist = from, .confs = confs, .conf_count = count};
    lw_push_cleanup(f, writeback_class_exist, wb);
    *base = lw_plain(slot);
    return true;
}

/* The part `p` of a value of type `from`. `base`: that value or, if `lvalue`, its memory. */
static const TtExpr *member(LwFn *f, const IrKeyPathPart *p, const Ty *from, uint32_t hole, bool lvalue, LwVal base, IrValue *args) {
    TtRef ref = {.decl = p->decl, .subs = p->subs, .dispatch = keypath_dispatch(f->cx, p->decl)};
    TtExpr *e = ONE_NEW(f->cx->arena, TtExpr);
    DclStorage st;
    if (ty_is(from, TY_EXIST)) {
        const Ty *opened = ty_opened(f->cx, lw_new_opened(f), from);
        if (!open_existential_base(f, from, opened, lvalue, &base)) return NULL;
        from = opened;
        if (keypath_owner_is_protocol(f->cx, p->decl)) {
            ref.subs = opened_substs(f, p->subs, opened);
            if (p->subs && !ref.subs) { unknown(f, "a member of a value of a protocol type is not known"); return NULL; }
        }
    }
    const Ty *base_type = declared_base(f, from, p->decl);
    if (!base_type) return NULL;
    if (!dcl_storage(f->cx, p->decl, &st)) { unknown(f, "it is not known how a property is stored"); return NULL; }
    if (ref.dispatch == TT_WITNESS && !(ref.conf = self_conf(ref.subs, p->decl->parent))) {
        unknown(f, "the conformance behind a requirement is not known");
        return NULL;
    }
    lw_bind_hole(f, hole, base_type == from ? base : lw_recast(f, base, IR_UPCAST_OP, lw_type(f, base_type)));
    ref.base = (TtExpr *)(uintptr_t)placeholder(f, hole, base_type, lvalue);
    ref.direct_storage = st.stored && !st.observed && st.direct_here && ref.dispatch == TT_DIRECT;
    *e = (TtExpr){.kind = TT_E_MEMBER, .lvalue = true, .loc = f->b.loc, .ty = st.is_ref ? ty_ref(f->cx, st.ref, p->ty) : p->ty};
    if (p->decl->kind != DCL_SUBSCRIPT) { e->as.ref = ref; return e; }
    const Ty *func = dcl_type(f->cx, p->decl);
    e->kind = TT_E_SUBSCRIPT;
    e->as.call = (TtCall){.callee = ref, .func_type = ty_known(func) ? ty_subst(f->cx, func, ref.subs, f->sig) : NULL};
    if (!ty_known(e->as.call.func_type)) { unknown(f, "the type of a subscript is not known"); return NULL; }
    return bind_arguments(f, p, args, &e->as.call) ? e : NULL;
}

/* The part `p` as a place that is written. A setter from a protocol that values can conform to changes its self, also in an
 * object, which is not changed by that: stock lends it a variable with the object. `base` is in memory if `changes`. */
static const TtExpr *written_member(LwFn *f, const IrKeyPathPart *p, const Ty *from, uint32_t hole, bool changes, LwVal base, IrValue *args) {
    DclStorage st;
    if (changes || !keypath_owner_is_protocol(f->cx, p->decl) || ty_is(from, TY_EXIST) || !dcl_storage(f->cx, p->decl, &st) || st.set_nonmutating)
        return member(f, p, from, hole, changes, base, args);
    IrValue *memory = lw_temp(f, base.v->ty);
    lw_put(f, base, memory);
    lw_push_destroy_addr(f, memory);
    return member(f, p, from, hole, true, lw_plain(memory), args);
}

static bool get_body(LwFn *f, const IrKeyPath *kp, uint32_t part) {
    LwWant want = lw_into(f->b.block->params.items[0]);
    LwVal nothing;
    want.pattern = tl_opaque();
    const LwVal base = take_copy(f, lw_param(f, 0).v);
    const TtExpr *e = member(f, &kp->parts[part], keypath_base(kp, part), HOLE_BASE, false, base, kp->parts[part].arg_count ? lw_param(f, 1).v : NULL);
    LwPlace *p = e ? place_find(f, e, IR_ACCESS_READ) : NULL;
    if (!p || !place_read_value(f, p, want, &nothing)) return false;
    return lw_return(f, lw_plain(NULL));
}

static bool set_body(LwFn *f, const IrKeyPath *kp, uint32_t part) {
    const IrKeyPathPart *k = &kp->parts[part];
    const bool changes = f->func->sig->params[1].conv == IR_INDIRECT_INOUT;
    LwVal value = lw_copy(f, lw_finish(f, lw_plain(lw_param(f, 0).v), lw_want(LW_ANY)));
    const LwVal base = changes ? lw_param(f, 1) : take_copy(f, lw_param(f, 1).v);
    const TtExpr *e = written_member(f, k, keypath_base(kp, part), HOLE_BASE, changes, base, k->arg_count ? lw_param(f, 2).v : NULL);
    LwPlace *p = e ? place_find(f, e, IR_ACCESS_MODIFY) : NULL;
    if (!p || !place_adapt(f, &value, k->ty, tl_opaque(), tl_exact()) || !lw_place_write(f, p, value)) return false;
    return lw_return(f, lw_plain(NULL));
}

/* A member of Equatable or Hashable. */
static const Dcl *requirement(LwFn *f, DclKnown proto, const char *name) {
    const Dcl *p = dcl_known(f->cx, proto);
    DclList found = {0};
    if (p && dcl_lookup(f->cx, p, sv_from_cstr(name), &found)) {
        for (uint32_t i = 0; i < found.count; i++) if (found.items[i]->parent == p) return found.items[i];
    }
    unknown(f, "a requirement of Equatable or Hashable is not known");
    return NULL;
}

static const Substs *of_argument(LwFn *f, const Dcl *requirement, const Ty *type, const Conf *conf) {
    const GenSig *sig;
    const Substs *s = NULL;
    if (conf && dcl_sig(f->cx, requirement, &sig) && sig) s = ty_substs_with(f->cx, sig, &type, &conf);
    if (!s) unknown(f, "it is not known how the arguments of a key path are compared");
    return s;
}

/* The one stored property of Bool. */
static IrValue *truth(LwFn *f, IrValue *b) {
    DclList fields;
    if (b && dcl_fields(f->cx, ty_decl(b->ty), &fields) && fields.count == 1) return irb_field(&f->b, b, fields.items[0]);
    unknown(f, "it is not known what Bool holds");
    return NULL;
}

static IrValue *equal_argument(LwFn *f, const IrKeyPathPart *p, uint32_t i) {
    const Dcl *equatable = dcl_known(f->cx, DCL_K_EQUATABLE), *equals = requirement(f, DCL_K_EQUATABLE, "==");
    const Conf *conf = equatable ? ty_base_conf(f->cx, p->hashable[i], equatable) : NULL;
    const Substs *subs = equals ? of_argument(f, equals, p->arg_types[i], conf) : NULL;
    LwVal both[2], result;
    if (!subs) return NULL;
    const LwScope scope = lw_scope(f);
    for (uint32_t k = 0; k < 2; k++) {
        IrValue *args = lw_param(f, k).v;
        both[k] = take_copy(f, p->arg_count == 1 ? args : irb_elem(&f->b, args, i));
        if (!place_adapt(f, &both[k], p->arg_types[i], tl_opaque(), tl_exact())) return NULL;
    }
    if (!lw_call_decl(f, equals, subs, both, 2, lw_want(LW_ANY), &result)) return NULL;
    IrValue *bit = truth(f, result.v);
    lw_end_scope(f, scope);
    return bit;
}

static bool equals_body(LwFn *f, const IrKeyPath *kp, uint32_t part) {
    const IrKeyPathPart *p = &kp->parts[part];
    IrB *b = &f->b;
    IrBlock *differ = p->arg_count > 1 ? irb_block(b) : NULL, *done = differ ? irb_block(b) : NULL;
    IrValue *bit = NULL;
    for (uint32_t i = 0; i < p->arg_count; i++) {
        if (i) {
            IrBlock *next = irb_block(b);
            irb_cond_br(b, bit, next, differ);
            irb_at(b, next);
        }
        if (!(bit = equal_argument(f, p, i))) return false;
    }
    if (differ) {
        IrValue *either = irb_param(b, done, bit->ty, false, IR_NONE);
        irb_br(b, done, &bit, 1);
        irb_at(b, differ);
        IrValue *no = irb_int(b, bit->ty, 0);
        irb_br(b, done, &no, 1);
        irb_at(b, done);
        bit = either;
    }
    return lw_return(f, lw_plain(irb_struct(b, f->func->sig->results[0].ty, &bit, 1)));
}

static bool hash_body(LwFn *f, const IrKeyPath *kp, uint32_t part) {
    const IrKeyPathPart *p = &kp->parts[part];
    const Dcl *value = requirement(f, DCL_K_HASHABLE, "hashValue");
    const Substs *subs = value ? of_argument(f, value, p->arg_types[0], p->hashable[0]) : NULL;
    IrValue *args = lw_param(f, 0).v;
    if (!subs) return false;
    LwVal first = take_copy(f, p->arg_count == 1 ? args : irb_elem(&f->b, args, 0)), result;
    if (!place_adapt(f, &first, p->arg_types[0], tl_opaque(), tl_exact())) return false;
    return lw_call_decl(f, value, subs, &first, 1, lw_want(LW_OWNED), &result) && lw_return(f, result);
}

bool lw_make_keypath_accessor(IrModule *m, RqItem *item) {
    static bool (*const bodies[])(LwFn *, const IrKeyPath *, uint32_t) = {
        [RQ_KP_GET] = get_body, [RQ_KP_SET] = set_body, [RQ_KP_EQUALS] = equals_body, [RQ_KP_HASH] = hash_body,
    };
    const RqKey *key = &item->key;
    if (key->number > RQ_KP_HASH) return false;
    IrFunc *func = declare(m, key->keypath, key->part, key->number, item->symbol, item->loc);
    if (!func) return false;
    if (!func->is_declaration) return true;                  /* another key path has the same part */
    func->generics = key->keypath->generics;
    func->loc = item->loc;
    func->is_thunk = true;
    LwFn *f = lw_begin(m, func, item->loc);
    if (f->b.block) (void)bodies[key->number](f, key->keypath, key->part);
    return lw_end(f);
}

/* ---- Reading and writing with a key path ---- */

typedef enum PathKind { PATH_NONE = 0, PATH_ANY, PATH_PARTIAL, PATH_READS, PATH_WRITES, PATH_WRITES_OBJECT } PathKind;

/* What the type of a key path allows, and its class without `& Sendable`. */
static PathKind path_kind(LwFn *f, const Ty *type, const Ty **cls) {
    static const struct { DclKnown known; PathKind kind; } all[] = {
        {DCL_K_KEY_PATH, PATH_READS}, {DCL_K_WRITABLE_KEY_PATH, PATH_WRITES},
        {DCL_K_REFERENCE_WRITABLE_KEY_PATH, PATH_WRITES_OBJECT}, {DCL_K_PARTIAL_KEY_PATH, PATH_PARTIAL},
        {DCL_K_ANY_KEY_PATH, PATH_ANY},
    };
    *cls = ty_is(type, TY_EXIST) ? type->as.exist.superclass : type;
    for (size_t i = 0; *cls && i < sizeof all / sizeof *all; i++)
        if (dcl_is_known(f->cx, ty_decl(*cls), all[i].known)) return all[i].kind;
    unknown(f, "the type of a key path is not known");
    return PATH_NONE;
}

LwPlace *keypath_place(LwFn *f, const TtExpr *e, IrAccess access) {
    const TtExpr *root = e->as.binary.lhs, *path = e->as.binary.rhs;
    LwVal *held = ONE_NEW(f->cx->arena, LwVal);
    const Ty **type = ONE_NEW(f->cx->arena, const Ty *);
    const Ty *cls;
    LwPlace *base = NULL;
    LwVal value;
    if (!one_use(f->cx, ONE_LOWER, ONE_CAP_KEYPATHS, e->loc)) return NULL;
    const PathKind kind = path_kind(f, path->ty, &cls);
    const bool in_object = kind == PATH_WRITES_OBJECT;
    if (!kind) return NULL;
    if (root->lvalue) base = place_find(f, root, in_object ? IR_ACCESS_READ : access);
    else if (lw_expr(f, root, lw_want(LW_BORROWED), &value)) base = place_of_value(f, value, root->ty);
    if (!base || !lw_expr(f, path, lw_want(LW_BORROWED), held)) return NULL;
    LwPlace *p = place_new(f, PLACE_KEYPATH, e->ty);
    *type = path->ty;
    p->loc = e->loc;
    p->base = base;
    p->args = held;
    p->arg_types = type;
    p->arg_count = 1;
    p->storage.settable = kind >= PATH_WRITES;
    p->storage.set_nonmutating = in_object;
    return p;
}

typedef struct Use {
    const Dcl *func;             /* of the library */
    const Substs *subs;          /* <Root, Value>, <Root> for one that does not know the value */
    LwVal path;                  /* as the class that `func` takes */
} Use;

static bool begin_use(LwFn *f, const LwPlace *p, DclKnown function, DclKnown takes, Use *out) {
    const Ty *cls, *type = p->arg_types[0];
    const PathKind kind = path_kind(f, type, &cls);
    if (!kind) return false;
    if (kind < PATH_READS) {                                 /* it can only be read, and the value is an Any */
        function = kind == PATH_ANY ? DCL_K_KP_GET_ANY : DCL_K_KP_GET_PARTIAL;
        takes = kind == PATH_ANY ? DCL_K_ANY_KEY_PATH : DCL_K_PARTIAL_KEY_PATH;
    }
    const Dcl *path_class = dcl_known(f->cx, takes);
    const uint32_t count = kind == PATH_ANY ? 0 : kind == PATH_PARTIAL ? 1 : 2;
    const GenSig *sig;
    out->func = dcl_known(f->cx, function);
    if (!out->func || !path_class || cls->as.nominal.arg_count != count || !dcl_sig(f->cx, out->func, &sig) || !sig) {
        return unknown(f, "the library function that uses a key path is not known");
    }
    const Ty *root = place_value_type(p->base->formal);
    out->subs = ty_substs(f->cx, sig, count ? cls->as.nominal.args : &root, f->sig);
    if (!out->subs) return unknown(f, "the types of a key path do not fit the library function");
    const Ty *want = ty_nominal(f->cx, path_class, cls->as.nominal.args, count);
    out->path = lw_plain(p->args[0].v);                      /* only lent: the place may be used again */
    if (ty_is(type, TY_EXIST)) out->path = lw_recast(f, out->path, IR_UNCHECKED_REF_CAST_OP, lw_type(f, cls));
    if (cls != want) out->path = lw_recast(f, out->path, IR_UPCAST_OP, lw_type(f, want));
    return true;
}

bool keypath_get(LwFn *f, LwPlace *p, LwWant want, LwVal *out) {
    Outlive o;
    Use use;
    LwVal args[2];
    if (!place_outlive_begin(f, p->formal, want, &o) || !begin_use(f, p, DCL_K_KP_GET, DCL_K_KEY_PATH, &use)) return false;
    if (!place_read_value(f, p->base, lw_want(LW_BORROWED), &args[0])) return false;
    args[1] = use.path;
    if (!lw_call_decl(f, use.func, use.subs, args, 2, o.inner, out)) return false;
    *out = place_outlive_end(f, &o, *out);
    return true;
}

static bool writes_object(LwFn *f, const LwPlace *p, bool *out) {
    const Ty *cls;
    const PathKind kind = path_kind(f, p->arg_types[0], &cls);
    *out = kind == PATH_WRITES_OBJECT;
    return *out || kind == PATH_WRITES || (kind && bug(f, "a key path that cannot write is written with"));
}

/* The root as the function that changes something in it takes it: the object, or the memory of the value. */
static bool changed_root(LwFn *f, LwPlace *p, bool is_object, LwVal *out) {
    if (is_object) return place_read_value(f, p->base, lw_want(LW_BORROWED), out);
    *out = lw_plain(lw_place_open(f, p->base, IR_ACCESS_MODIFY));
    return out->v != NULL;
}

/* The literal that `path` is, if that is certain here and it has no arguments. */
static const IrKeyPath *literal_of(LwFn *f, const IrValue *path) {
    while (path && path->def) {
        switch (path->def->op) {
        case IR_UPCAST_OP: case IR_UNCHECKED_REF_CAST_OP: case IR_COPY_VALUE_OP: case IR_BEGIN_BORROW_OP: case IR_MOVE_VALUE_OP:
        case IR_INIT_EXISTENTIAL_REF_OP: case IR_OPEN_EXISTENTIAL_REF_OP:       /* any C & Sendable */
            path = path->def->operands[0];
            continue;
        case IR_KEYPATH_OP: {
            const IrKeyPath *kp = f->m->keypaths.items[path->def->at.number];
            for (uint32_t i = 0; i < kp->part_count; i++) if (kp->parts[i].arg_count) return NULL;
            return kp->part_count ? kp : NULL;
        }
        default: return NULL;
        }
    }
    return NULL;
}

static bool is_member(const IrKeyPathPart *p) {
    return p->kind == IR_KP_STORED || p->kind == IR_KP_GETTABLE || p->kind == IR_KP_SETTABLE;
}

/* Measured, also without optimization: where it is certain which key path is used, its last setter is called at once. The
 * library would read the old value first, which a lazy property or a getter with an effect can tell. */
static bool set_through(LwFn *f, LwPlace *p, const IrKeyPath *kp, LwVal value) {
    uint32_t held = 0;                                       /* up to this part everything is only read */
    for (uint32_t i = 0; i < kp->part_count; i++)
        if (is_member(&kp->parts[i]) && !keypath_changes_base(f->cx, kp, i)) held = i + 1;
    LwPlace *at = p->base;
    for (uint32_t i = 0; at && i < kp->part_count; i++) {
        const IrKeyPathPart *part = &kp->parts[i];
        const Ty *from = keypath_base(kp, i);
        const uint32_t hole = tt_new_hole(f->cx);
        const TtExpr *e;
        LwVal base;
        if (i >= held) base = lw_plain(lw_place_open(f, at, IR_ACCESS_MODIFY));
        else if (!place_read_value(f, at, lw_want(LW_BORROWED), &base)) return false;
        if (!base.v) return false;
        if (is_member(part)) {
            e = i + 1 >= held ? written_member(f, part, from, hole, i >= held, base, NULL) : member(f, part, from, hole, false, base, NULL);
        } else {
            TtExpr *inside = ONE_NEW(f->cx->arena, TtExpr);
            TtExpr *whole = (TtExpr *)(uintptr_t)placeholder(f, hole, from, i >= held);
            *inside = (TtExpr){.kind = part->kind == IR_KP_TUPLE ? TT_E_ELEM : TT_E_FORCE, .ty = part->ty, .lvalue = true, .loc = p->loc};
            if (part->kind == IR_KP_TUPLE) { inside->as.elem.base = whole; inside->as.elem.index = part->index; }
            else inside->as.unary = whole;
            lw_bind_hole(f, hole, base);
            e = inside;
        }
        at = e ? place_find(f, e, i + 1 >= held ? IR_ACCESS_MODIFY : IR_ACCESS_READ) : NULL;
    }
    return at && lw_place_write(f, at, value);
}

bool keypath_set(LwFn *f, LwPlace *p, LwVal value) {
    const LwScope scope = lw_scope(f);
    bool is_object;
    Use use;
    LwVal args[3], nothing;
    const IrKeyPath *known = literal_of(f, p->args[0].v);
    if (known) {
        if (!set_through(f, p, known, value)) return false;
        lw_end_scope(f, scope);
        return true;
    }
    if (!writes_object(f, p, &is_object)) return false;
    if (!begin_use(f, p, is_object ? DCL_K_KP_SET_REF : DCL_K_KP_SET,
                   is_object ? DCL_K_REFERENCE_WRITABLE_KEY_PATH : DCL_K_WRITABLE_KEY_PATH, &use)) return false;
    if (!changed_root(f, p, is_object, &args[0])) return false;
    args[1] = use.path;
    args[2] = value;
    if (!lw_call_decl(f, use.func, use.subs, args, 3, lw_want(LW_IGNORE), &nothing)) return false;
    lw_end_scope(f, scope);
    return true;
}

static void end_modify(LwFn *f, void *data, bool on_error) {
    IrValue *token = data;
    irb_inst(&f->b, on_error ? IR_ABORT_APPLY_OP : IR_END_APPLY_OP, &token, 1, &(IrAttrs){0}, NULL, 0);
}

/* The library declares a function `_swift_modifyAt.._impl` that returns the address and an object to release. What code
 * calls is the runtime's coroutine around it: the same parameters, and it lends the value. */
static IrFunc *modify_function(LwFn *f, const Dcl *declared, bool is_object) {
    const IrSig *sig = tl_sig_of(f->cx, (TlFuncRef){.decl = declared});
    if (!sig || sig->param_count != 2 || !ty_is(sig->params[1].ty, TY_NOMINAL) || sig->params[1].ty->as.nominal.arg_count != 2) {
        unknown(f, "the library function that lends a value behind a key path is not known");
        return NULL;
    }
    const IrSlotTy lent = {.ty = sig->params[1].ty->as.nominal.args[1], .conv = IR_INDIRECT_INOUT};
    const IrSig coroutine = {.rep = IR_REP_THIN, .coro = IR_CORO_YIELD_ONCE, .generics = sig->generics, .params = sig->params,
                             .param_count = 2, .yields = &lent, .yield_count = 1};
    const char *symbol = is_object ? "swift_modifyAtReferenceWritableKeyPath" : "swift_modifyAtWritableKeyPath";
    return ir_func(f->m, symbol, IR_EXTERNAL, ir_sig(f->cx, &coroutine), NULL);
}

/* NULL without a refusal: nobody lends it in the form that is needed; it is read and written then. */
IrValue *keypath_modify(LwFn *f, LwPlace *p) {
    bool is_object;
    Use use;
    LwVal root;
    if (tl_lower(f->cx, p->formal, tl_opaque()) != lw_type(f, p->formal)) return NULL;
    if (!writes_object(f, p, &is_object)) return NULL;
    if (!begin_use(f, p, is_object ? DCL_K_KP_MODIFY_REF : DCL_K_KP_MODIFY,
                   is_object ? DCL_K_REFERENCE_WRITABLE_KEY_PATH : DCL_K_WRITABLE_KEY_PATH, &use)) return NULL;
    IrFunc *func = modify_function(f, use.func, is_object);
    if (!func || !changed_root(f, p, is_object, &root)) return NULL;
    IrValue *ops[3] = {irb_func_ref(&f->b, func), NULL, NULL};
    const IrSig *sig = ir_sig_subst(f->cx, func->sig, use.subs, f->sig);
    if (!sig || !(ops[1] = place_operand(f, root, &sig->params[0])) || !(ops[2] = place_operand(f, use.path, &sig->params[1]))) return NULL;
    const IrInst *i = irb_inst(&f->b, IR_BEGIN_APPLY_OP, ops, 3, &(IrAttrs){.subs = use.subs}, NULL, 0);
    lw_push_cleanup(f, end_modify, i->results[1]);
    return i->results[0];
}

/* Only a value is read here; what can be written too is a place, which a LOAD or an assignment asks for. */
bool lw_expr_apply_keypath(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (e->lvalue) return bug(f, "a place is used as a value without a load");
    LwPlace *p = keypath_place(f, e, IR_ACCESS_READ);
    return p && keypath_get(f, p, want, out);
}
