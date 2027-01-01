/*
 * lw_closure.c: closures, local functions and functions used as values: a function together with what it captures.
 *
 * The body of a closure literal is made for the abstraction that its context wants, so no thunk is needed around it.
 * A closure that cannot escape lies on the stack and borrows its captures; any other one owns them.
 */
#include "lw_place.h"
#include "lw_isolation.h"
#include "ir_region.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P17 and P18); these lines go when they are there. */
bool lw_bind_params(LwFn *f, const TtBody *body);
LwVal lw_to_lowered(LwFn *f, LwVal v, const Ty *to);
LwVal lw_partial(LwFn *f, const LwCallee *callee, IrValue *isolation, const LwVal *captures, uint32_t count,
                 const Ty *to);
bool lw_closure_uses_generics(const TtBody *c);
IrValue *lw_none_object(LwFn *f, const Ty *optional);
bool lw_captured_pack(LwFn *f, IrValue *pack, const Ty *tuple, LwVal *out);        /* lw_pack.c */
const TtBody *lw_closure_in_round(LwFn *f, const TtBody *c, const Substs **subs);  /* lw_pack_closure.c */

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, f->b.loc, "%s", what);
}
static bool bug(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_CLOSURES, f->b.loc, "%s", what);
}
static bool todo(LwFn *f, OneCap cap, const char *what) {
    return lw_refuse(f, ONE_WHY_TODO, cap, f->b.loc, "%s", what);
}

/* ---- A function and its captures become one value ---- */

/* Memory for a value that somebody wants behind an address. */
static IrValue *in_memory(LwFn *f, LwVal v, const Ty *ty) {
    IrValue *memory = lw_temp(f, ty);
    lw_put(f, v, memory);
    return memory;
}

/* On the stack a capture is only looked at; otherwise the closure takes it over: an object, or what lies at an address. */
static IrValue *capture_operand(LwFn *f, LwVal v, const IrSlotTy *slot, bool on_stack) {
    if (!v.v && ty_is_void(slot->ty)) v = lw_plain(irb_tuple(&f->b, slot->ty, NULL, 0));
    if (!v.v || v.v->ty != slot->ty) { bug(f, "a capture has another type than its parameter"); return NULL; }
    if (slot->conv == IR_INDIRECT_ALIASABLE || slot->conv == IR_INDIRECT_INOUT) {
        if (!v.v->is_addr) { bug(f, "a captured variable has no memory"); return NULL; }
        return v.v;
    }
    if (!ir_conv_is_addr(slot->conv)) {
        if (!on_stack) return lw_forward(f, v);
        IrValue *held = lw_borrowed(f, v);
        /* The capture outlives the call's last direct use of its owner. */
        if (held && held->own == IR_OWNED) {
            held = irb_borrow(&f->b, held);
            lw_push_end_borrow(f, held);
        }
        return held;
    }
    if (on_stack) return v.v->is_addr ? v.v : lw_own(f, in_memory(f, v, slot->ty)).v;
    if (!v.v->is_addr || !v.cleanup.index) return in_memory(f, v, slot->ty);
    lw_cleanup_off(f, v.cleanup);
    return v.v;
}

static LwVal thin_to_thick(LwFn *f, IrValue *func, const IrSig *sig) {
    return lw_plain(irb_inst(&f->b, IR_THIN_TO_THICK_OP, &func, 1, &(IrAttrs){.sig = sig}, NULL, 0)->results[0]);
}

/* The last parameters of `callee` are the captures; the isolation is none of them. The result has the lowered function
 * type `to`. */
