/*
 * lw_implicit_init.c: inits that nobody wrote, and the functions that give stored properties their first values.
 *
 * The init without arguments and the inits a class inherits are bodies like any other, just made here: the first is
 * empty, the others call super.init with their own parameters. An init of the superclass that a class does not inherit is
 * made as well, and stops the program (lw_init.c). The memberwise init needs no variable for self.
 */
#include "lw_whole.h"
#include "dcl_lists.h"
#include "lw_foreign.h"
#include "tq.h"
#include "tt_priv.h"

static bool refuse_init(OneCx *cx, const Dcl *d, OneWhy why, OneCap cap, const char *text) {
    return one_refuse(cx, ONE_LOWER, why, cap, d->loc, "%s", text);
}

/* ---- Initial values ---- */

static const AstPattern *unwrap_single_pat(const AstPattern *p) {
    while (p) {
        if (p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
        else if (p->kind == PAT_TUPLE && p->as.tuple.elem_count == 1 && !p->as.tuple.elems[0].label.len)
            p = p->as.tuple.elems[0].pat;
        else break;
    }
    return p;
}

static uint32_t count_pat_names(const AstPattern *p) {
    if (!p) return 0;
    if (p->kind == PAT_IDENT) return 1;
    if (p->kind == PAT_VALUE_BINDING) return count_pat_names(p->as.binding.inner);
    if (p->kind == PAT_TUPLE) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) n += count_pat_names(p->as.tuple.elems[i].pat);
        return n;
    }
    return 0;
}

static bool tuple_binding_of(const Dcl *field, uint32_t *binding_out, uint32_t *first_sub_out,
                             const AstPatternBinding **b_out) {
    if (!field || field->kind != DCL_VAR || !field->ast || (field->flags & DCL_F_IMPLICIT)) return false;
    if (field->ast->kind != DECL_VAR && field->ast->kind != DECL_LET) return false;
    uint32_t rem = field->sub, first = 0;
    for (uint32_t i = 0; i < field->ast->as.var_decl.binding_count; i++) {
        const AstPatternBinding *b = &field->ast->as.var_decl.bindings[i];
        const uint32_t n = count_pat_names(b->pattern);
        if (rem < n) {
            if (!b->init || b->init_is_moved) return false;
            const AstPattern *inner = unwrap_single_pat(b->pattern);
            if (!inner || inner->kind == PAT_IDENT) return false;
            if (binding_out) *binding_out = i;
            if (first_sub_out) *first_sub_out = first;
            if (b_out) *b_out = b;
            return true;
        }
        rem -= n;
        first += n;
    }
    return false;
}

static const AstType *plain_ast_type(const AstType *t) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    return t;
}

static bool type_starts_out_set(const AstType *t) {
    t = plain_ast_type(t);
    if (!t) return false;
    if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO) return true;
    if (t->kind != TYPE_TUPLE) return false;
    for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
        if (!type_starts_out_set(t->as.tuple.elems[i].type)) return false;
    }
    return true;
}

/* A stored `var` with no initializer whose written type is a tuple (including `()`)
 * of `?`/`!` optionals or nested such tuples starts out initialized to nils. */
static bool tuple_starts_out_set(const Dcl *field) {
    if (!field || field->image || field->kind != DCL_VAR || !field->ast) return false;
    if ((field->flags & (DCL_F_IMPLICIT | DCL_F_LET)) || field->ast->kind != DECL_VAR) return false;
    uint32_t rem = field->sub;
    for (uint32_t i = 0; i < field->ast->as.var_decl.binding_count; i++) {
        const AstPatternBinding *b = &field->ast->as.var_decl.bindings[i];
        const uint32_t n = count_pat_names(b->pattern);
        if (rem < n) {
            if (b->init || b->init_is_moved || !b->type) return false;
            const AstPattern *inner = unwrap_single_pat(b->pattern);
            if (!inner || inner->kind != PAT_IDENT || n != 1) return false;
            const AstType *t = plain_ast_type(b->type);
            return t && t->kind == TYPE_TUPLE && type_starts_out_set(t);
        }
        rem -= n;
    }
    return false;
}

