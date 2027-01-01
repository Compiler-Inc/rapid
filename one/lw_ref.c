/*
 * lw_ref.c: names. Which function a reference means and how it is found, members of values, and types as values. What
 * can be written to is a place (lw_place.c) and never comes here: the tree has a LOAD around it.
 */
#include "lw.h"
#include "lw_foreign.h"
#include "lw_place.h"

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_BASE, f->b.loc, "%s", what);
}
static bool bug(LwFn *f, const char *what) { return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, f->b.loc, "%s", what); }
static bool todo(LwFn *f, OneCap cap, const char *what) {
    return lw_refuse(f, ONE_WHY_TODO, cap, f->b.loc, "%s", what);
}

/* ---- The function behind an entry ---- */

/* The symbol of a function that is made on request, or NULL. */
static const char *requested(LwFn *f, TlFuncRef ref, const SymLink *link) {
    SrcLoc loc = f->b.loc;
    if (ref.constant) return rq_library_body(f->cx, ref, loc);
    switch (ref.entry) {
    case TL_ENTRY_WITNESS: return rq_witness_thunk(f->cx, ref.conf, ref.decl, loc);
    case TL_ENTRY_VTABLE_THUNK: return rq_vtable_thunk(f->cx, ref.decl, ref.base, loc);
    case TL_ENTRY_CURRY: return rq_curry_thunk(f->cx, ref.decl, loc);
    case TL_ENTRY_OBJC: return rq_objc_thunk(f->cx, ref, loc);
    case TL_ENTRY_DEFAULT_ARG: return link->defined_here ? rq_default_arg(f->cx, ref.decl, ref.index, loc) : NULL;
    /* The interface of a library shows it for a type whose fields are fixed, and the library has no function for it. */
    case TL_ENTRY_STORED_INIT: return link->defined_here && ref.decl->image ? rq_library_body(f->cx, ref, loc) : NULL;
    default: break;
    }
    const DclReach reach = dcl_reach(f->cx, ref.decl);
    /* No library exports the value that a stored property starts with. */
    if (ref.entry == TL_ENTRY_STORED_INIT && link->defined_here && (reach == DCL_CLIENT || reach == DCL_EXTERNAL))
        return rq_library_body(f->cx, ref, loc);
    switch (reach) {
    case DCL_CLIENT: return rq_library_body(f->cx, ref, loc);
    case DCL_BACK_DEPLOY: return rq_back_deploy(f->cx, ref.decl, loc);
    case DCL_INLINE_C: return rq_inline_c(f->cx, ref.decl, loc);
    default: return NULL;
    }
}

static IrFunc *declare(LwFn *f, TlFuncRef ref, const IrSig *sig) {
    DclReach reach = dcl_reach(f->cx, ref.decl);
    if (reach == DCL_NOWHERE || reach == DCL_REACH_UNKNOWN) {
        const char *why = dcl_why(f->cx, ref.decl);
        unknown(f, why ? why : "it is not known where a function comes from");
        return NULL;
    }
    SymLink link;
    if (!sig || !sym_link(f->cx, ref, &link)) {
        const char *why = dcl_why(f->cx, ref.decl);
        unknown(f, sig ? one_printf(f->cx->arena, "the linkage of a function is not known: %.*s, entry %d, reach %d%s%s",
                                    (int)ref.decl->name.len, ref.decl->name.ptr, (int)ref.entry, (int)reach,
                                    why && *why ? ": " : "", why ? why : "")
                       : one_printf(f->cx->arena, "the signature of a called function is not known, %s", tl_sig_gap(f->cx, ref)));
        return NULL;
    }
    uint32_t mark = one_mark(f->cx);
    const char *symbol = requested(f, ref, &link);
    if (!one_clean_since(f->cx, mark)) return NULL;
    IrLinkage linkage = ref.constant ? IR_PRIVATE : symbol ? IR_SHARED : link.defined_here ? link.linkage
                      : link.weak_import ? IR_EXTERNAL_WEAK : IR_EXTERNAL;
    const TtBody *local = symbol ? NULL : lw_local_func(f, ref.decl);
    if (local) symbol = lw_body_symbol(f->cx, local);
    if (!symbol) symbol = reach == DCL_C ? sym_foreign(f->cx, ref.decl) : sym_func(f->cx, ref);
    if (!symbol) {
        const char *why = dcl_why(f->cx, ref.decl);
        unknown(f, one_printf(f->cx->arena, "the symbol of a function is not known: %.*s, entry %d%s%s", (int)ref.decl->name.len,
                              ref.decl->name.ptr, (int)ref.entry, why && *why ? ": " : "", why ? why : ""));
        return NULL;
    }
    IrFunc *known = ir_find_func(f->m, symbol);
    return known && known->sig == sig ? known : ir_func(f->m, symbol, linkage, sig, ref.decl);
}