LwVal lw_partial(LwFn *f, const LwCallee *callee, IrValue *isolation, const LwVal *captures, uint32_t count,
                 const Ty *to) {
    OneCx *cx = f->cx;
    const LwVal none = lw_plain(NULL);
    if (!ty_is(to, TY_LFUNC)) { unknown(f, "the conventions of a function value are not known"); return none; }
    const IrSig *want = to->as.lfunc;
    const IrSig *sig = callee->subs ? ir_sig_subst(cx, callee->sig, callee->subs, f->sig) : callee->sig;
    const IrSig *rest = sig ? tl_sig_applied(cx, sig, count) : NULL;
    if (!rest) { unknown(f, "the signature of a closure is not known"); return none; }
    IrSig made = *rest;
    made.sendable = want->sendable;
    made.noescape = want->noescape;
    made.erased_iso = isolation != NULL;
    const IrSig *result = ir_sig(cx, &made);
    if (!count && !isolation && !callee->subs) {
        bool fits = tl_same_abi(cx, result, want);
        return lw_to_lowered(f, thin_to_thick(f, callee->func, fits ? want : result), to);
    }
    const uint32_t first = sig->param_count - count;
    IrValue **operands = ONE_NEW_N(cx->arena, IrValue *, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        operands[i] = capture_operand(f, captures[i], &sig->params[first + i], want->noescape);
        if (!operands[i]) return none;
    }
    IrValue *closure = irb_partial_apply(&f->b, callee->func, callee->subs, isolation, operands, count, result,
                                         want->noescape);
    LwVal v = lw_plain(closure);
    if (want->noescape) lw_push_dealloc(f, closure);
    else v = lw_own(f, closure);
    return lw_to_lowered(f, v, to);
}

/* ---- The body of a closure ---- */

static bool held_alike(LwFn *f, const TtBody *c, const Ty *t, TlPattern pattern) {
    return tl_lower(f->cx, t, pattern) == tl_lower(f->cx, t, (TlPattern){.sig = c->sig});
}

/* The signature of the body for a pattern. Parameters are bound and results returned as they are held, so where a
 * function inside of them would need a conversion the body keeps its own abstraction and gets a thunk. An inout parameter
 * is memory of the caller, which no thunk can convert: the body reads and writes it as the caller holds it. */
static const IrSig *body_sig(LwFn *f, const TtBody *c, TlPattern pattern) {
    OneCx *cx = f->cx;
    const IrSig *exact = tl_sig_of_body(cx, c);
    if (!exact || (c->decl && dcl_is_local_func(c->decl)) || (!pattern.orig && !pattern.opaque)) return exact;
    const TyFunc *t = &c->type->as.func;
    for (uint32_t i = 0; i < t->param_count; i++) {
        if (t->params[i].own != TY_OWN_INOUT && !held_alike(f, c, t->params[i].type, tl_param(cx, pattern, i))) return exact;
    }
    if (!held_alike(f, c, t->result, tl_result(cx, pattern))) return exact;
    const IrSig *value = tl_sig_of_value(cx, c->type, pattern);
    if (!value || value->caller_iso != exact->caller_iso) return exact;

    const uint32_t captures = c->capture_count, n = value->param_count;
    IrSlotTy *params = ONE_NEW_N(cx->arena, IrSlotTy, n + captures + 1);
    for (uint32_t i = 0; i < n; i++) params[i] = value->params[i];
    for (uint32_t i = 0; i < captures; i++) params[n + i] = exact->params[exact->param_count - captures + i];
    IrSig sig = *exact;
    sig.params = params;
    sig.param_count = n + captures;
    sig.results = value->results;
    sig.result_count = value->result_count;
    sig.error = value->error;
    return ir_sig(cx, &sig);
}

static void fill_body(IrModule *m, IrFunc *func, const TtBody *body, TlPattern pattern) {
    LwFn *f = lw_begin(m, func, body->loc);
    f->given = pattern;
    if (f->b.block && lw_bind_params(f, body)) {
        if (func->sig->async) lw_hop_back(f);
        else if (body->checks_actor && !lw_check_own_executor(f, body->loc)) { lw_end(f); return; }
        const bool implicit = body->decl && body->decl->kind == DCL_ACCESSOR && !body->decl->acc_ast;
        const bool ok = implicit ? lw_observed_setter(f, body) : lw_block(f, body->stmts, body->stmt_count, body->end);
        /* For a context that wants a T the `()` of the body has a slot of its own. */
        if (ok && ty_is_void(body->type->as.func.result)) lw_return(f, lw_plain(NULL));
    }
    lw_end(f);
}