static TtExpr *default_value_expr(OneCx *cx, const Ty *ty, SrcLoc loc) {
    if (ty_wrapped(cx, ty)) return tt_expr(cx, TT_E_NIL, ty, loc);
    if (!ty_is(ty, TY_TUPLE)) return NULL;
    TtExpr *tuple = tt_expr(cx, TT_E_TUPLE, ty, loc);
    TtExpr **items = ONE_NEW_N(cx->arena, TtExpr *, ty->as.tuple.count);
    for (uint32_t i = 0; i < ty->as.tuple.count; i++) {
        items[i] = default_value_expr(cx, ty->as.tuple.elems[i].type, loc);
        if (!items[i]) return NULL;
    }
    tuple->as.list.items = items;
    tuple->as.list.count = ty->as.tuple.count;
    return tuple;
}

bool wf_has_initial(OneCx *cx, const Dcl *field, bool *out) {
    bool by_nil;
    *out = true;
    if (field->ast && !(field->flags & DCL_F_IMPLICIT)) {
        *out = dcl_starts_out_set(field, &by_nil) || tuple_binding_of(field, NULL, NULL, NULL) ||
               tuple_starts_out_set(field);
        return true;
    }
    if (dcl_is_lazy_storage(field)) return true;
    DclStorage st;
    if (!dcl_storage(cx, field, &st)) return refuse_init(cx, field, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_printf(cx->arena, "it is not known how a property is stored: %s", dcl_why(cx, field)));
    if (st.init) return true;
    if (!field->ast) return refuse_init(cx, field, ONE_WHY_UNKNOWN, ONE_CAP_WRAPPERS, "the initial value of a property that nobody wrote is not known");
    *out = dcl_starts_out_set(field, &by_nil);
    return true;
}

bool wf_stored_init(IrModule *m, const Dcl *field) {
    OneCx *cx = m->cx;
    if (tuple_binding_of(field, NULL, NULL, NULL) || tuple_starts_out_set(field)) return true;
    DclStorage st;
    const Ty *type = dcl_type(cx, field);
    if (!dcl_storage(cx, field, &st) || !ty_known(type)) {
        return refuse_init(cx, field, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_printf(cx->arena, "the type of a property is not known: %s", dcl_why(cx, field)));
    }
    const TtBody *body = wf_value_body(m, field, st.init, type);
    return body && lw_body(m, body, (TlFuncRef){.decl = field, .entry = TL_ENTRY_STORED_INIT});
}

/* The init around the call can have type parameters of its own, or belong to an extension that says more about those of
 * the type: only the type of the instance tells what the function of the property gets. */
bool wf_initial(LwFn *f, const Dcl *field, const Ty *instance, LwWant want, LwVal *out) {
    const Substs *subs = ty_nominal_substs(f->cx, instance, f->sig);
    const Ty *formal = ty_of_member(f->cx, instance, field, f->sig);
    if (!ty_known(formal)) return refuse_init(f->cx, field, ONE_WHY_UNKNOWN, ONE_CAP_BASE, "the type of a property is not known");
    bool by_nil;
    if (tuple_starts_out_set(field)) {
        TtExpr *expr = default_value_expr(f->cx, formal, field->loc);
        if (!expr) return refuse_init(f->cx, field, ONE_WHY_UNKNOWN, ONE_CAP_OPTIONALS, "the default value of a tuple property is not known");
        return lw_expr(f, expr, want, out);
    }
    if (field->image && dcl_starts_out_set(field, &by_nil) && by_nil) {    /* a body of the library: it has no function */
        if (ty_wrapped(f->cx, formal)) {
            *out = lw_finish(f, fr_none(f, formal), want);
            return true;
        }
        TtExpr *expr = default_value_expr(f->cx, formal, field->loc);
        if (!expr) return refuse_init(f->cx, field, ONE_WHY_UNKNOWN, ONE_CAP_OPTIONALS, "the default value of a tuple property is not known");
        return lw_expr(f, expr, want, out);
    }
    return wf_call(f, (TlFuncRef){.decl = field, .entry = TL_ENTRY_STORED_INIT}, subs, NULL, 0, formal, want, out);
}