IrFunc *lw_func(LwFn *f, TlFuncRef ref) { return declare(f, ref, tl_sig_of(f->cx, ref)); }

/* ---- Which entry a reference means ---- */

/* The copy that is meant: a call in the program says so, and one in a copy means the copy of the next function. */
static const TtConstant *copy_of(LwFn *f, const TtRef *ref) {
    if (ref->constant) return ref->constant;
    const TtBody *around = lw_function_around(f);
    const TtConstant *c = around ? around->constant : NULL;
    for (uint32_t i = 1; c && i < c->count; i++) if (c->chain[i] == ref->decl && c->chain[i - 1] == around->decl) return c;
    return NULL;
}

static TlFuncRef entry_of_ref(LwFn *f, const TtRef *ref) {
    TlFuncRef r = {.decl = ref->decl, .constant = copy_of(f, ref)};
    if (ref->decl->kind == DCL_INIT)                /* a table of a protocol has the one that makes the value, also for self.init */
        r.entry = ref->allocating || ref->dispatch == TT_WITNESS ? TL_ENTRY_ALLOC : TL_ENTRY_INIT;
    if (ref->decl->kind == DCL_CASE) r.entry = TL_ENTRY_CASE;
    const DclReach reach = dcl_reach(f->cx, ref->decl);
    /* Who names a `dynamic` member of Swift itself, and not its selector, means the function behind it: observers do. */
    const Dcl *entity = ref->decl->kind == DCL_ACCESSOR ? ref->decl->parent : ref->decl;
    const bool swift_init = ref->decl->kind == DCL_INIT && !lw_is_c_function(f, ref->decl);
    r.foreign = ((reach == DCL_C || reach == DCL_INLINE_C) && !swift_init) || (reach == DCL_OBJC && dcl_foreign(f->cx, entity));
    return r;
}

/* A requirement that repeats one of an inherited protocol has no entry of its own: the first one is called. */
static bool first_requirement(LwFn *f, TtRef *ref) {
    if (!ref->conf) return bug(f, "a requirement is called without a conformance");
    for (;;) {
        const Dcl *up = NULL;
        const GenSig *sig = NULL;
        if (!dcl_overridden(f->cx, ref->decl, &up)) return unknown(f, "it is not known which requirement is repeated");
        if (!up) return true;
        const Dcl *proto = dcl_nominal(f->cx, up);
        const Conf *conf = proto ? ty_base_conf(f->cx, ref->conf, proto) : NULL;
        if (!conf && proto && ty_conforms(f->cx, ref->conf->type, proto, f->sig, &conf) != TY_YES) conf = NULL;
        bool same_params = dcl_sig(f->cx, up, &sig) && sig && ref->subs && ref->subs->sig->param_count == sig->param_count;
        const Substs *subs = same_params ? ty_substs(f->cx, sig, ref->subs->types, f->sig) : NULL;
        if (!conf || !subs) return unknown(f, "the conformance to an inherited protocol is not known");
        ref->decl = up;
        ref->conf = conf;
        ref->subs = subs;
    }
}

/* Slots that the class adds come first. */
static bool has_slot(LwFn *f, const Dcl *d, bool allocating, bool *out) {
    const DclSlot *slots;
    uint32_t count;
    const Dcl *cls = dcl_nominal(f->cx, d);
    *out = false;
    if (!cls || !dcl_vtable(f->cx, cls, &slots, &count)) return false;
    for (uint32_t i = 0; i < count && slots[i].new_slot && !*out; i++) {
        *out = slots[i].func == d && slots[i].allocating == (d->kind == DCL_INIT && allocating);
    }
    return true;
}

static bool is_override(const Dcl *d) {
    return ((d->flags | (d->kind == DCL_ACCESSOR && d->parent ? d->parent->flags : 0u)) & DCL_F_OVERRIDE) != 0;
}

static bool is_imported_resilient_class(const Dcl *cls) {
    return cls && cls->image && (cls->flags & (DCL_F_RESILIENT | DCL_F_FROZEN));
}