/* The declaration alone does not say in which closure a local function is written. */
const char *lw_body_symbol(OneCx *cx, const TtBody *body) {
    if (body->symbol) return body->symbol;
    const TtBody *around = body;
    while (around && around->decl) around = around->outer;
    if (!around) return sym_func(cx, (TlFuncRef){.decl = body->decl});
    const char *symbol = sym_closure(cx, body);
    while (around->outer) around = around->outer;
    return symbol && around->constant ? one_printf(cx->arena, "%s.constant.%u", symbol, around->constant->number) : symbol;
}

/* The function of a closure or local function, not filled yet if this is its first use. */
static IrFunc *body_func(LwFn *f, const TtBody *c, const IrSig *sig) {
    const char *symbol = lw_body_symbol(f->cx, c);
    if (!symbol || !sig) {
        const char *why = sig ? "" : tl_sig_gap_of_body(f->cx, c);
        unknown(f, sig ? "the symbol of a closure is not known"
                       : one_printf(f->cx->arena, "the signature of a closure is not known%s%s", why && *why ? ", " : "", why ? why : ""));
        return NULL;
    }
    IrFunc *func = ir_func(f->m, symbol, IR_PRIVATE, sig, c->decl);
    if (!func) return NULL;
    func->linkage = IR_PRIVATE;
    func->generics = c->sig;
    func->file = f->func->file;
    func->loc = c->loc;
    func->end = c->end;
    return func;
}

static bool plain_literal(const TtBody *c) {
    return !c->decl && !c->sig && !c->capture_count;
}

/* Each exit through a defer converts the same literal again. A fresh
 * copy has no symbol yet, but still names the same statement list. */
static bool repeated_callback(const IrFunc *func, const TtBody *c) {
    const TtBody *first = func->race ? func->race->body : NULL;
    return first && !c->symbol && plain_literal(c) && plain_literal(first) &&
           first->symbol == func->symbol && first->outer == c->outer && first->type == c->type &&
           first->number == c->number && first->loc.offset == c->loc.offset &&
           first->stmt_count == c->stmt_count && first->stmts == c->stmts;
}

/* A `defer` is lowered once for each way out, but what is written in it is one closure. The first time leaves its symbol
 * in the body, so that another closure of the same name is noticed: it must not run the code of this one. */
static IrFunc *made_func(LwFn *f, const TtBody *c, const IrSig *sig, TlPattern pattern) {
    if (c->refused) {
        lw_refuse(f, ONE_WHY_UNSUPPORTED, ONE_CAP_CLOSURES, c->loc, "a part of a closure could not be built");
        return NULL;
    }
    IrFunc *func = body_func(f, c, sig);
    if (!func) return NULL;
    func->is_autoclosure = c->autoclosure;
    if (func->is_declaration) {
        ((TtBody *)(uintptr_t)c)->symbol = func->symbol;
        /* Conversion to a C function can pass a temporary body with the
         * enclosing signature removed. Isolation checking retains the body
         * beyond this call. Its statements already live in the arena. */
        if (plain_literal(c)) {
            TtBody *saved = ONE_NEW(f->cx->arena, TtBody);
            *saved = *c;
            c = saved;
        }
        fill_body(f->m, func, c, pattern);
    } else if (c->symbol != func->symbol && !repeated_callback(func, c)) {
        bug(f, "two closures have the same symbol");
        return NULL;
    }
    if (func->refused) unknown(f, "the body of a closure is refused");
    return func->refused ? NULL : func;
}

/* ---- Captures ---- */