/* Whether a property behind `at` sets `storage` once more. `all`: also one without an initial value. */
static bool set_again(LwFn *f, const DclList *fields, uint32_t at, const Dcl *storage, bool all) {
    for (uint32_t i = at + 1; dcl_set_twice(storage) && i < fields->count; i++) {
        DclStorage st;
        bool set;
        if (!dcl_has_init_accessor(fields->items[i]) || !dcl_storage(f->cx, fields->items[i], &st)) continue;
        for (uint32_t j = 0; j < st.initializes.count; j++) {
            if (st.initializes.items[j] == storage && (all || (wf_has_initial(f->cx, fields->items[i], &set) && set))) return true;
        }
    }
    return false;
}

/* Gives the storage of the property at `at`, which lies in `whole`, its first value through the init accessor. What the
 * next property replaces at once is made and destroyed. */
static bool set_through_accessor(LwFn *f, const DclList *fields, uint32_t at, bool all, const Ty *instance, LwVal value, IrValue *whole) {
    OneCx *cx = f->cx;
    const Dcl *field = fields->items[at];
    DclStorage st;
    const Dcl *accessor = dcl_accessor(cx, field, DCL_INIT_ACC);
    if (!accessor || !dcl_storage(cx, field, &st)) return refuse_init(cx, field, ONE_WHY_UNKNOWN, ONE_CAP_WRAPPERS, "an init accessor is not known");
    if (st.initializes.count != 1) return refuse_init(cx, field, ONE_WHY_TODO, ONE_CAP_WRAPPERS, "an init accessor that does not set exactly one property");
    const Dcl *set = st.initializes.items[0];
    const Substs *subs = ty_nominal_substs(cx, instance, f->sig);
    const Ty *formal = ty_of_member(cx, instance, set, f->sig);
    IrFunc *func = lw_func(f, (TlFuncRef){.decl = accessor});
    const IrSig *sig = !func ? NULL : func->sig->generics ? ir_sig_subst(cx, func->sig, subs, f->sig) : func->sig;
    if (!sig || !ty_known(formal)) return refuse_init(cx, field, ONE_WHY_UNKNOWN, ONE_CAP_WRAPPERS, "the signature of an init accessor is not known");
    const uint32_t reads = st.accesses.count;
    const bool fits = (sig->param_count == reads + 1 || sig->param_count == reads + 2) && value.v && sig->params[0].ty == value.v->ty;
    if (!fits) return refuse_init(cx, field, ONE_WHY_TODO, ONE_CAP_WRAPPERS, "an init accessor for a value in this form");
    LwVal *args = ONE_NEW_N(cx->arena, LwVal, reads + 2), nothing;
    args[0] = value;
    for (uint32_t i = 0; i < reads; i++) args[i + 1] = lw_plain(irb_field(&f->b, whole, st.accesses.items[i]));
    if (sig->param_count == reads + 2) args[reads + 1] = lw_plain(irb_metatype(&f->b, sig->params[reads + 1].ty));
    const LwWant want = set_again(f, fields, at, set, all) ? lw_want(LW_OWNED) : lw_into(irb_field(&f->b, whole, set));
    return wf_call(f, (TlFuncRef){.decl = accessor}, subs, args, sig->param_count, formal, want, &nothing);
}

/* Measured: from language mode 6 on, a written init that runs on another actor than the property leaves out an initial
 * value that needs the actor, and has to set the property itself. *out: this one is left out. */
static bool leaves_out(OneCx *cx, const Dcl *init, const Dcl *field, bool *out) {
    *out = false;
    if (!one_has_6(cx->options, "IsolatedDefaultValues") || (init->flags & DCL_F_IMPLICIT)) return true;
    const DclIso around = dcl_isolation(cx, init), iso = tt_iso_of_value(cx, field);
    if (iso.kind == DCL_ISO_NONE || (iso.kind != DCL_ISO_UNKNOWN && tt_iso_same(iso, around))) return true;
    const TyAnswer needs = iso.kind == DCL_ISO_UNKNOWN ? TY_CANNOT_TELL : tt_value_needs(cx, field, iso);
    *out = needs == TY_YES;
    return needs != TY_CANNOT_TELL ||
           refuse_init(cx, init, ONE_WHY_TODO, ONE_CAP_ISOLATION, "an init on another actor than its type, which may leave out an initial value");
}