/* An imported resilient class has no full vtable in its interface, so an override that is not exported
 * itself and fits its base's slot dispatches through that base entry. */
static bool shares_base_slot(LwFn *f, const Dcl *d, const Dcl *up) {
    if (!up || dcl_reach(f->cx, d) == DCL_EXTERNAL) return false;
    const Dcl *entity = d->kind == DCL_ACCESSOR && d->parent ? d->parent : d;
    const Dcl *up_entity = up->kind == DCL_ACCESSOR && up->parent ? up->parent : up;
    if (up_entity->kind == DCL_INIT && (up_entity->flags & DCL_F_CONVENIENCE) && !(up_entity->flags & DCL_F_REQUIRED)) {
        return false;
    }
    if (entity->access > up_entity->access || (entity->access == DCL_INTERNAL && up_entity->access == DCL_PACKAGE)) {
        return false;
    }
    bool fits = false;
    return dcl_override_fits(f->cx, d, up, &fits) && fits;
}

/* The method that introduced the entry through which `d` is called: `d` itself, or the one it overrides. NULL: not known. */
static const Dcl *introduced_by(LwFn *f, const Dcl *d, bool allocating) {
    while (is_override(d)) {
        bool own;
        const Dcl *up = NULL;
        if (!has_slot(f, d, allocating, &own)) {
            if (!is_imported_resilient_class(dcl_nominal(f->cx, d))) break;
            if (!dcl_overridden(f->cx, d, &up) || !shares_base_slot(f, d, up)) break;
            d = up;
            continue;
        }
        if (own) return d;
        if (!dcl_overridden(f->cx, d, &up) || !up) break;
        d = up;
    }
    if (!is_override(d)) return d;
    const char *why = dcl_why(f->cx, d), *of_class = dcl_why(f->cx, dcl_nominal(f->cx, d));
    if (!why || !*why) why = of_class;
    unknown(f, why && *why ? why : "it is not known which entry of a class an override uses");
    return NULL;
}

/* An override is found in the entry that the first declaration made, so it has the conventions of that one. */
static bool describe_method(LwFn *f, const TtRef *ref, LwCallee *out) {
    TlFuncRef entry = entry_of_ref(f, ref);
    const Dcl *first = introduced_by(f, ref->decl, ref->allocating);
    if (!first) return false;
    if (first != ref->decl) {
        entry.entry = TL_ENTRY_VTABLE_THUNK;
        entry.base = first;
        out->pattern = tl_of_decl(f->cx, first);
        out->by_base = true;
    }
    out->sig = tl_sig_of(f->cx, entry);
    return true;
}

/* The superclass may get other methods without us being compiled again: then they are looked up when we run. */
static bool super_is_looked_up(LwFn *f, const Dcl *d) {
    const Dcl *cls = dcl_nominal(f->cx, d);
    const bool resilient = cls && ((cls->flags & DCL_F_RESILIENT) ||
                                   (dcl_module_of(cls) != dcl_this_module(f->cx) && dcl_has_resilient_metadata(f->cx, cls)));
    return resilient && !((d->flags | cls->flags) & DCL_F_FINAL);
}

/* All of the callee but the function itself: enough to evaluate the arguments. `ref` may change to the declaration that
 * has the entry. */
bool lw_describe(LwFn *f, TtRef *ref, LwCallee *out) {
    const Dcl *d = ref->decl;
    const bool observer = d->kind == DCL_ACCESSOR && (d->acc == DCL_WILL_SET || d->acc == DCL_DID_SET);
    if (observer && ref->dispatch == TT_CLASS) ref->dispatch = TT_DIRECT;                  /* it has no entry */
    if (ref->dispatch == TT_WITNESS && !first_requirement(f, ref)) return false;
    *out = (LwCallee){.subs = ref->subs, .pattern = ref->subs ? tl_of_decl(f->cx, ref->decl) : tl_exact()};
    if (ref->dispatch == TT_CLASS || (ref->dispatch == TT_SUPER && super_is_looked_up(f, ref->decl))) {
        if (!describe_method(f, ref, out)) return false;
    } else if (ref->dispatch == TT_OBJC || ref->dispatch == TT_OBJC_SUPER) {
        return todo(f, ONE_CAP_OBJC_CALLS, "a call through Objective-C: the selector is not known here");
    } else {
        const TtBody *local = lw_local_func(f, ref->decl);
        out->sig = local && local->capture_count ? tl_sig_of_body(f->cx, local) : tl_sig_of(f->cx, entry_of_ref(f, ref));
    }
    /* `extension Pair where A == Int, B == Int`: every argument is fixed, so that nothing is left to pass. */
    if (out->sig && out->subs && !out->sig->generics) *out = (LwCallee){.sig = out->sig, .pattern = tl_exact(), .by_base = out->by_base};
    if (out->sig) return true;
    const char *gap = tl_sig_gap(f->cx, entry_of_ref(f, ref));
    return unknown(f, gap ? one_printf(f->cx->arena, "the signature of a function is not known, %s", gap)
                          : "the signature of a function is not known");
}