static LwVal ref_box(LwFn *f, const Ty *ref, LwVal strong, const Dcl *var) {
    IrValue *box = irb_alloc_box(&f->b, ref, var);
    IrValue *const both[2] = {lw_borrowed(f, strong), irb_project_box(&f->b, box, ref)};
    irb_inst(&f->b, IR_STORE_REF_OP, both, 2, &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
    return lw_own(f, box);
}

/* A strong reference as an unowned one, which only memory can make. */
static LwVal unowned_value(LwFn *f, const Ty *ref, LwVal strong) {
    IrValue *memory = lw_temp(f, ref);
    IrValue *const both[2] = {lw_borrowed(f, strong), memory};
    irb_inst(&f->b, IR_STORE_REF_OP, both, 2, &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
    return lw_own(f, irb_load(&f->b, memory, IR_F_TAKE));
}

static LwVal weaken(LwFn *f, const TtCapture *c, const IrSlotTy *slot, LwVal strong) {
    const TyRefKind kind = c->kind == TT_CAP_WEAK ? TY_REF_WEAK
                         : c->kind == TT_CAP_UNOWNED ? TY_REF_UNOWNED : TY_REF_UNMANAGED;
    const Ty *ref = ty_ref(f->cx, kind, tl_lower(f->cx, c->type, lw_pattern_here(f, tl_exact())));
    if (kind == TY_REF_UNMANAGED) {
        return lw_plain(irb_cast(&f->b, IR_REF_TO_UNMANAGED_OP, lw_borrowed(f, strong), ref));
    }
    return slot->ty == ref ? unowned_value(f, ref, strong) : ref_box(f, ref, strong, c->inner);
}

/* `[x = e]`. The initializer gives the value to capture. Its conversion
 * from weak or unowned storage must run before we make the new reference. */
static bool listed_capture(LwFn *f, const TtCapture *c, const IrSlotTy *slot, LwVal *out) {
    const TtExpr *e = c->init;
    if (c->kind == TT_CAP_VALUE) return lw_expr(f, e, lw_want(LW_OWNED), out);
    if (ty_is(e->ty, TY_REF)) return bug(f, "the reference of a capture list is stored already");
    /* The strong reference goes away before anything after the list runs: it alone may keep the object. */
    const LwScope scope = lw_scope(f);
    if (!lw_expr(f, e, lw_want(LW_BORROWED), out)) return false;
    IrValue *held = lw_forward(f, weaken(f, c, slot, *out));
    lw_end_scope(f, scope);
    *out = c->kind == TT_CAP_UNMANAGED ? lw_plain(held) : lw_own(f, held);
    return true;
}

/* A weak constant that has no box yet: its reference is read and stored again. */
static LwVal boxed_again(LwFn *f, const TtCapture *c, const IrSlotTy *slot, IrValue *memory) {
    IrValue *strong = irb_inst(&f->b, IR_LOAD_REF_OP, &memory, 1, &(IrAttrs){.flags = IR_F_COPY}, NULL, 0)->results[0];
    return weaken(f, c, slot, lw_own(f, strong));
}

static bool capture_value(LwFn *f, const TtCapture *c, const IrSlotTy *slot, LwVal *out, SrcLoc owner_loc) {
    if (c->init) return listed_capture(f, c, slot, out);
    if (c->kind == TT_CAP_METATYPE) {
        *out = lw_plain(lw_self_metatype(f));
        if (out->v) *out = lw_to_lowered(f, *out, slot->ty);
        return out->v != NULL;
    }
    const LwVar *var = lw_var(f, c->var);
    if (!var) {
        if (c->var && c->var->name.len)
            return lw_refuse(f, ONE_WHY_SOURCE, ONE_CAP_CLOSURES, owner_loc.line ? owner_loc : f->b.loc,
                             "closure captures '%.*s' before it is declared", (int)c->var->name.len, c->var->name.ptr);
        return bug(f, "a closure captures a variable that is not in scope");
    }
    IrValue *held = var->addr ? var->addr : var->value;
    switch (c->kind) {
    case TT_CAP_BOX:
        if (!var->box) return bug(f, "a closure shares a variable that has no box");
        *out = lw_plain(var->box);
        return true;
    case TT_CAP_ADDRESS:
        if (!var->addr) return bug(f, "a closure shares a variable that has no memory");
        *out = lw_plain(var->addr->ty == slot->ty ? var->addr
                                                  : lw_place_open(f, lw_place_of_var(f, var, c->type), IR_ACCESS_MODIFY));
        return true;
    case TT_CAP_WEAK: case TT_CAP_UNOWNED:
        if (held && slot->ty != held->ty) {
            *out = var->box ? lw_plain(var->box) : boxed_again(f, c, slot, held);
            return true;
        }
        *out = lw_plain(held);
        return true;
    case TT_CAP_VALUE: case TT_CAP_UNMANAGED: case TT_CAP_METATYPE:
        *out = lw_plain(held);
        if (held && ty_is(held->ty, TY_PACK)) return lw_captured_pack(f, held, slot->ty, out);
        return lw_held_as(f, held, slot->ty, out) || bug(f, "a capture has another type than its parameter");
    }
    return bug(f, "a capture of no kind");
}

static LwVal *capture_values(LwFn *f, const TtBody *c, const IrSig *sig) {
    const IrSlotTy *slots = sig->params + (sig->param_count - c->capture_count);
    LwVal *values = ONE_NEW_N(f->cx->arena, LwVal, c->capture_count + 1);
    for (uint32_t i = 0; i < c->capture_count; i++) {
        if (!capture_value(f, &c->captures[i], &slots[i], &values[i], c->loc)) return NULL;
    }
    return values;
}

/* ---- The isolation that an @isolated(any) closure carries ---- */

/* `A.shared`, read as if the source said so. lw_isolation.c (P23) has the same for hops. */
static bool global_actor(LwFn *f, const Ty *actor, LwVal *out) {
    const Dcl *proto = dcl_known(f->cx, DCL_K_GLOBAL_ACTOR), *shared = dcl_known(f->cx, DCL_K_GLOBAL_ACTOR_SHARED);
    const Conf *conf = NULL;
    DclWitness witness;
    if (!proto || !shared || !ty_known(actor) || ty_conforms(f->cx, actor, proto, f->sig, &conf) != TY_YES ||
        conf->kind != CONF_CONCRETE || !dcl_witness(f->cx, conf->stated, shared, &witness) || !witness.decl) {
        return unknown(f, "the global actor of a closure is not known");
    }
    if (witness.sig) return todo(f, ONE_CAP_ISOLATION, "a global actor with generic parameters");
    TtExpr *member = tt_expr(f->cx, TT_E_MEMBER, dcl_type(f->cx, witness.decl), f->b.loc);
    if (!ty_known(member->ty)) return unknown(f, "the type of a global actor is not known");
    member->as.ref.decl = witness.decl;
    member->as.ref.base = tt_expr(f->cx, TT_E_TYPE, ty_metatype(f->cx, actor), f->b.loc);
    return lw_expr(f, member, lw_want(LW_OWNED), out);
}

static bool isolating_capture(LwFn *f, const TtBody *c, const LwVal *captures, LwVal *out) {
    const uint32_t at = tt_actor_capture(c);
    if (at == UINT32_MAX) return bug(f, "a closure is isolated to an actor that it does not capture");
    if (c->captures[at].kind == TT_CAP_UNOWNED || c->captures[at].kind == TT_CAP_UNMANAGED)
        return place_strong(f, captures[at], out);
    if (c->captures[at].init) {
        *out = lw_copy(f, captures[at]);
        return out->v != NULL;
    }
    const LwVar *held = lw_var(f, c->captures[at].var);
    *out = lw_plain(held ? held->value ? held->value : held->addr : NULL);
    return out->v || bug(f, "the actor of a closure has no value");
}

/* An Optional<any Actor>, borrowed or owned. */
static bool isolation_value(LwFn *f, const TtBody *c, const LwVal *captures, const Ty *ty, LwVal *out) {
    switch (c->iso.kind) {
    case DCL_ISO_NONE:
        *out = lw_plain(lw_none_object(f, ty));
        return out->v != NULL;
    case DCL_ISO_GLOBAL_ACTOR:
        if (!global_actor(f, c->iso.actor, out)) return false;
        break;
    case DCL_ISO_SELF: case DCL_ISO_PARAM:
        if (!isolating_capture(f, c, captures, out)) return false;
        break;
    case DCL_ISO_CALLER: case DCL_ISO_ERASED:
        return todo(f, ONE_CAP_ISOLATION, "an @isolated(any) closure that takes over the isolation of its context");
    case DCL_ISO_UNKNOWN:
        return unknown(f, "the isolation of a closure is not known");
    }
    *out = lw_to_lowered(f, *out, ty);
    return out->v != NULL;
}

/* ---- Checking whether a closure body depends on enclosing generic parameters ---- */

static bool subs_depend(const Substs *s) {
    if (!s || !s->sig) return false;
    for (uint32_t i = 0; i < s->sig->param_count; i++)
        if (s->types && s->types[i] && ty_is_dependent(s->types[i])) return true;
    for (uint32_t i = 0; i < s->sig->conf_count; i++) {
        const Conf *c = s->confs ? s->confs[i] : NULL;
        if (!c) continue;
        if (c->type && ty_is_dependent(c->type)) return true;
        if (c->kind == CONF_ABSTRACT || c->kind == CONF_PACK) return true;
    }
    return false;
}

static bool expr_uses_generics(const TtExpr *e);
static bool stmt_uses_generics(const TtStmt *s);

static bool stmts_use_generics(TtStmt *const *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (stmt_uses_generics(items[i])) return true;
    return false;
}

static bool conf_depends(const Conf *c) {
    if (!c) return false;
    if (c->type && ty_is_dependent(c->type)) return true;
    return c->kind == CONF_ABSTRACT || c->kind == CONF_PACK;
}

static bool pat_uses_generics(const TtPat *p) {
    if (!p) return false;
    if ((p->ty && ty_is_dependent(p->ty)) || (p->cast && ty_is_dependent(p->cast))) return true;
    for (uint32_t i = 0; i < p->sub_count; i++)
        if (pat_uses_generics(p->subs[i])) return true;
    return expr_uses_generics(p->match);
}

static bool conds_use_generics(const TtCond *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (pat_uses_generics(conds[i].pat) || expr_uses_generics(conds[i].expr)) return true;
    return false;
}

static bool clauses_use_generics(const TtClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const TtClause *c = &clauses[i];
        for (uint32_t j = 0; j < c->pat_count; j++) {
            if (pat_uses_generics(c->pats[j])) return true;
            if (c->wheres && expr_uses_generics(c->wheres[j])) return true;
        }
        if (stmts_use_generics(c->body, c->body_count)) return true;
    }
    return false;
}

static bool ref_uses_generics(const TtRef *r) {
    return expr_uses_generics(r->base) || subs_depend(r->subs) || conf_depends(r->conf);
}

static bool expr_uses_generics(const TtExpr *e) {
    if (!e) return false;
    if (e->ty && ty_is_dependent(e->ty)) return true;
    switch (e->kind) {
    case TT_E_NONE: case TT_E_COUNT: case TT_E_PLACEHOLDER: case TT_E_AVAILABLE: case TT_E_CURRENT_ISO:
    case TT_E_IMAGE_HANDLE:
        return false;
    case TT_E_INT: case TT_E_FLOAT: case TT_E_BOOL: case TT_E_STRING: case TT_E_NIL: case TT_E_REGEX:
        return conf_depends(e->as.lit.conf) || (e->as.lit.raw && ty_is_dependent(e->as.lit.raw)) ||
               ref_uses_generics(&e->as.lit.init);
    case TT_E_ARRAY: case TT_E_DICT: case TT_E_TUPLE:
        if (ref_uses_generics(&e->as.list.init) || conf_depends(e->as.list.conf)) return true;
        for (uint32_t i = 0; i < e->as.list.count; i++)
            if (expr_uses_generics(e->as.list.items[i])) return true;
        return false;
    case TT_E_VAR: case TT_E_FUNC: case TT_E_TYPE: case TT_E_MEMBER: case TT_E_SELECTOR:
        return ref_uses_generics(&e->as.ref);
    case TT_E_SUBSCRIPT: case TT_E_CALL: case TT_E_CASE:
        if (ref_uses_generics(&e->as.call.callee) || expr_uses_generics(e->as.call.value) ||
            expr_uses_generics(e->as.call.hop.actor)) return true;
        for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
            const TtArg *a = &e->as.call.args[i];
            if (expr_uses_generics(a->expr)) return true;
            for (uint32_t j = 0; j < a->item_count; j++)
                if (expr_uses_generics(a->items[j])) return true;
        }
        return false;
    case TT_E_ELEM: return expr_uses_generics(e->as.elem.base);
    case TT_E_LOAD: return expr_uses_generics(e->as.load.place) || expr_uses_generics(e->as.load.hop.actor);
    case TT_E_ASSIGN: case TT_E_APPLY_KEYPATH:
        return expr_uses_generics(e->as.binary.lhs) || expr_uses_generics(e->as.binary.rhs);
    case TT_E_DISCARD: case TT_E_INOUT: case TT_E_OPT_SCOPE: case TT_E_OPT_BIND: case TT_E_FORCE:
    case TT_E_TRY: case TT_E_TRY_OPT: case TT_E_TRY_FORCE: case TT_E_AWAIT: case TT_E_TYPE_OF:
    case TT_E_CONSUME: case TT_E_COPY: case TT_E_NEVER: case TT_E_TYPE_VALUE:
        return expr_uses_generics(e->as.unary);
    case TT_E_TERNARY:
        return expr_uses_generics(e->as.ternary.cond) || expr_uses_generics(e->as.ternary.yes) ||
               expr_uses_generics(e->as.ternary.no);
    case TT_E_IS: case TT_E_AS_OPT: case TT_E_AS_FORCE:
        return (e->as.cast.to && ty_is_dependent(e->as.cast.to)) || expr_uses_generics(e->as.cast.expr);
    case TT_E_CONVERT:
        if (expr_uses_generics(e->as.convert.expr) || expr_uses_generics(e->as.convert.inner) ||
            expr_uses_generics(e->as.convert.inner2)) return true;
        for (uint32_t i = 0; i < e->as.convert.elem_count; i++)
            if (expr_uses_generics(e->as.convert.elems[i])) return true;
        for (uint32_t i = 0; i < e->as.convert.conf_count; i++)
            if (conf_depends(e->as.convert.confs[i])) return true;
        return false;
    case TT_E_STMT: return stmt_uses_generics(e->as.stmt);
    case TT_E_LET: return expr_uses_generics(e->as.open.value) || expr_uses_generics(e->as.open.body);
    case TT_E_DEFAULT_ARG: return subs_depend(e->as.default_arg.subs);
    case TT_E_BUILTIN:
        if (subs_depend(e->as.builtin.subs)) return true;
        for (uint32_t i = 0; i < e->as.builtin.arg_count; i++)
            if (expr_uses_generics(e->as.builtin.args[i])) return true;
        return false;
    default: return true;
    }
}