/* Straight into the memory, unless that holds a weak or unowned reference. */
static bool set_initial(LwFn *f, const Dcl *field, const Ty *instance, IrValue *addr) {
    const LwScope scope = lw_scope(f);
    const bool is_ref = ty_is(addr->ty, TY_REF);
    LwVal v;
    if (!wf_initial(f, field, instance, is_ref ? lw_want(LW_OWNED) : lw_into(addr), &v)) return false;
    if (is_ref) wf_store_first(f, v, addr);
    lw_end_scope(f, scope);
    return true;
}

static bool store_tuple_parts(LwFn *f, const Dcl *var_decl, const AstPattern *pat,
                              uint32_t *next_sub, LwVal value, const Ty *pat_ty, IrValue *base) {
    while (pat && pat->kind == PAT_VALUE_BINDING) pat = pat->as.binding.inner;
    if (!pat) return false;
    if (pat->kind == PAT_WILDCARD) return true;
    if (pat->kind == PAT_IDENT) {
        const Dcl *target = dcl_of_ast(f->cx, var_decl->ast, (*next_sub)++);
        if (!target) return refuse_init(f->cx, var_decl, ONE_WHY_BUG, ONE_CAP_BASE, "a tuple property has no declaration");
        wf_store_first(f, value, irb_field(&f->b, base, target));
        return true;
    }
    if (pat->kind == PAT_TUPLE && pat->as.tuple.elem_count == 1 && !pat->as.tuple.elems[0].label.len &&
        !ty_is(lw_type(f, pat_ty), TY_TUPLE)) {
        return store_tuple_parts(f, var_decl, pat->as.tuple.elems[0].pat, next_sub, value, pat_ty, base);
    }
    const Ty *whole = lw_type(f, pat_ty);
    if (pat->kind != PAT_TUPLE || !ty_is(whole, TY_TUPLE) || !ty_is(pat_ty, TY_TUPLE) ||
        whole->as.tuple.count != pat->as.tuple.elem_count || pat_ty->as.tuple.count != pat->as.tuple.elem_count) {
        return refuse_init(f->cx, var_decl, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, "a stored property tuple pattern does not match its value");
    }
    IrSlotTy *slots = ONE_NEW_N(f->cx->arena, IrSlotTy, pat->as.tuple.elem_count + 1);
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, pat->as.tuple.elem_count + 1);
    uint32_t at = 0;
    for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++) slots[i].ty = whole->as.tuple.elems[i].type;
    if (!lw_spread(f, value, whole, slots, pat->as.tuple.elem_count, &at, parts)) return false;
    for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++) {
        if (!store_tuple_parts(f, var_decl, pat->as.tuple.elems[i].pat, next_sub, parts[i],
                               pat_ty->as.tuple.elems[i].type, base)) return false;
    }
    return true;
}

static bool set_tuple_initial(LwFn *f, const Dcl *field, uint32_t binding, uint32_t first_sub,
                              const AstPatternBinding *b, IrValue *base) {
    OneCx *cx = f->cx;
    const TqApi *tq = tq_check_expr(cx, b->init, NULL, field);
    const Ty *tuple_ty = tq ? tq->binding_type(tq->ctx, field->ast, binding) : NULL;
    if (!tuple_ty || !ty_known(tuple_ty)) {
        return refuse_init(cx, field, ONE_WHY_UNKNOWN, ONE_CAP_BASE, "the type of a tuple property initializer is not known");
    }
    const TtBody *body = wf_value_body(f->m, field, b->init, tuple_ty);
    if (!body || body->refused) return false;
    const TtStmt *s = body->stmt_count == 1 ? body->stmts[0] : NULL;
    if (!s || s->kind != TT_S_RETURN || !s->as.expr) {
        return refuse_init(cx, field, ONE_WHY_BUG, ONE_CAP_BASE, "the initial value of a tuple property is no single expression");
    }
    LwVal val;
    if (!lw_expr(f, s->as.expr, lw_want(LW_OWNED), &val)) return false;
    uint32_t next_sub = first_sub;
    return store_tuple_parts(f, field, b->pattern, &next_sub, val, tuple_ty, base);
}