/* ---- Finding it ---- */

/* The search for a method of the superclass starts at the class that says `super`: its self stands below the UPCAST. */
static IrValue *self_below(LwFn *f, const TtRef *ref, IrValue *self) {
    const TtExpr *e = ref->base;
    while (e && e->kind == TT_E_CONVERT && (e->as.convert.how == TT_C_UPCAST || e->as.convert.how == TT_C_UPCAST_META)) {
        e = e->as.convert.expr;
    }
    const Ty *own = e ? lw_type(f, e->ty) : self->ty;
    if (ty_is(own, TY_SELF)) own = own->as.inner;
    if (own == self->ty) return self;
    return lw_recast(f, lw_plain(self), ty_is(own, TY_METATYPE) ? IR_UNCHECKED_BITCAST_OP : IR_UNCHECKED_REF_CAST_OP, own).v;
}

static bool look_up(LwFn *f, const TtRef *ref, IrValue *self, LwCallee *out) {
    if (!self) return bug(f, "a method is called on nothing");
    bool is_super = ref->dispatch == TT_SUPER;
    if (is_super) self = self_below(f, ref, self);
    const Dcl *decl = ref->decl;
    if (is_override(decl) && is_imported_resilient_class(dcl_nominal(f->cx, decl))) {
        const Dcl *first = introduced_by(f, decl, ref->allocating);
        if (!first) return false;
        decl = first;
    }
    const IrAttrs at = {.decl = decl, .sig = out->sig, .flags = ref->allocating ? IR_F_ALLOCATING : 0u};
    out->func = irb_inst(&f->b, is_super ? IR_SUPER_METHOD_OP : IR_CLASS_METHOD_OP, &self, 1, &at, NULL, 0)->results[0];
    return true;
}

bool tt_ast_may_need_constant(OneCx *cx, const Dcl *d);      /* tt_constant.c */

bool lw_callee(LwFn *f, const TtRef *given, IrValue *self, LwCallee *out) {
    TtRef ref = *given;
    if (ref.dispatch == TT_VALUE) return bug(f, "a function value has no declaration");
    if (!lw_describe(f, &ref, out)) return false;
    if (ref.dispatch == TT_WITNESS) {
        const IrAttrs at = {.ty = ref.conf->type, .decl = ref.decl, .confs = &ref.conf, .conf_count = 1, .sig = out->sig};
        out->func = irb_inst(&f->b, IR_WITNESS_METHOD_OP, NULL, 0, &at, NULL, 0)->results[0];
        return true;
    }
    if (ref.dispatch == TT_CLASS || (ref.dispatch == TT_SUPER && super_is_looked_up(f, ref.decl))) {
        return look_up(f, &ref, self, out);
    }
    const TlFuncRef entry = entry_of_ref(f, &ref);
    if (entry.constant ? !ref.constant && !lw_use_constant(f, entry.constant, ref.decl)
                       : (ref.wants_constant || tt_may_need_constant(f->cx, ref.decl)) &&
                         tt_ast_may_need_constant(f->cx, ref.decl) && tt_needs_constant(f->cx, ref.decl)) {
        return lw_refuse(f, ONE_WHY_UNSUPPORTED, ONE_CAP_LIBRARY, f->b.loc, "a library function that needs a constant text");
    }
    IrFunc *func = declare(f, entry, out->sig);
    if (!func) return false;
    out->func = irb_func_ref(&f->b, func);
    return true;
}

/* ---- Names and members ---- */

bool lw_can_copy(LwFn *f, const Ty *lowered);                /* lw_ownership.c */

static bool misused_place(LwFn *f, const TtExpr *e) {
    return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, e->loc, "a place is used as a value without a load");
}