static bool stmt_uses_generics(const TtStmt *s) {
    if (!s) return false;
    switch (s->kind) {
    case TT_S_NONE: case TT_S_COUNT: case TT_S_TYPE: case TT_S_BREAK: case TT_S_CONTINUE: case TT_S_FALLTHROUGH:
        return false;
    case TT_S_EXPR: case TT_S_RETURN: case TT_S_THROW: case TT_S_YIELD_VALUE: case TT_S_YIELD: case TT_S_DISCARD:
        return expr_uses_generics(s->as.expr);
    case TT_S_LET_VAR: case TT_S_ASYNC_LET:
        return pat_uses_generics(s->as.let_var.pat) || expr_uses_generics(s->as.let_var.init);
    case TT_S_DEFER: case TT_S_BLOCK:
        return stmts_use_generics(s->as.block.items, s->as.block.count);
    case TT_S_IF: case TT_S_GUARD:
        return conds_use_generics(s->as.if_.conds, s->as.if_.cond_count) ||
               stmts_use_generics(s->as.if_.then_items, s->as.if_.then_count) ||
               stmts_use_generics(s->as.if_.else_items, s->as.if_.else_count);
    case TT_S_WHILE: case TT_S_REPEAT:
        return conds_use_generics(s->as.loop.conds, s->as.loop.cond_count) ||
               stmts_use_generics(s->as.loop.items, s->as.loop.count);
    case TT_S_FOR_IN:
        /* The iterator and its witness can depend on the outer function
         * even when every value used in the loop body is concrete. */
        return s->as.for_in.is_async || !s->as.for_in.next || pat_uses_generics(s->as.for_in.pat) ||
               expr_uses_generics(s->as.for_in.make_iterator) || expr_uses_generics(s->as.for_in.next) ||
               expr_uses_generics(s->as.for_in.where) || stmts_use_generics(s->as.for_in.items, s->as.for_in.count);
    case TT_S_DO:
        return (s->as.do_.thrown && ty_is_dependent(s->as.do_.thrown)) ||
               stmts_use_generics(s->as.do_.items, s->as.do_.count) ||
               clauses_use_generics(s->as.do_.catches, s->as.do_.catch_count);
    case TT_S_SWITCH:
        return expr_uses_generics(s->as.switch_.subject) ||
               clauses_use_generics(s->as.switch_.clauses, s->as.switch_.clause_count);
    default: return true;
    }
}