bool wf_set_initials(LwFn *f, const Dcl *init, const Dcl *type, IrValue *self) {
    DclList fields;
    if (!dcl_is_type(type) || type->kind == DCL_ENUM) return true;
    if (!dcl_init_fields(f->cx, type, &fields)) {
        return refuse_init(f->cx, type, ONE_WHY_UNKNOWN, ONE_CAP_BASE, "the stored properties of a type are not known");
    }
    typedef struct DoneTuple { const AstDecl *ast; uint32_t binding; } DoneTuple;
    ONE_VEC(DoneTuple) done = {0};
    /* Emit direct stored properties that an init accessor reads before that accessor runs (even when declared later). */
    uint8_t *state = ONE_NEW_N(f->cx->arena, uint8_t, fields.count + 1);
    ONE_VEC(uint32_t) order = {0};
    for (uint32_t start = 0; start < fields.count; start++) {
        if (state[start] == 2) continue;
        *ONE_PUSH(f->cx->arena, &order) = start;
        while (order.count) {
            const uint32_t i = order.items[order.count - 1];
            if (state[i] == 2) { order.count--; continue; }
            const Dcl *field = fields.items[i];
            bool set, left_out;
            if (dcl_value_replaced(field)) { state[i] = 2; order.count--; continue; }
            if (!wf_has_initial(f->cx, field, &set)) return false;
            if (!set) { state[i] = 2; order.count--; continue; }
            if (!leaves_out(f->cx, init, field, &left_out)) return false;
            if (left_out) { state[i] = 2; order.count--; continue; }
            if (state[i] == 0) {
                state[i] = 1;
                DclStorage st;
                const uint32_t before = order.count;
                if (dcl_has_init_accessor(field) && dcl_storage(f->cx, field, &st)) {
                    for (uint32_t a = st.accesses.count; a-- > 0;) {
                        const Dcl *dep = st.accesses.items[a];
                        if (dcl_has_init_accessor(dep) || dcl_value_replaced(dep)) continue;
                        bool dep_set = false, dep_out = false;
                        if (!wf_has_initial(f->cx, dep, &dep_set)) return false;
                        if (!dep_set) continue;
                        if (!leaves_out(f->cx, init, dep, &dep_out)) return false;
                        if (dep_out) continue;
                        for (uint32_t k = 0; k < fields.count; k++) {
                            if (fields.items[k] == dep && state[k] == 0) {
                                *ONE_PUSH(f->cx->arena, &order) = k;
                                break;
                            }
                        }
                    }
                }
                if (order.count > before) continue;
            }
            order.count--;
            state[i] = 2;
            uint32_t binding = 0, first_sub = 0;
            const AstPatternBinding *tb = NULL;
            const bool is_tuple = tuple_binding_of(field, &binding, &first_sub, &tb);
            if (is_tuple) {
                bool already = false;
                for (uint32_t k = 0; k < done.count; k++) {
                    if (done.items[k].ast == field->ast && done.items[k].binding == binding) { already = true; break; }
                }
                if (already) continue;
                *ONE_PUSH(f->cx->arena, &done) = (DoneTuple){field->ast, binding};
            }
            const LwScope scope = lw_scope(f);
            DclStorage from;
            const SrcLoc outer = f->b.loc;
            if (field->file == f->func->file && dcl_storage(f->cx, field, &from) && from.init) f->b.loc = tt_place(from.init);
            IrValue *base = self;
            const bool in_object = ty_is_class(f->cx, self->ty, f->sig);
            if (in_object) {
                base = self->is_addr ? irb_load_borrow(&f->b, self) : irb_borrow(&f->b, self);
                lw_push_end_borrow(f, base);
            }
            if (is_tuple) {
                if (!set_tuple_initial(f, field, binding, first_sub, tb, base)) return false;
            } else if (dcl_has_init_accessor(field)) {
                LwVal v;
                if (!wf_initial(f, field, self->ty, lw_want(LW_OWNED), &v) || !set_through_accessor(f, &fields, i, false, self->ty, v, base)) return false;
            } else if (!set_initial(f, field, self->ty, irb_field(&f->b, base, field))) return false;
            lw_end_scope(f, scope);
            f->b.loc = outer;
        }
    }
    return true;
}