/* Globals, computed properties, weak and unowned variables: whoever knows how to read places reads these too. */
static bool read_place(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwPlace *place = lw_place(f, e);
    return place && lw_place_read(f, place, want, out);
}

bool lw_expr_var(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (e->lvalue) return misused_place(f, e);
    const Dcl *decl = e->as.ref.decl;
    const LwVar *var = lw_var(f, decl);
    if (!var) {
        if (decl->kind == DCL_VAR && !dcl_is_in_code(decl)) return read_place(f, e, want, out);
        if (decl->kind == DCL_VAR && decl->name.len)
            return lw_refuse(f, ONE_WHY_SOURCE, ONE_CAP_CLOSURES, e->loc,
                             "closure captures '%.*s' before it is declared", (int)decl->name.len, decl->name.ptr);
        return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, e->loc, "a variable is used outside its scope");
    }
    if (var->addr && var->value) return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, e->loc, "an `async let` is read without waiting for it");
    IrValue *held = var->addr ? var->addr : var->value;
    if (held && (ty_is(held->ty, TY_REF) || var->pattern.orig || var->pattern.opaque)) return read_place(f, e, want, out);
    *out = lw_plain(held);
    lw_mark_read(&f->b, want, held);
    /* A variable holds a function as its type says; an array or an Optional wants one that is called with addresses. */
    if (want.pattern.orig || want.pattern.opaque) return place_adapt(f, out, e->ty, tl_exact(), want.pattern);
    if (held && want.use != LW_IGNORE && (e->ty->flags & TY_HAS_SELF)) {
        const Ty *target = lw_lowered(f, e->ty, want.pattern);
        if (target != held->ty) lw_as_self(f, out, target);
    }
    return true;
}

bool lw_expr_member(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (e->lvalue) return misused_place(f, e);
    const TtRef *ref = &e->as.ref;
    DclStorage st;
    bool part_of_struct = ref->direct_storage && ref->base && !ref->base->lvalue && ty_is(ref->base->ty, TY_NOMINAL) &&
                          ref->base->ty->as.nominal.decl->kind == DCL_STRUCT;
    if (!part_of_struct || !dcl_storage(f->cx, ref->decl, &st) || st.is_ref) return lw_member_of_value(f, e, want, out);
    if (lw_makes_temporary(f, ref->base)) return lw_member_of_value(f, e, want, out);
    if (!lw_can_copy(f, lw_type(f, ref->base->ty))) return lw_member_of_value(f, e, want, out);    /* a part may be taken alone */
    LwVal base;
    if (!lw_expr(f, ref->base, lw_want(LW_BORROWED), &base)) return false;
    *out = lw_plain(irb_field(&f->b, base.v, ref->decl));
    return true;
}

/* ---- Types as values ---- */

/* What says the dynamic type of self: self itself, or its type. NULL: there is none. */
IrValue *lw_self_source(LwFn *f) {
    const TtBody *body = f->body;
    const LwVar *self = NULL;
    /* In a static function self is the type, and a closure captures it as any constant. */
    for (uint32_t i = 0; body && !self && i < body->capture_count; i++) {
        const Dcl *var = body->captures[i].var;
        if (var && var->kind == DCL_PARAM && var->sub == UINT32_MAX) self = lw_var(f, body->captures[i].inner);
    }
    if (!self && body && body->has_self) self = lw_var(f, body->params[body->param_count - 1]);
    return f->self_type ? f->self_type : self ? self->value ? self->value : self->addr : NULL;
}

/* The dynamic type of self, thick. */
IrValue *lw_self_metatype(LwFn *f) {
    IrValue *v = lw_self_source(f);
    if (!v) {
        lw_refuse(f, ONE_WHY_BUG, ONE_CAP_CLASSES, f->b.loc, "Self is used where there is no self");
        return NULL;
    }
    if (ty_is(v->ty, TY_METATYPE)) {
        return v->ty->meta == TY_META_THIN ? irb_metatype(&f->b, ty_metatype_as(f->cx, v->ty, TY_META_THICK)) : v;
    }
    if (!v->is_addr && ty_is_class(f->cx, v->ty, f->sig)) {
        const IrAttrs at = {.ty = ty_metatype(f->cx, v->ty)};
        return irb_inst(&f->b, IR_VALUE_METATYPE_OP, &v, 1, &at, NULL, 0)->results[0];
    }
    return irb_metatype(&f->b, ty_metatype_as(f->cx, ty_metatype(f->cx, v->ty), TY_META_THICK));
}