bool lw_closure_uses_generics(const TtBody *c) {
    return !c || (c->type && ty_is_dependent(c->type)) || (c->iso.actor && ty_is_dependent(c->iso.actor)) ||
           stmts_use_generics(c->stmts, c->stmt_count);
}

/* ---- The CLOSURE node and the local function ---- */

/* A body whose own generic parameters are those of the function around it. */
static LwCallee callee_of(LwFn *f, IrFunc *func) {
    const GenSig *generics = func->sig->generics;
    return (LwCallee){.func = irb_func_ref(&f->b, func), .sig = func->sig,
                      .subs = generics ? ty_substs_identity(f->cx, generics) : NULL};
}

LwVal lw_closure(LwFn *f, const TtBody *c, TlPattern pattern) {
    const LwVal none = lw_plain(NULL);
    if (!ty_is(c->type, TY_FUNC) || !ty_known(c->type)) { unknown(f, "the type of a closure is not known"); return none; }
    pattern = lw_pattern_here(f, pattern);
    const Ty *to = tl_lower(f->cx, c->type, pattern);
    if (f->heap_closure && ty_is(to, TY_LFUNC) && to->as.lfunc->noescape && to->as.lfunc->rep == IR_REP_THICK) {
        IrSig esc = *to->as.lfunc;
        esc.noescape = false;
        to = ty_lfunc(f->cx, ir_sig(f->cx, &esc));
    }
    const Substs *subs;
    c = lw_closure_in_round(f, c, &subs);
    if (!c) return none;
    const bool is_local = c->decl && dcl_is_local_func(c->decl);
    IrFunc *func = made_func(f, c, body_sig(f, c, pattern), is_local ? tl_exact() : pattern);
    if (!func) return none;
    const IrSig *sig = subs ? ir_sig_subst(f->cx, func->sig, subs, f->sig) : func->sig;
    if (!sig) { unknown(f, "the signature of a closure is not known"); return none; }
    LwVal *captures = capture_values(f, c, sig);
    if (!captures) return none;
    IrValue *isolation = NULL;
    if (c->type->as.func.iso == TY_ISO_ERASED) {
        const Dcl *proto = dcl_known(f->cx, DCL_K_ACTOR);
        if (!proto) { unknown(f, "the protocol of actors is not known"); return none; }
        const Ty *any = ty_optional(f->cx, ty_exist(f->cx, &proto, 1, NULL, true, NULL, 0));
        const IrSlotTy slot = {.ty = lw_type(f, any), .conv = IR_IN_GUARANTEED};
        LwVal actor;
        if (!isolation_value(f, c, captures, slot.ty, &actor)) return none;
        isolation = capture_operand(f, actor, &slot, true);     /* never taken over: the closure copies it */
        if (!isolation) return none;
    }
    LwCallee callee = callee_of(f, func);
    if (subs) callee.subs = subs;
    return lw_partial(f, &callee, isolation, captures, c->capture_count, to);
}

bool lw_expr_closure(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    *out = lw_closure(f, e->as.closure, want.pattern);
    if (!out->v) return false;
    const Ty *to = tl_lower(f->cx, e->ty, lw_pattern_here(f, want.pattern));
    if (f->heap_closure && ty_is(to, TY_LFUNC) && to->as.lfunc->noescape && to->as.lfunc->rep == IR_REP_THICK) {
        IrSig esc = *to->as.lfunc;
        esc.noescape = false;
        to = ty_lfunc(f->cx, ir_sig(f->cx, &esc));
    }
    *out = lw_to_lowered(f, *out, to);
    return out->v != NULL;
}

/* A local function is no value: whoever calls it passes the captures along. */
bool lw_stmt_func(LwFn *f, const TtStmt *s) {
    const TtBody *c = s->as.func;
    return made_func(f, c, tl_sig_of_body(f->cx, c), tl_exact()) != NULL;
}