/* ---- The memberwise init ---- */

typedef struct Members {
    LwFn *f;
    const Ty *self;
    const DclParam *params;
    uint32_t param_count, next;  /* the parameters stand in the order of the properties */
    uint32_t slot;               /* of the next one in the signature */
} Members;

/* The closure of a result builder makes the value. */
static TtExpr *built_value(OneCx *cx, const DclParam *p, SrcLoc loc) {
    const Ty *type = dcl_type(cx, p->decl);
    TtExpr *closure = tt_expr(cx, TT_E_VAR, type, loc);
    closure->as.ref.decl = p->decl;
    TtExpr *call = tt_expr(cx, TT_E_CALL, type->as.func.result, loc);
    call->as.call = (TtCall){.callee = {.dispatch = TT_VALUE}, .value = closure, .func_type = type};
    return call;
}

/* A parameter with its name, or the initial value of a property that has none. */
static bool member_value(Members *w, const Dcl *field, LwWant want, LwVal *out) {
    LwFn *f = w->f;
    const DclParam *p = w->next < w->param_count ? &w->params[w->next] : NULL;
    if (!p || !sv_eq(p->name, dcl_member_label(field))) {
        bool set;
        if (!wf_has_initial(f->cx, field, &set)) return false;
        return set ? wf_initial(f, field, w->self, want, out)
                   : refuse_init(f->cx, field, ONE_WHY_BUG, ONE_CAP_BASE, "the memberwise init does not set a property");
    }
    w->next++;
    const LwVar *var = lw_var(f, p->decl);
    IrValue *held = var ? var->value ? var->value : var->addr : NULL;
    const IrSig *sig = f->func->sig;
    const uint32_t slots = lw_slot_count(lw_type(f, dcl_type(f->cx, p->decl)), sig->params, sig->param_count, w->slot);
    *out = slots == 1 && w->slot < sig->param_count ? lw_param(f, w->slot) : lw_plain(held);
    if (out->v != held) *out = lw_plain(held);               /* a tuple, put together from several parameters */
    w->slot += slots;
    if (p->builder && !ty_is(dcl_type(f->cx, field), TY_FUNC)) return lw_expr(f, built_value(f->cx, p, field->loc), want, out);
    *out = lw_finish(f, *out, want);
    return true;
}

static bool needs_memory(LwFn *f, const Ty *self, const DclList *fields) {
    if (lw_class(f, self).address_only) return true;
    for (uint32_t i = 0; i < fields->count; i++) {
        DclStorage st;
        if (dcl_has_init_accessor(fields->items[i])) return true;
        if (!dcl_storage(f->cx, fields->items[i], &st) || st.is_ref) return true;
    }
    return false;
}

static bool members_in_memory(Members *w, const DclList *fields, const Ty *self) {
    LwFn *f = w->f;
    const bool in_place = ir_sig_indirect_results(f->func->sig) != 0;
    IrValue *whole = in_place ? f->func->blocks.items[0]->params.items[0] : lw_temp(f, self);
    for (uint32_t i = 0; i < fields->count; i++) {
        const LwScope scope = lw_scope(f);
        LwVal v;
        if (dcl_set_through(fields->items[i])) continue;
        if (dcl_has_init_accessor(fields->items[i])) {
            if (!member_value(w, fields->items[i], lw_want(LW_OWNED), &v)) return false;
            if (!set_through_accessor(f, fields, i, true, self, v, whole)) return false;
            lw_end_scope(f, scope);
            continue;
        }
        IrValue *addr = irb_field(&f->b, whole, fields->items[i]);
        if (!member_value(w, fields->items[i], lw_want(ty_is(addr->ty, TY_REF) ? LW_ANY : LW_OWNED), &v)) return false;
        if (v.v && v.v->ty != addr->ty && !ty_is(addr->ty, TY_REF)) {
            return refuse_init(f->cx, fields->items[i], ONE_WHY_TODO, ONE_CAP_CLOSURES, "a property holds a function in another form than its parameter");
        }
        wf_store_first(f, v, addr);
        lw_end_scope(f, scope);
    }
    return lw_return(f, in_place ? lw_plain(NULL) : lw_own(f, irb_load(&f->b, whole, IR_F_TAKE)));
}