IrValue *lw_metatype(LwFn *f, const Ty *formal, const Ty *lowered) {
    if (!ty_is(formal, TY_METATYPE) || !ty_is(lowered, TY_METATYPE) || lowered->meta == TY_META_NONE) {
        lw_refuse(f, ONE_WHY_UNSUPPORTED, ONE_CAP_EXISTENTIALS, f->b.loc, "the type of an existential type as a value");
        return NULL;
    }
    if (!ty_is(formal->as.inner, TY_SELF)) return irb_metatype(&f->b, lowered);
    IrValue *self = lw_self_metatype(f);
    if (!self || self->ty == lowered) return self;
    if (lowered->meta == TY_META_OBJC && self->ty->meta == TY_META_THICK) return irb_cast(&f->b, IR_THICK_TO_OBJC_META_OP, self, formal);
    LwVal v = lw_plain(self);                                /* self of a static function says its class, not Self */
    lw_as_self(f, &v, lowered);
    return v.v;
}

bool lw_expr_type(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    *out = lw_plain(lw_metatype(f, e->ty, lw_lowered(f, e->ty, want.pattern)));
    return out->v != NULL;
}

bool lw_expr_type_value(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    const Ty *of = e->as.unary->ty->as.inner;
    IrValue *n = ty_is(of, TY_INTEGER) ? irb_int(&f->b, ty_builtin(f->cx, "Int64"), of->as.integer)
                                       : irb_inst(&f->b, IR_TYPE_VALUE_OP, NULL, 0, &(IrAttrs){.ty = of}, NULL, 0)->results[0];
    *out = lw_plain(irb_struct(&f->b, lw_type(f, e->ty), &n, 1));
    return true;
}

/* ---- Functions as values ---- */

/* `v` holds a function of type `formal` as its declaration says it; `lowered` is how it is wanted. */
static bool as_wanted(LwFn *f, LwVal v, const Ty *formal, const Ty *lowered, TlPattern from, LwWant want, LwVal *out) {
    if (!ty_is(lowered, TY_LFUNC)) return unknown(f, "the conventions of a function value are not known");
    *out = v.v && v.v->ty != lowered ? lw_reabstract(f, v, formal, from, want.pattern) : v;
    return out->v && out->v->ty == lowered ? true : unknown(f, "a function value has other conventions than wanted");
}

/* One that needs no context, or whose context is only its type arguments. */
static bool plain_value(LwFn *f, const LwCallee *callee, const TtExpr *e, TlPattern from, LwWant want, LwVal *out) {
    const Ty *lowered = lw_lowered(f, e->ty, want.pattern);
    if (callee->sig->rep != IR_REP_THIN) return todo(f, ONE_CAP_CLOSURES, "a function of another language as a value");
    const IrSig *sig = callee->subs ? ir_sig_subst(f->cx, callee->sig, callee->subs, f->sig) : callee->sig;
    const IrSig *thick = sig ? tl_sig_applied(f->cx, sig, 0) : NULL;
    if (!thick) return unknown(f, "the conventions of a function value are not known");
    if (callee->subs) {
        *out = lw_own(f, irb_partial_apply(&f->b, callee->func, callee->subs, NULL, NULL, 0, thick, false));
    } else {
        /* `sendable` and the like do not change the code. */
        bool same = ty_is(lowered, TY_LFUNC) && tl_same_abi(f->cx, thick, lowered->as.lfunc);
        const IrAttrs at = {.sig = same ? lowered->as.lfunc : thick};
        *out = lw_plain(irb_inst(&f->b, IR_THIN_TO_THICK_OP, &callee->func, 1, &at, NULL, 0)->results[0]);
    }
    return as_wanted(f, *out, e->ty, lowered, from, want, out);
}

/* A C function as a value: directly if `@convention(c)` is wanted, otherwise through a thin Swift thunk that forwards
 * to the C entry point (which also lets a surrounding `@convention(c)` conversion recover a plain function). */
static bool c_value(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const Ty *lowered = lw_lowered(f, e->ty, want.pattern);
    const TlFuncRef entry = lw_foreign_entry(f, &e->as.ref);
    IrFunc *target = lw_func(f, entry);
    if (!target) return false;
    if (ty_is(lowered, TY_LFUNC) && lowered->as.lfunc->rep == IR_REP_C) {
        *out = lw_function_as(f, lw_plain(irb_func_ref(&f->b, target)), lowered);
        return out->v != NULL;
    }
    if (!ty_is(e->ty, TY_FUNC)) return unknown(f, "the type of a C function value is not known");
    if (e->as.ref.subs || target->sig->generics || ty_is_dependent(e->ty)) {
        return todo(f, ONE_CAP_CLOSURES, "a generic C function as a value");
    }
    const Ty *exact = lw_type(f, e->ty);
    if (!ty_is(exact, TY_LFUNC)) return unknown(f, "the conventions of a C function value are not known");
    IrSig thin_sig = *exact->as.lfunc;
    thin_sig.rep = IR_REP_THIN;
    thin_sig.noescape = thin_sig.sendable = false;
    const IrSig *sig = ir_sig(f->cx, &thin_sig);
    const char *symbol = one_printf(f->cx->module->arena, "%s.c_thunk", target->symbol);
    IrFunc *thunk = ir_find_func(f->m, symbol);
    if (thunk && thunk->sig != sig) { thunk = NULL; symbol = NULL; }
    if (!thunk) {
        thunk = symbol ? ir_func(f->m, symbol, IR_PRIVATE, sig, NULL) : lw_helper(f, "c_thunk", sig);
        if (!thunk) return false;
        thunk->is_thunk = true;
        LwFn *inner = lw_begin(f->m, thunk, f->b.loc);
        uint32_t count = sig->param_count;
        LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, count + 1u);
        for (uint32_t i = 0; i < count; i++) args[i] = lw_param(inner, i);
        TtRef ref = e->as.ref;
        ref.base = NULL;
        const LwForeignCall call = {.ref = &ref, .can_throw = e->ty->as.func.thrown != NULL,
                                    .result = e->ty->as.func.result};
        LwVal res;
        bool ok = lw_apply_foreign(inner, &call, args, count, lw_want(LW_OWNED), &res) && lw_return(inner, res);
        if (!lw_end(inner) || !ok) return false;
    }
    if (thunk->refused) return false;
    const LwCallee wrapped = {.func = irb_func_ref(&f->b, thunk), .sig = thunk->sig, .pattern = tl_exact()};
    return plain_value(f, &wrapped, e, tl_exact(), want, out);
}

/* A method takes its self first and gives a function of the rest: the curry thunk does that. */
static bool method_value(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    TtRef ref = e->as.ref;
    LwCallee callee;
    if (ref.dispatch == TT_OBJC && ref.base) {
        LwVal object;
        if (!lw_expr(f, ref.base, lw_want(LW_BORROWED), &object)) return false;
        return dcl_may_lack(f->cx, ref.decl, ref.base->ty, f->sig) ? lw_optional_member(f, &ref, object, e->ty, want, out)
                                                : lw_foreign_value(f, &ref, object, e->ty, want, out);
    }
    if (ref.dispatch == TT_DIRECT && lw_is_c_function(f, ref.decl) && ref.base) {
        if ((ref.decl->flags & DCL_F_STATIC) && ty_is(ref.base->ty, TY_METATYPE)) return c_value(f, e, want, out);
        if (!ty_is(ref.base->ty, TY_METATYPE)) {
            LwVal object;
            if (!lw_expr(f, ref.base, lw_want(LW_BORROWED), &object)) return false;
            return lw_foreign_value(f, &ref, object, e->ty, want, out);
        }
    }
    if (ref.dispatch == TT_OBJC && !ref.base && ref.decl && ref.decl->kind == DCL_FUNC &&
        !(ref.decl->flags & DCL_F_STATIC) && ty_is(e->ty, TY_FUNC) && e->ty->as.func.param_count == 1 &&
        ty_is(e->ty->as.func.result, TY_FUNC)) {
        const Ty *exact = lw_type(f, e->ty);
        if (!ty_is(exact, TY_LFUNC)) return unknown(f, "the conventions of an Objective-C method value are not known");
        IrSig thin_sig = *exact->as.lfunc;
        thin_sig.rep = IR_REP_THIN;
        thin_sig.noescape = thin_sig.sendable = false;
        const IrSig *sig = ir_sig(f->cx, &thin_sig);
        IrFunc *thunk = lw_helper(f, "objc_curry", sig);
        if (!thunk) return false;
        thunk->is_thunk = true;
        LwFn *inner = lw_begin(f->m, thunk, f->b.loc);
        LwVal res;
        bool ok = lw_foreign_value(inner, &ref, lw_param(inner, 0), e->ty->as.func.result, lw_want(LW_OWNED), &res) &&
                  lw_return(inner, res);
        if (!lw_end(inner) || !ok) return false;
        const LwCallee wrapped = {.func = irb_func_ref(&f->b, thunk), .sig = thunk->sig, .pattern = tl_exact()};
        return plain_value(f, &wrapped, e, tl_exact(), want, out);
    }
    if (ref.dispatch != TT_DIRECT && ref.dispatch != TT_CLASS && ref.dispatch != TT_WITNESS) {
        return todo(f, ONE_CAP_CLOSURES, "a method of the superclass or of Objective-C as a value");
    }
    if (!lw_describe(f, &ref, &callee)) return false;
    IrFunc *curry = lw_func(f, (TlFuncRef){.decl = ref.decl, .entry = TL_ENTRY_CURRY});
    const Ty *type = dcl_type(f->cx, ref.decl);
    if (!curry || !ty_known(type)) return curry ? unknown(f, "the type of a method is not known") : false;
    const TyFunc whole = {.result = type, .escaping = true};
    callee = (LwCallee){.func = irb_func_ref(&f->b, curry), .sig = curry->sig, .subs = curry->sig->generics ? ref.subs : NULL};
    if (callee.subs) callee.pattern = (TlPattern){.orig = ty_func(f->cx, &whole), .sig = ref.subs->sig};
    if (!ref.base) return plain_value(f, &callee, e, callee.pattern, want, out);
    const IrSig *sig = callee.subs ? ir_sig_subst(f->cx, curry->sig, callee.subs, f->sig) : curry->sig;
    LwVal self;
    if (!sig || sig->param_count != 1) return unknown(f, "the signature of a curry thunk is not known");
    if (!lw_expr(f, ref.base, lw_want(LW_BORROWED), &self) || !lw_fit_self(f, &self, ref.base->ty, &sig->params[0])) return false;
    return lw_apply(f, &callee, &self, 1, NULL, false, e->ty, want, out);
}