static bool members_as_value(Members *w, const DclList *fields, const Ty *self) {
    LwFn *f = w->f;
    IrValue **parts = ONE_NEW_N(f->cx->arena, IrValue *, fields->count + 1);
    LwVal *values = ONE_NEW_N(f->cx->arena, LwVal, fields->count + 1);
    for (uint32_t i = 0; i < fields->count; i++) {
        const Dcl *field = fields->items[i];
        if (!member_value(w, field, lw_want(LW_OWNED), &values[i])) return false;
        const Ty *held = tl_lower(f->cx, dcl_type(f->cx, field), tl_of_decl(f->cx, field));
        if (values[i].v && values[i].v->ty != held) {
            return refuse_init(f->cx, field, ONE_WHY_TODO, ONE_CAP_CLOSURES, "a property holds a function in another form than its parameter");
        }
    }
    for (uint32_t i = 0; i < fields->count; i++) {
        parts[i] = values[i].v ? lw_forward(f, values[i]) : irb_tuple(&f->b, ty_void(f->cx), NULL, 0);
    }
    return lw_return(f, lw_own(f, irb_struct(&f->b, self, parts, fields->count)));
}

/* ---- Bodies for the others ---- */

/* The parameters of the init and self, as for a written one. NULL after a refusal. */
static TtBody *body_of(OneCx *cx, const Dcl *init, const DclParam **params, uint32_t *count) {
    TtBody *body = ONE_NEW(cx->arena, TtBody);
    const Dcl *self = dcl_self_param(cx, init);
    body->decl = init;
    body->type = dcl_type(cx, init);
    body->loc = body->end = init->loc;
    body->iso = dcl_isolation(cx, init);
    body->has_self = true;
    if (!self || !ty_known(body->type) || !dcl_sig(cx, init, &body->sig) || !dcl_params(cx, init, params, count) ||
        body->iso.kind == DCL_ISO_UNKNOWN) {
        const char *why = dcl_why(cx, init);
        refuse_init(cx, init, ONE_WHY_UNKNOWN, ONE_CAP_BASE,
                    one_printf(cx->arena, "the type of an init that nobody wrote is not known%s%s", why ? ": " : "", why ? why : ""));
        return NULL;
    }
    const Dcl **all = ONE_NEW_N(cx->arena, const Dcl *, *count + 1);
    for (uint32_t i = 0; i < *count; i++) all[i] = (*params)[i].decl;
    all[*count] = self;
    body->params = all;
    body->param_count = *count + 1;
    return body;
}

static bool memberwise(IrModule *m, const TtBody *body, const DclParam *params, uint32_t count) {
    OneCx *cx = m->cx;
    const Dcl *init = body->decl, *type = dcl_nominal(cx, init);
    const Ty *instance = dcl_type(cx, body->params[count]);
    DclList fields;
    if (!dcl_init_fields(cx, type, &fields)) return refuse_init(cx, init, ONE_WHY_UNKNOWN, ONE_CAP_BASE, "the stored properties of a type are not known");
    LwFn *f = wf_open(m, (TlFuncRef){.decl = init, .entry = TL_ENTRY_ALLOC}, body->sig, body->loc, body->end);
    if (!f) return false;
    TtBody *own = ONE_NEW(cx->arena, TtBody);
    const Dcl **with_type = ONE_NEW_N(cx->arena, const Dcl *, count + 1);
    for (uint32_t i = 0; i < count; i++) with_type[i] = params[i].decl;
    with_type[count] = wf_param(cx, init, "self", ty_metatype(cx, instance));
    *own = *body;
    own->params = with_type;
    if (!f->b.block || !lw_bind_params(f, own)) return lw_end(f);
    const Ty *self = lw_type(f, instance);
    Members w = {.f = f, .self = self, .params = params, .param_count = count};
    const bool ok = needs_memory(f, self, &fields) ? members_in_memory(&w, &fields, self) : members_as_value(&w, &fields, self);
    if (ok && w.next != count) refuse_init(cx, init, ONE_WHY_UNKNOWN, ONE_CAP_WRAPPERS, "a parameter of the memberwise init belongs to no stored property");
    return lw_end(f);
}

/* `super.init(a: a, b: b)`, with whatever effects it has. */
static bool call_inherited(OneCx *cx, TtBody *body, const Dcl *base, const DclParam *params, uint32_t count) {
    const SrcLoc loc = body->loc;
    const Dcl *self = body->params[count];
    const Ty *super = ty_superclass(cx, dcl_type(cx, self), body->sig);
    const Ty *type = dcl_type(cx, base);
    if (!super || !ty_known(super) || !ty_is(type, TY_FUNC)) {
        return refuse_init(cx, body->decl, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "the inherited init is not known");
    }
    TtArg *args = ONE_NEW_N(cx->arena, TtArg, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        const bool is_inout = params[i].own == TY_OWN_INOUT;
        TtExpr *var = tt_expr(cx, TT_E_VAR, dcl_type(cx, params[i].decl), loc);
        var->as.ref.decl = params[i].decl;
        var->lvalue = is_inout;
        args[i].expr = var;
        if (is_inout) {
            args[i].expr = tt_expr(cx, TT_E_INOUT, var->ty, loc);
            args[i].expr->as.unary = var;
        }
    }
    TtExpr *object = tt_expr(cx, TT_E_VAR, dcl_type(cx, self), loc);
    object->as.ref.decl = self;
    TtExpr *up = tt_expr(cx, TT_E_CONVERT, super, loc);
    up->as.convert.how = TT_C_UPCAST;
    up->as.convert.expr = object;
    const Ty *unit = ty_void(cx);
    TtExpr *call = tt_expr(cx, TT_E_CALL, base->flags & DCL_F_FAILABLE ? ty_optional(cx, unit) : unit, loc);
    const GenSig *sig;
    const Substs *subs;
    if (!dl_inherited_init(cx, body->decl, base, &sig, &subs) || sig != body->sig)
        return refuse_init(cx, body->decl, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "the inherited init substitutions are not known");
    const uint32_t message = DCL_F_OBJC | DCL_F_DYNAMIC;                     /* as a class of a header has them all */
    call->as.call = (TtCall){.callee = {.decl = base, .subs = subs, .base = up,
                                        .dispatch = (base->flags & message) == message ? TT_OBJC_SUPER : TT_DIRECT},
                             .func_type = subs ? ty_subst(cx, type, subs, body->sig) : type, .args = args, .arg_count = count,
                             .can_throw = type->as.func.thrown != NULL, .is_async = type->as.func.async};
    TtStmt **stmts = ONE_NEW(cx->arena, TtStmt *);
    stmts[0] = tt_stmt(cx, TT_S_EXPR, loc);
    stmts[0]->as.expr = call;
    body->stmts = stmts;
    body->stmt_count = 1;
    return true;
}

bool lw_implicit_init(IrModule *m, const Dcl *init) {
    OneCx *cx = m->cx;
    const DclParam *params;
    uint32_t count;
    TtBody *body = body_of(cx, init, &params, &count);
    if (!body) return false;
    const Dcl *type = dcl_nominal(cx, init);
    if (dcl_init_traps(init)) return lw_init(m, body, init);
    if (init->flags & DCL_F_OVERRIDE) {
        const Dcl *base;
        if (!dcl_overridden(cx, init, &base) || !base) {
            return refuse_init(cx, init, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "the inherited init is not known");
        }
        return call_inherited(cx, body, base, params, count) && lw_init(m, body, init);
    }
    if (!count) return lw_init(m, body, init);
    if (type->kind != DCL_STRUCT) return refuse_init(cx, init, ONE_WHY_UNKNOWN, ONE_CAP_DERIVED, "an init with parameters that nobody wrote");
    return memberwise(m, body, params, count);
}