/* `T.init`: the thunk takes only the arguments of the init and calls it for the T that stands there. */
static bool init_value(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    TtRef ref = e->as.ref;
    LwCallee init;
    const bool names_type = ref.base && ref.base->kind == TT_E_TYPE && ty_is(ref.base->ty, TY_METATYPE);
    const bool foreign = lw_is_foreign_ref(f, &ref);
    if (!ref.allocating || !names_type || (!foreign && ref.dispatch != TT_DIRECT && ref.dispatch != TT_WITNESS)) {
        return todo(f, ONE_CAP_CLOSURES, "an init as a value of a type that is known only when it runs");
    }
    if (foreign) init = (LwCallee){.pattern = ref.subs ? tl_of_decl(f->cx, ref.decl) : tl_exact()};
    else if (!lw_describe(f, &ref, &init)) return false;
    const Ty *self = dcl_self_type(f->cx, ref.decl->parent);
    if (ty_known(self)) self = ty_subst(f->cx, self, ref.subs, f->sig);
    if (self != ref.base->ty->as.inner) return todo(f, ONE_CAP_CLOSURES, "an inherited init as a value");
    IrFunc *thunk = lw_func(f, (TlFuncRef){.decl = ref.decl, .entry = TL_ENTRY_CURRY});
    if (!thunk) return false;
    const LwCallee callee = {.func = irb_func_ref(&f->b, thunk), .sig = thunk->sig, .pattern = init.pattern,
                             .subs = thunk->sig->generics ? ref.subs : NULL};
    return plain_value(f, &callee, e, callee.pattern, want, out);
}

bool lw_expr_func(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const Dcl *decl = e->as.ref.decl;
    const TtBody *local = lw_local_func(f, decl);
    if (local && local->capture_count) {
        *out = lw_closure(f, local, want.pattern);
        return out->v != NULL;
    }
    if (decl->kind == DCL_INIT) return init_value(f, e, want, out);
    bool is_member = decl->kind == DCL_FUNC && !local && dcl_nominal(f->cx, decl) != NULL && !dcl_is_in_code(decl);
    if (e->as.ref.base || is_member) return method_value(f, e, want, out);
    const DclReach reach = dcl_reach(f->cx, decl);
    if (reach == DCL_C || reach == DCL_INLINE_C) return c_value(f, e, want, out);
    LwCallee callee;
    return lw_callee(f, &e->as.ref, NULL, &callee) && plain_value(f, &callee, e, callee.pattern, want, out);
}
