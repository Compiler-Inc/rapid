/*
 * own_use.c: what one use may ask of a value that is only lent, that cannot escape or that cannot be copied.
 *
 * A parameter that is `borrowing` is never copied without the word `copy`, even if its type could be: a use that wants
 * the value for itself is an error. Which uses do is a fact about each kind of node, measured on the stock compiler and
 * written down in the table of `look_below`. A use that the table does not name is refused as unknown: neither an error of
 * the program nor silently copied.
 *
 * Values that cannot escape are allowed where they plainly outlive nothing: read from a `let` or a parameter and kept in
 * a `let`. Whatever needs their lifetimes followed is refused.
 */
#include "own.h"
#include "dcl_in.h"
#include "tl.h"
#include "tt_priv.h"
#include "ty_say.h"

#include <string.h>

#define SV(s) (int)(s).len, (s).ptr

typedef enum Use { LOOKS, TAKES, UNSURE } Use;

typedef struct LocalOwner {
    const Dcl *var;
    const struct LocalOwner *next;
} LocalOwner;

typedef struct Origins {
    bool local;
    bool unknown;
    bool has_self;
    uint64_t params;            /* bitmask of parameter indices in the current body */
    LocalOwner locals;          /* first owner inline, immutable tail shared by copies */
} Origins;

typedef struct TargetDep {
    bool is_self;
    uint32_t param_index;
    bool allow_self;
    bool immortal;
    uint64_t allow_params;
} TargetDep;

typedef struct BodyLife {
    const TtBody *body;
    bool has_result_dep;
    bool result_invalid;
    bool result_immortal;
    bool result_allow_self;
    bool result_allow_any;
    uint64_t result_allow_params;
    TargetDep targets[8];
    uint32_t target_count;
} BodyLife;

typedef struct OwnerUndo { const Dcl *var; void *prev; const Dcl *dep; void *site; } OwnerUndo;

typedef struct Uses {
    OneCx *cx;
    const GenSig *sig;          /* of the body that is walked */
    const Dcl *scope;           /* the declaration of that body, for the names of its parameters */
    const Dcl *dying;           /* self of a noncopyable deinit */
    TtMap lent;                 /* borrowing parameters whose type can be copied, to themselves; NULL after an error */
    TtMap judged;               /* VAR nodes that the node around them has judged */
    TtMap borrow_unwrap;        /* TT_E_FORCE / TT_E_OPT_BIND nodes judged as borrowed by a call (1 = non-trivial, 2 = explicit borrow) */
    TtMap owners;               /* storage that a live value which cannot escape depends on: its first such use */
    ONE_VEC(OwnerUndo) owner_undo; /* undo log so `owners` entries expire at the end of their block/branch */
    TtMap var_origins;          /* local binding Dcl -> Origins* */
    TtMap consumed;             /* variables that a `consume` names */
    TtMap local_funcs;          /* local function to its body */
    ONE_VEC(const Dcl *) outer; /* scopes around local functions */
    ONE_VEC(BodyLife) lives;    /* lifetime contracts for active bodies */
} Uses;

static void record_owner_dep(Uses *u, const Dcl *var, void *site, const Dcl *dep) {
    void **slot = tt_map_at(&u->owners, var);
    *ONE_PUSH(u->cx->arena, &u->owner_undo) = (OwnerUndo){.var = var, .prev = *slot, .dep = dep, .site = site};
    *slot = site;
}

static void restore_owners(Uses *u, uint32_t mark) {
    while (u->owner_undo.count > mark) {
        const OwnerUndo undo = u->owner_undo.items[--u->owner_undo.count];
        *tt_map_at(&u->owners, undo.var) = undo.prev;
    }
}

static bool is_kept_back(const Uses *u, const Ty *t) { return own_can(u->cx, t, DCL_K_ESCAPABLE, u->sig) == TY_NO; }
static bool is_single(const Uses *u, const Ty *t) { return own_can(u->cx, t, DCL_K_COPYABLE, u->sig) == TY_NO; }

/* ---- Lent parameters ---- */

static const TtExpr *core(const TtExpr *e) {
    for (;;) {
        if (!e) return NULL;
        if (e->kind == TT_E_LOAD) e = e->as.load.place;
        else if (e->kind == TT_E_TRY || e->kind == TT_E_AWAIT) e = e->as.unary;
        else if (e->kind == TT_E_CONVERT && e->as.convert.how == TT_C_UPCAST) e = e->as.convert.expr;
        else return e;
    }
}

static const Dcl *lent_variable(const Uses *u, const TtExpr *e) {
    return e && e->kind == TT_E_VAR && u->lent.count ? tt_map_get(&u->lent, e->as.ref.decl) : NULL;
}

/* A deinitializer can take a field of its value, but never the whole value. */
static bool is_dying(const Uses *u, const TtExpr *e) {
    return u->dying && e && e->kind == TT_E_VAR && e->as.ref.decl == u->dying;
}

/* One message for a parameter, however often it is taken. */
static void taken(Uses *u, const Dcl *param) {
    own_error(u->cx, param->loc, sil_movechecking_guaranteed_value_consumed, SV(param->name));
    *tt_map_at(&u->lent, param) = NULL;
}

static void judge(Uses *u, const TtExpr *e, Use use) {
    e = core(e);
    if (is_dying(u, e) && use == TAKES) {
        own_error_plain(u->cx, e->loc, consume_self_in_deinit);
        return;
    }
    const Dcl *param = lent_variable(u, e);
    if (!param) return;
    *tt_map_at(&u->judged, e) = (void *)(uintptr_t)e;
    if (use == TAKES) taken(u, param);
    else if (use == UNSURE)
        one_refuse(u->cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_OWNERSHIP, e->loc,
                   "it is not known whether this use copies the borrowed parameter '%.*s'", SV(param->name));
}

static void judge_items(Uses *u, TtExpr *const *items, uint32_t count, Use use) {
    for (uint32_t i = 0; i < count; i++) judge(u, items[i], use);
}

static void mark_borrow_unwrap(Uses *u, const TtExpr *e, bool explicit_borrow) {
    e = core(e);
    if (!e || (e->kind != TT_E_FORCE && e->kind != TT_E_OPT_BIND)) return;
    const uintptr_t tag = explicit_borrow ? 2u : 1u;
    void **slot = tt_map_at(&u->borrow_unwrap, e);
    if ((uintptr_t)*slot < tag) *slot = (void *)tag;
}

static bool param_is_explicit_borrow(const TtExpr *call, uint32_t number) {
    const Ty *t = call->as.call.func_type;
    if (!ty_is(t, TY_FUNC) || number >= t->as.func.param_count) return false;
    const TyOwn own = t->as.func.params[number].own;
    return own == TY_OWN_BORROWING || own == TY_OWN_SHARED;
}

/* An init keeps what it is given unless the parameter says otherwise, is a copyable trivial type,
 * or is a non-escaping function value (which cannot escape the initializer). */
static bool init_param_is_borrowed(const Uses *u, const Dcl *callee, uint32_t number) {
    if (!callee || callee->kind != DCL_INIT) return false;
    const Ty *declared = dcl_type(u->cx, callee);
    const GenSig *sig = NULL;
    if (!ty_is(declared, TY_FUNC) || number >= declared->as.func.param_count) return false;
    const TyParam *p = &declared->as.func.params[number];
    if (!p->type || p->variadic || ty_is(p->type, TY_TUPLE)) return false;
    if (ty_is(p->type, TY_FUNC) && !p->type->as.func.escaping) return true;
    if (!dcl_sig(u->cx, callee, &sig)) return false;
    return own_can(u->cx, p->type, DCL_K_COPYABLE, sig) == TY_YES && tl_class(u->cx, p->type, sig).trivial;
}

static Use use_of_param(const Uses *u, const TtExpr *call, uint32_t number) {
    const Ty *t = call->as.call.func_type;
    const Dcl *callee = call->as.call.callee.decl;
    if (!ty_is(t, TY_FUNC) || number >= t->as.func.param_count) return UNSURE;
    switch (t->as.func.params[number].own) {
    case TY_OWN_CONSUMING: return TAKES;
    case TY_OWN_BORROWING: case TY_OWN_SHARED: case TY_OWN_INOUT: return LOOKS;
    default: return callee && callee->kind == DCL_INIT && !init_param_is_borrowed(u, callee, number) ? TAKES : LOOKS;
    }
}

/* Stock lets a borrowed value become the payload of an Optional, and copies what an index of its own memory needs. */
static Use use_in(const Uses *u, const TtExpr *call, uint32_t number, const TtExpr *arg) {
    if (call->kind == TT_E_CASE) {
        if (is_single(u, arg->ty)) return TAKES;
        return dcl_is_known(u->cx, ty_decl(call->ty), DCL_K_OPTIONAL) ? LOOKS : UNSURE;
    }
    if (call->kind == TT_E_SUBSCRIPT) return tl_class(u->cx, arg->ty, u->sig).trivial ? LOOKS : UNSURE;
    return use_of_param(u, call, number);
}

static void look_at_call(Uses *u, const TtExpr *e) {
    const TtCall *c = &e->as.call;
    const bool takes_self = c->callee.decl && (c->callee.decl->flags & DCL_F_CONSUMING);
    if (!takes_self && e->kind == TT_E_CALL) mark_borrow_unwrap(u, c->callee.base, false);
    judge(u, c->callee.base, takes_self ? TAKES : LOOKS);
    judge(u, c->value, LOOKS);
    for (uint32_t i = 0, at = 0; i < c->arg_count; i++) {
        const TtArg *a = &c->args[i];
        if (a->kind == TT_ARG_PACK) {
            for (uint32_t k = 0; k < a->item_count; k++, at++) {
                const Use use = use_in(u, e, at, a->items[k]);
                if (use == LOOKS && e->kind == TT_E_CALL)
                    mark_borrow_unwrap(u, a->items[k], param_is_explicit_borrow(e, at));
                judge(u, a->items[k], use);
            }
        } else {
            const Use use = use_in(u, e, at, a->expr);
            if (use == LOOKS && e->kind == TT_E_CALL)
                mark_borrow_unwrap(u, a->expr, param_is_explicit_borrow(e, at));
            judge(u, a->expr, use);
            at++;
        }
    }
}

static const BodyLife *current_life(const Uses *u);
static const Dcl *lhs_root_var(const TtExpr *e, bool through_accessors);

/* In an initializer of a ~Escapable type whose lifetime borrows an addressable copyable parameter, storing that
 * parameter into `self` matches the stock compiler's indirect load without requiring explicit `copy`. */
static bool is_addressable_borrow_store(Uses *u, const TtExpr *assign) {
    const TtExpr *rhs = core(assign->as.binary.rhs);
    const Dcl *param = lent_variable(u, rhs);
    const BodyLife *life = current_life(u);
    const TtBody *b = life ? life->body : NULL;
    if (!param || !b || !b->decl || b->decl->kind != DCL_INIT || !ty_is(b->type, TY_FUNC)) return false;
    if (!is_kept_back(u, b->type->as.func.result)) return false;
    const Dcl *root = lhs_root_var(assign->as.binary.lhs, false);
    if (!root || !b->has_self || !b->param_count || root != b->params[b->param_count - 1u]) return false;
    const uint32_t n = b->param_count - 1u;
    uint32_t pi = 0;
    while (pi < n && b->params[pi] != param) pi++;
    if (pi >= n || pi >= 64 || !(life->result_allow_params & (1ULL << pi))) return false;
    const Ty *ty = dcl_type(u->cx, param);
    if (!ty_known(ty) || own_can(u->cx, ty, DCL_K_COPYABLE, b->sig) != TY_YES) return false;
    const TlInfo *info = tl_info(u->cx, tl_lower(u->cx, ty, (TlPattern){NULL, b->sig, false}), b->sig);
    return info && info->is.known && info->addressable;
}

/* Whether a node wants each of its operands for itself. */
static void look_below(Uses *u, const TtExpr *e) {
    switch (e->kind) {
    case TT_E_CALL: case TT_E_CASE: case TT_E_SUBSCRIPT: look_at_call(u, e); break;
    case TT_E_MEMBER: judge(u, e->as.ref.base, LOOKS); break;
    case TT_E_COPY: judge(u, e->as.unary, LOOKS); break;
    case TT_E_CONSUME: judge(u, e->as.unary, TAKES); break;
    case TT_E_ELEM: judge(u, e->as.elem.base, TAKES); break;                /* the whole tuple is loaded first */
    case TT_E_ARRAY: case TT_E_DICT: case TT_E_TUPLE: judge_items(u, e->as.list.items, e->as.list.count, TAKES); break;
    case TT_E_ASSIGN: judge(u, e->as.binary.rhs, is_addressable_borrow_store(u, e) ? LOOKS : TAKES); break;
    case TT_E_CONVERT:
        if (e->as.convert.how == TT_C_WRAP && is_dying(u, core(e->as.convert.expr))) {
            own_error(u->cx, e->loc, implicit_conversion_consuming, ty_say(u->cx, e->ty, u->scope));
            break;
        }
        judge(u, e->as.convert.expr, e->as.convert.how == TT_C_ERASE || e->as.convert.how == TT_C_WRAP ? TAKES
                                     : e->as.convert.how == TT_C_ARRAY_TO_PTR ? LOOKS : UNSURE);
        break;
    case TT_E_IS: case TT_E_AS_OPT: case TT_E_AS_FORCE: judge(u, e->as.cast.expr, TAKES); break;
    case TT_E_FORCE: case TT_E_OPT_BIND: {
        const uintptr_t tag = (uintptr_t)tt_map_get(&u->borrow_unwrap, e);
        const bool chain_ok = e->kind == TT_E_FORCE || !core(e->as.unary) || core(e->as.unary)->kind != TT_E_OPT_BIND;
        const bool can_borrow = tag && chain_ok && (tag == 2u || is_single(u, e->ty) || !tl_class(u->cx, e->ty, u->sig).trivial);
        if (can_borrow) {
            mark_borrow_unwrap(u, e->as.unary, tag == 2u);
            judge(u, e->as.unary, LOOKS);
        } else {
            judge(u, e->as.unary, TAKES);
        }
        break;
    }
    case TT_E_APPLY_KEYPATH: judge(u, e->as.binary.lhs, TAKES); break;
    case TT_E_TERNARY:
        judge(u, e->as.ternary.yes, TAKES);
        judge(u, e->as.ternary.no, TAKES);
        break;
    case TT_E_TYPE_OF: case TT_E_DISCARD: judge(u, e->as.unary, LOOKS); break;
    case TT_E_FUNC: judge(u, e->as.ref.base, LOOKS); break;
    case TT_E_OPEN: judge(u, e->as.open.value, LOOKS); break;
    case TT_E_CLOSURE:
        for (uint32_t i = 0; i < e->as.closure->capture_count; i++) judge(u, e->as.closure->captures[i].init, TAKES);
        break;
    default: break;
    }
}

/* ---- Values that cannot escape ---- */

static void not_followed(Uses *u, SrcLoc loc, const char *what) {
    one_refuse(u->cx, ONE_CHECK, ONE_WHY_UNSUPPORTED, ONE_CAP_OWNERSHIP, loc,
               "%s: the lifetime of a value that cannot escape is not followed yet", what);
}

static bool is_lt_attr(StrView name) {
    return sv_eq_cstr(name, "@_lifetime") || sv_eq_cstr(name, "@lifetime");
}

static StrView lt_next(StrView *s) {
    while (s->len && (s->ptr[0] == ' ' || s->ptr[0] == '\t' || s->ptr[0] == '\n' || s->ptr[0] == '\r')) { s->ptr++; s->len--; }
    if (!s->len) return sv_empty();
    if (s->ptr[0] == ',' || s->ptr[0] == ':' || s->ptr[0] == '&') {
        StrView t = sv_make(s->ptr, 1);
        s->ptr++; s->len--;
        return t;
    }
    if (s->ptr[0] == '`') {
        s->ptr++; s->len--;
        uint32_t n = 0;
        while (n < s->len && s->ptr[n] != '`') n++;
        StrView t = sv_make(s->ptr, n);
        s->ptr += n + (n < s->len ? 1u : 0u);
        s->len -= n + (n < s->len ? 1u : 0u);
        return t;
    }
    uint32_t n = 0;
    while (n < s->len && !strchr(" \t\n\r(),:&`", s->ptr[n])) n++;
    if (!n) { s->ptr++; s->len--; return lt_next(s); }
    StrView t = sv_make(s->ptr, n);
    s->ptr += n; s->len -= n;
    return t;
}

static bool find_body_param(const TtBody *b, StrView name, uint32_t *out) {
    const uint32_t n = b->has_self && b->param_count ? b->param_count - 1u : b->param_count;
    const AstParam *written = NULL;
    uint32_t wcount = 0;
    const Dcl *entity = b->decl && b->decl->kind == DCL_ACCESSOR ? b->decl->parent : b->decl;
    if (entity && !dcl_param_list(entity, &written, &wcount)) written = NULL, wcount = 0;
    for (uint32_t i = 0; i < n; i++) {
        if ((b->params[i] && sv_eq(b->params[i]->name, name)) || (written && i < wcount && sv_eq(written[i].name.name, name))) {
            *out = i;
            return true;
        }
    }
    return false;
}

static void read_body_lt_attrs(const TtBody *b, const AstAttrList *attrs, BodyLife *life) {
    for (uint32_t i = 0; attrs && i < attrs->count; i++) {
        const AstAttr *a = &attrs->items[i];
        if (!is_lt_attr(a->name)) continue;
        StrView s = a->raw_args;
        while (s.len && (s.ptr[0] == ' ' || s.ptr[0] == '\t' || s.ptr[0] == '\n' || s.ptr[0] == '\r')) { s.ptr++; s.len--; }
        if (s.len && s.ptr[0] == '(') { s.ptr++; s.len--; }
        while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\n' || s.ptr[s.len - 1] == '\r')) s.len--;
        if (s.len && s.ptr[s.len - 1] == ')') s.len--;

        bool has_target = false;
        StrView target = sv_empty();
        StrView probe = s;
        StrView first = lt_next(&probe), second = lt_next(&probe);
        if (first.len && sv_eq_cstr(second, ":")) { has_target = true; target = first; s = probe; }

        bool immortal = false, allow_self = false, allow_any = false, invalid = false;
        uint64_t allow_params = 0;
        while (s.len) {
            StrView tok = lt_next(&s);
            if (!tok.len) break;
            if (sv_eq_cstr(tok, ",")) continue;
            StrView name = sv_empty();
            if (sv_eq_cstr(tok, "&")) {
                name = lt_next(&s);
            } else if (sv_eq_cstr(tok, "immortal")) {
                immortal = true;
                continue;
            } else if (sv_eq_cstr(tok, "borrow") || sv_eq_cstr(tok, "copy")) {
                StrView peek = s, after = lt_next(&peek);
                if (after.len && !sv_eq_cstr(after, ",")) { name = after; s = peek; }
                else name = tok;
            } else {
                name = tok;
            }
            if (sv_eq_cstr(name, "self")) {
                allow_self = true;
            } else {
                uint32_t pi = 0;
                if (find_body_param(b, name, &pi)) {
                    if (pi < 64) allow_params |= 1ULL << pi;
                    else allow_any = true;
                } else {
                    invalid = true;
                }
            }
        }
        if (!has_target) {
            life->has_result_dep = true;
            life->result_invalid |= invalid;
            life->result_immortal |= immortal;
            life->result_allow_self |= allow_self;
            life->result_allow_any |= allow_any;
            life->result_allow_params |= allow_params;
        } else if (life->target_count < 8) {
            TargetDep td = {.allow_self = allow_self, .immortal = immortal, .allow_params = allow_params};
            if (sv_eq_cstr(target, "self")) {
                td.is_self = true;
                life->targets[life->target_count++] = td;
            } else if (find_body_param(b, target, &td.param_index)) {
                life->targets[life->target_count++] = td;
            }
        }
    }
}

static BodyLife body_life_of(Uses *u, const TtBody *b) {
    BodyLife life = {.body = b};
    if (!b || !b->decl) return life;
    const AstAttrList *own = b->decl->acc_ast ? &b->decl->acc_ast->attrs : (b->decl->ast ? &b->decl->ast->attrs : NULL);
    read_body_lt_attrs(b, own, &life);
    if (!life.has_result_dep && b->decl->kind == DCL_ACCESSOR && b->decl->parent && b->decl->parent->ast)
        read_body_lt_attrs(b, &b->decl->parent->ast->attrs, &life);
    if (!life.has_result_dep) {
        const uint32_t n = b->has_self && b->param_count ? b->param_count - 1u : b->param_count;
        if (b->decl->kind == DCL_INIT) {
            if (b->decl->flags & DCL_F_IMPLICIT) {
                life.result_allow_any = true;
            } else if (n == 1) {
                life.result_allow_params = 1ULL;
            }
        } else if (b->has_self) {
            life.result_allow_self = true;
        } else if (n > 0) {
            bool any_ne = false;
            for (uint32_t i = 0; i < n && i < 64; i++) {
                if (b->params[i] && is_kept_back(u, dcl_type(u->cx, b->params[i]))) {
                    life.result_allow_params |= 1ULL << i;
                    any_ne = true;
                }
            }
            if (!any_ne && n == 1) life.result_allow_params = 1ULL;
        }
    }
    return life;
}

static const BodyLife *current_life(const Uses *u) {
    return u->lives.count ? &u->lives.items[u->lives.count - 1u] : NULL;
}

/* Both alternatives of a branch and every lifetime source of a call
 * must stay live. Never extend the list stored in an earlier binding. */
static LocalOwner join_locals(Uses *u, LocalOwner a, LocalOwner b) {
    if (!a.var) return b;
    if (!b.var || (a.var == b.var && a.next == b.next)) return a;
    if (!a.next && b.next) return join_locals(u, b, a);
    for (const LocalOwner *p = &b; p; p = p->next) {
        const LocalOwner *q = &a;
        while (q && q->var != p->var) q = q->next;
        if (q) continue;
        LocalOwner *tail = ONE_NEW(u->cx->arena, LocalOwner);
        *tail = a;
        a = (LocalOwner){.var = p->var, .next = tail};
    }
    return a;
}

static Origins join_origins(Uses *u, Origins a, Origins b) {
    return (Origins){
        .local = a.local || b.local,
        .unknown = a.unknown || b.unknown,
        .has_self = a.has_self || b.has_self,
        .params = a.params | b.params,
        .locals = join_locals(u, a.locals, b.locals),
    };
}

static Origins expr_origins(Uses *u, const TtExpr *e);

static bool callee_lt_sources(OneCx *cx, const Dcl *callee, bool *is_immortal, bool *uses_self, uint64_t *uses_params) {
    if (!callee) return false;
    const AstAttrList *attrs = callee->acc_ast ? &callee->acc_ast->attrs : (callee->ast ? &callee->ast->attrs : NULL);
    if (!attrs && callee->kind == DCL_ACCESSOR && callee->parent && callee->parent->ast) attrs = &callee->parent->ast->attrs;
    bool found = false;
    *is_immortal = false;
    *uses_self = false;
    *uses_params = 0;
    const Dcl *entity = callee->kind == DCL_ACCESSOR ? callee->parent : callee;
    const AstParam *written = NULL;
    uint32_t wcount = 0;
    const DclParam *params = NULL;
    uint32_t pcount = 0;
    if (entity) {
        if (!dcl_param_list(entity, &written, &wcount)) written = NULL, wcount = 0;
        if (!dcl_params(cx, entity, &params, &pcount)) params = NULL, pcount = 0;
    }
    for (uint32_t i = 0; attrs && i < attrs->count; i++) {
        const AstAttr *a = &attrs->items[i];
        if (!is_lt_attr(a->name)) continue;
        StrView s = a->raw_args;
        while (s.len && (s.ptr[0] == ' ' || s.ptr[0] == '\t' || s.ptr[0] == '\n' || s.ptr[0] == '\r')) { s.ptr++; s.len--; }
        if (s.len && s.ptr[0] == '(') { s.ptr++; s.len--; }
        while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\n' || s.ptr[s.len - 1] == '\r')) s.len--;
        if (s.len && s.ptr[s.len - 1] == ')') s.len--;
        StrView probe = s, first = lt_next(&probe), second = lt_next(&probe);
        if (first.len && sv_eq_cstr(second, ":")) continue; /* target param dep, not result */
        found = true;
        while (s.len) {
            StrView tok = lt_next(&s);
            if (!tok.len) break;
            if (sv_eq_cstr(tok, ",")) continue;
            StrView name = sv_empty();
            if (sv_eq_cstr(tok, "&")) name = lt_next(&s);
            else if (sv_eq_cstr(tok, "immortal")) { *is_immortal = true; continue; }
            else if (sv_eq_cstr(tok, "borrow") || sv_eq_cstr(tok, "copy")) {
                StrView peek = s, after = lt_next(&peek);
                if (after.len && !sv_eq_cstr(after, ",")) { name = after; s = peek; }
                else name = tok;
            } else name = tok;
            if (sv_eq_cstr(name, "self")) *uses_self = true;
            else {
                for (uint32_t k = 0; k < wcount && k < 64; k++)
                    if (sv_eq(written[k].name.name, name)) *uses_params |= 1ULL << k;
                for (uint32_t k = 0; k < pcount && k < 64; k++)
                    if (sv_eq(params[k].name, name)) *uses_params |= 1ULL << k;
            }
        }
    }
    return found;
}

static Origins arg_origins(Uses *u, const TtArg *a) {
    if (a->kind == TT_ARG_PACK) {
        Origins o = {0};
        for (uint32_t k = 0; k < a->item_count; k++) o = join_origins(u, o, expr_origins(u, a->items[k]));
        return o;
    }
    return a->expr ? expr_origins(u, a->expr) : (Origins){0};
}

static Origins call_origins(Uses *u, const TtExpr *e) {
    const TtCall *c = &e->as.call;
    const Dcl *callee = c->callee.decl;
    bool is_immortal = false, uses_self = false;
    uint64_t uses_params = 0;
    if (callee && callee_lt_sources(u->cx, callee, &is_immortal, &uses_self, &uses_params)) {
        if (is_immortal) return (Origins){0};
        Origins o = {0};
        if (uses_self && c->callee.base && !ty_is(c->callee.base->ty, TY_METATYPE))
            o = join_origins(u, o, expr_origins(u, c->callee.base));
        for (uint32_t i = 0; i < c->arg_count && i < 64; i++)
            if (uses_params & (1ULL << i)) o = join_origins(u, o, arg_origins(u, &c->args[i]));
        return o;
    }
    /* Imported unsafe/empty initializers (e.g. Span(), RawSpan(_unsafeBytes:)) are immortal unless given a ~Escapable arg. */
    if (callee && callee->kind == DCL_INIT && callee->image) {
        Origins o = {0};
        for (uint32_t i = 0; i < c->arg_count; i++) {
            const TtArg *a = &c->args[i];
            if (a->kind != TT_ARG_PACK && a->expr && is_kept_back(u, a->expr->ty))
                o = join_origins(u, o, expr_origins(u, a->expr));
        }
        return o;
    }
    Origins o = {0};
    bool has_base = c->callee.base && !ty_is(c->callee.base->ty, TY_METATYPE);
    if (has_base) o = join_origins(u, o, expr_origins(u, c->callee.base));
    bool any_ne_arg = false;
    for (uint32_t i = 0; i < c->arg_count; i++) {
        const TtArg *a = &c->args[i];
        if (a->kind != TT_ARG_PACK && a->expr && is_kept_back(u, a->expr->ty)) {
            o = join_origins(u, o, expr_origins(u, a->expr));
            any_ne_arg = true;
        }
    }
    if (!has_base && !any_ne_arg) {
        if (callee && !is_kept_back(u, e->ty)) return (Origins){.local = true};
        if (c->arg_count > 0) {
            for (uint32_t i = 0; i < c->arg_count; i++) o = join_origins(u, o, arg_origins(u, &c->args[i]));
        }
    }
    return o;
}

static Origins stmt_origins(Uses *u, const TtStmt *s, bool *found) {
    Origins out = {0};
    if (!s) return out;
    switch (s->kind) {
    case TT_S_YIELD_VALUE:
        *found = true;
        return expr_origins(u, s->as.expr);
    case TT_S_BLOCK:
        for (uint32_t i = 0; i < s->as.block.count; i++)
            out = join_origins(u, out, stmt_origins(u, s->as.block.items[i], found));
        return out;
    case TT_S_IF:
        for (uint32_t i = 0; i < s->as.if_.then_count; i++)
            out = join_origins(u, out, stmt_origins(u, s->as.if_.then_items[i], found));
        for (uint32_t i = 0; i < s->as.if_.else_count; i++)
            out = join_origins(u, out, stmt_origins(u, s->as.if_.else_items[i], found));
        return out;
    case TT_S_SWITCH:
        for (uint32_t i = 0; i < s->as.switch_.clause_count; i++) {
            const TtClause *c = &s->as.switch_.clauses[i];
            for (uint32_t j = 0; j < c->body_count; j++)
                out = join_origins(u, out, stmt_origins(u, c->body[j], found));
        }
        return out;
    case TT_S_DO:
        for (uint32_t i = 0; i < s->as.do_.count; i++)
            out = join_origins(u, out, stmt_origins(u, s->as.do_.items[i], found));
        for (uint32_t i = 0; i < s->as.do_.catch_count; i++) {
            const TtClause *c = &s->as.do_.catches[i];
            for (uint32_t j = 0; j < c->body_count; j++)
                out = join_origins(u, out, stmt_origins(u, c->body[j], found));
        }
        return out;
    default:
        return out;
    }
}

static Origins expr_origins(Uses *u, const TtExpr *e) {
    e = core(e);
    if (!e) return (Origins){.unknown = true};
    switch (e->kind) {
    case TT_E_VAR: {
        const Dcl *d = e->as.ref.decl;
        if (!d) return (Origins){.unknown = true};
        const BodyLife *life = current_life(u);
        if (life && life->body) {
            const TtBody *b = life->body;
            if (b->has_self && b->param_count && d == b->params[b->param_count - 1u])
                return (Origins){.has_self = true};
            const uint32_t n = b->has_self && b->param_count ? b->param_count - 1u : b->param_count;
            for (uint32_t i = 0; i < n; i++) {
                if (b->params[i] == d)
                    return i < 64 ? (Origins){.params = 1ULL << i} : (Origins){.unknown = true};
            }
        }
        const Origins *saved = tt_map_get(&u->var_origins, d);
        if (saved) return *saved;
        if ((d->flags & DCL_F_LET) && ((d->flags & DCL_F_STATIC) || (d->parent && d->parent->kind == DCL_MODULE)))
            return (Origins){0}; /* static/global constant is immortal */
        if (d->kind == DCL_PARAM) return (Origins){.local = true}; /* parameter of outer body */
        if (d->flags & DCL_F_LET) return (Origins){.local = true, .locals = {.var = d}};
        if (d->kind == DCL_VAR && dcl_is_in_code(d)) return (Origins){.local = true, .locals = {.var = d}};
        /* A borrow of mutable global storage is scoped to this use. Track writes
         * and consumes until the last use, and never let the borrow escape. */
        if (d->kind == DCL_VAR && d->parent && d->parent->kind == DCL_MODULE) {
            DclStorage storage;
            if (dcl_storage(u->cx, d, &storage) && storage.stored && !storage.is_ref)
                return (Origins){.local = true, .locals = {.var = d}};
        }
        return (Origins){.local = true, .unknown = true};
    }
    case TT_E_MEMBER:
        if (!e->as.ref.base || ty_is(e->as.ref.base->ty, TY_METATYPE)) return (Origins){0};
        return expr_origins(u, e->as.ref.base);
    case TT_E_SUBSCRIPT: case TT_E_CALL:
        return call_origins(u, e);
    case TT_E_TERNARY:
        return join_origins(u, expr_origins(u, e->as.ternary.yes), expr_origins(u, e->as.ternary.no));
    case TT_E_STMT: {
        bool found = false;
        const Origins o = stmt_origins(u, e->as.stmt, &found);
        return found ? o : (Origins){.unknown = true};
    }
    case TT_E_CONVERT:
        return expr_origins(u, e->as.convert.expr);
    case TT_E_FORCE: case TT_E_OPT_BIND: case TT_E_COPY: case TT_E_CONSUME:
        return expr_origins(u, e->as.unary);
    case TT_E_ARRAY: case TT_E_DICT: case TT_E_TUPLE:
        return (Origins){.local = true};
    default:
        return (Origins){.unknown = true};
    }
}

static bool origins_allowed(const Origins *o, bool allow_self, bool allow_any, uint64_t allow_params) {
    if (o->local) return false;
    if (o->has_self && !allow_self) return false;
    if (!allow_any && (o->params & ~allow_params)) return false;
    return true;
}

static bool has_unsafe_nonescapable_result(const Dcl *d) {
    if (!d || !d->ast) return false;
    for (uint32_t i = 0; i < d->ast->attrs.count; i++)
        if (sv_eq_cstr(d->ast->attrs.items[i].name, "@_unsafeNonescapableResult")) return true;
    return false;
}

static void check_return_lifetime(Uses *u, const TtExpr *expr) {
    if (!expr || !is_kept_back(u, expr->ty)) return;
    const BodyLife *life = current_life(u);
    if (!life || !life->body || !life->body->decl || life->result_invalid) return;
    if (has_unsafe_nonescapable_result(life->body->decl)) return;
    const Origins o = expr_origins(u, expr);
    if (o.local) {
        own_error_plain(u->cx, expr->loc, lifetime_value_outside_scope);
        return;
    }
    if (o.unknown) return;
    if (life->result_immortal && !o.has_self && !o.params) return;
    if (!origins_allowed(&o, life->result_allow_self, life->result_allow_any, life->result_allow_params))
        own_error_plain(u->cx, expr->loc, lifetime_value_outside_scope);
}

static const Dcl *lhs_root_var(const TtExpr *e, bool through_accessors) {
    while ((e = core(e))) {
        if (e->kind == TT_E_VAR) return e->as.ref.decl;
        if (e->kind == TT_E_MEMBER) e = e->as.ref.base;
        else if (e->kind == TT_E_ELEM) e = e->as.elem.base;
        else if (through_accessors && e->kind == TT_E_SUBSCRIPT) e = e->as.call.callee.base;
        else if (through_accessors && (e->kind == TT_E_FORCE || e->kind == TT_E_OPT_BIND)) e = e->as.unary;
        else return NULL;
    }
    return NULL;
}

static void check_assign_lifetime(Uses *u, const TtExpr *e) {
    const TtExpr *lhs = e->as.binary.lhs, *rhs = e->as.binary.rhs;
    const Dcl *root = lhs_root_var(lhs, false);
    const BodyLife *life = current_life(u);
    if (!root || !life || !life->body) {
        not_followed(u, e->loc, "a variable gets another value");
        return;
    }
    const TtBody *b = life->body;
    const bool is_self = b->has_self && b->param_count && root == b->params[b->param_count - 1u];
    /* Inside an init, assigning `self.field = rhs` initializes the ~Escapable result. */
    if (is_self && b->decl && b->decl->kind == DCL_INIT) {
        check_return_lifetime(u, rhs);
        return;
    }
    /* Check explicit @_lifetime(target: ...) for self or inout parameter. */
    for (uint32_t i = 0; i < life->target_count; i++) {
        const TargetDep *td = &life->targets[i];
        const bool match = td->is_self ? is_self : (!is_self && td->param_index < b->param_count && b->params[td->param_index] == root);
        if (!match) continue;
        const Origins o = expr_origins(u, rhs);
        if (o.local || (!o.unknown && !origins_allowed(&o, td->allow_self, false, td->allow_params)))
            own_error_plain(u->cx, rhs->loc, lifetime_value_outside_scope);
        return;
    }
    /* Without an explicit target attribute, a ~Escapable mutating `self` or `inout` parameter implicitly depends on itself. */
    if (is_self && b->decl && b->decl->kind != DCL_INIT && is_kept_back(u, dcl_type(u->cx, root))) {
        const Origins o = expr_origins(u, rhs);
        if (o.local || (!o.unknown && !origins_allowed(&o, true, false, 0))) {
            own_error_plain(u->cx, rhs->loc, lifetime_value_outside_scope);
            return;
        }
        if (!o.unknown) return;
    } else if (!is_self && ty_is(b->type, TY_FUNC) && is_kept_back(u, dcl_type(u->cx, root))) {
        const uint32_t n = b->has_self && b->param_count ? b->param_count - 1u : b->param_count;
        for (uint32_t pi = 0; pi < n && pi < b->type->as.func.param_count && pi < 64; pi++) {
            if (b->params[pi] != root || b->type->as.func.params[pi].own != TY_OWN_INOUT) continue;
            const Origins o = expr_origins(u, rhs);
            if (o.local || (!o.unknown && !origins_allowed(&o, false, false, 1ULL << pi))) {
                own_error_plain(u->cx, rhs->loc, lifetime_value_outside_scope);
                return;
            }
            if (!o.unknown) return;
            break;
        }
    }
    /* Reassigning a local var with a value depending only on parameters/immortal is always within scope. */
    if (root->kind == DCL_VAR && dcl_is_in_code(root)) {
        const Origins o = expr_origins(u, rhs);
        if (!o.unknown && !o.local) {
            Origins *copy = ONE_NEW(u->cx->arena, Origins);
            *copy = o;
            *tt_map_at(&u->var_origins, root) = copy;
            return;
        }
    }
    not_followed(u, e->loc, "a variable gets another value");
}

static void record_local_owners(Uses *u, const Origins *o, SrcLoc loc, void *site, const Dcl *dep) {
    for (const LocalOwner *p = &o->locals; p && p->var; p = p->next) {
        if (tt_map_get(&u->consumed, p->var))
            not_followed(u, loc, "a value is kept that depends on a variable that is consumed");
        record_owner_dep(u, p->var, site, dep);
    }
}

static void record_binding_owner(Uses *u, const TtStmt *s) {
    const TtExpr *init = s->as.let_var.init;
    const TtPat *pat = s->as.let_var.pat;
    if (!init || !is_kept_back(u, init->ty)) return;
    const Origins o = expr_origins(u, init);
    if (o.unknown) {
        not_followed(u, s->loc, "a value is kept that depends on something that may change or end");
        return;
    }
    const Dcl *dep = pat && pat->kind == TT_P_VAR ? pat->decl : NULL;
    record_local_owners(u, &o, s->loc, (void *)(uintptr_t)s, dep);
    if (dep) {
        Origins *saved = ONE_NEW(u->cx->arena, Origins);
        *saved = o;
        *tt_map_at(&u->var_origins, dep) = saved;
    }
}

static void look_at_binding(Uses *u, const TtStmt *s) {
    const TtPat *pat = s->as.let_var.pat;
    if (pat && pat->kind == TT_P_VAR && pat->decl && pat->decl->kind == DCL_VAR && dcl_is_in_code(pat->decl))
        own_check_local(u->cx, pat->decl);
    judge(u, s->as.let_var.init, TAKES);
}

static void look_at_captures(Uses *u, const TtBody *inside) {
    for (uint32_t i = 0; i < inside->capture_count; i++) {
        const TtCapture *c = &inside->captures[i];
        const Dcl *param = !c->init && u->lent.count ? tt_map_get(&u->lent, c->var) : NULL;
        if (param) {
            own_error(u->cx, param->loc, sil_movechecking_borrowed_parameter_captured_by_closure, SV(param->name));
            *tt_map_at(&u->lent, param) = NULL;
        }
        if (is_kept_back(u, c->type)) own_error(u->cx, c->var->loc, lifetime_variable_outside_scope, SV(c->var->name));
    }
}

/* ---- Generic arguments ---- */

/* Keep the parameter number even when a single element of a pack is the reason. */
static const Ty *first_missing(const Uses *u, const GenSig *sig, const Ty *const *types, uint32_t count,
                               uint32_t *at, const char **marker) {
    for (uint32_t i = 0; sig && i < sig->param_count && i < count; i++) {
        const Ty *t = own_missing(u->cx, u->sig, &sig->params[i], types[i], marker);
        if (!t) continue;
        *at = i;
        return t;
    }
    return NULL;
}

/* A parameter belongs to the function or to the type that it is a member of. */
static void look_at_generic(Uses *u, SrcLoc loc, const TtRef *callee) {
    uint32_t at;
    const Dcl *func = callee->decl;
    const Substs *subs = callee->subs;
    if (!func || !subs) return;
    const char *marker;
    const Ty *t = first_missing(u, subs->sig, subs->types, subs->sig->param_count, &at, &marker);
    if (!t) return;
    const Dcl *type = dcl_nominal(u->cx, func);
    const GenSig *of = NULL;
    if (type && !dcl_sig(u->cx, type, &of)) return;
    if (type && type->kind == DCL_PROTOCOL && !at) return;
    const bool owner_allows = of && at < of->param_count &&
        ((!strcmp(marker, "Copyable") && of->params[at].not_copyable) ||
         (!strcmp(marker, "Escapable") && of->params[at].not_escapable));
    const bool of_type = of && at < of->param_count && !owner_allows;
    own_error(u->cx, loc, type_does_not_conform_decl_owner, of_type ? ty_say_kind(type) : ty_say_code(func),
              of_type ? one_printf(u->cx->arena, "%.*s", SV(type->name)) : ty_say_name(u->cx, func),
              ty_say(u->cx, t, u->scope), marker);
}

static void look_at_nominal(Uses *u, SrcLoc loc, const Ty *type, bool literal) {
    uint32_t at;
    const GenSig *sig;
    if (!ty_is(type, TY_NOMINAL) || !type->as.nominal.arg_count || !dcl_sig(u->cx, type->as.nominal.decl, &sig)) return;
    const char *marker;
    const Ty *t = first_missing(u, sig, type->as.nominal.args, type->as.nominal.arg_count, &at, &marker);
    if (!t) return;
    if (literal) own_error(u->cx, loc, type_does_not_conform_decl_owner, ty_say_kind(type->as.nominal.decl),
                           one_printf(u->cx->arena, "%.*s", SV(type->as.nominal.decl->name)), ty_say(u->cx, t, u->scope), marker);
    else own_error(u->cx, loc, type_does_not_conform, ty_say(u->cx, t, u->scope), marker);
}

static void look_at_substitutions(Uses *u, const TtExpr *e) {
    switch (e->kind) {
    case TT_E_CALL: case TT_E_CASE: case TT_E_SUBSCRIPT: look_at_generic(u, e->loc, &e->as.call.callee); break;
    case TT_E_FUNC: look_at_generic(u, e->loc, &e->as.ref); break;
    case TT_E_ARRAY: case TT_E_DICT: look_at_nominal(u, e->loc, e->ty, true); break;
    case TT_E_TYPE: if (ty_is(e->ty, TY_METATYPE)) look_at_nominal(u, e->loc, e->ty->as.inner, false); break;
    default: break;
    }
}

static void look_at_whole(Uses *u, const TtExpr *e) {
    const TtExpr *cast = e->kind == TT_E_IS || e->kind == TT_E_AS_OPT || e->kind == TT_E_AS_FORCE ? e->as.cast.expr : NULL;
    if (cast && own_can(u->cx, cast->ty, DCL_K_COPYABLE, u->sig) == TY_NO) own_error_plain(u->cx, e->loc, noncopyable_cast);
    for (uint32_t i = 0; e->kind == TT_E_TUPLE && i < e->as.list.count; i++) {
        if (own_can(u->cx, e->as.list.items[i]->ty, DCL_K_COPYABLE, u->sig) != TY_NO) continue;
        own_error(u->cx, e->loc, tuple_containing_move_only_not_supported, ty_say(u->cx, e->ty, NULL));
        return;
    }
}

/* ---- The walk ---- */

static bool on_expr(void *ctx, const TtExpr *e) {
    Uses *u = ctx;
    if (u->lent.count || u->dying) {
        if (lent_variable(u, e) && !tt_map_get(&u->judged, e)) judge(u, e, UNSURE);
        look_below(u, e);
    }
    look_at_whole(u, e);
    look_at_substitutions(u, e);
    const Dcl *mut = e->kind == TT_E_ASSIGN ? lhs_root_var(e->as.binary.lhs, true)
                   : e->kind == TT_E_INOUT ? lhs_root_var(e->as.unary, true)
                   : (e->kind == TT_E_CALL || e->kind == TT_E_SUBSCRIPT) && e->as.call.callee.decl &&
                     (e->as.call.callee.decl->flags & DCL_F_MUTATING) ? lhs_root_var(e->as.call.callee.base, true)
                   : NULL;
    if (mut && !(mut->flags & DCL_F_LET) && tt_map_get(&u->owners, mut))
        not_followed(u, e->loc, "a variable is modified that another value depends on");
    if (e->kind == TT_E_CONSUME) {
        const TtExpr *what = core(e->as.unary);
        const TtStmt *kept = what->kind == TT_E_VAR ? tt_map_get(&u->owners, what->as.ref.decl) : NULL;
        if (kept) not_followed(u, e->loc, "a variable is consumed that another value depends on");
        if (what->kind == TT_E_VAR) *tt_map_at(&u->consumed, what->as.ref.decl) = (void *)(uintptr_t)e;
    } else if (e->kind == TT_E_ASSIGN && is_kept_back(u, e->as.binary.rhs->ty)) {
        check_assign_lifetime(u, e);
    } else if (e->kind == TT_E_CLOSURE && ty_is(e->ty, TY_FUNC) && e->ty->as.func.escaping) {
        look_at_captures(u, e->as.closure);
    } else if (e->kind == TT_E_FUNC) {
        const TtBody *local = tt_map_get(&u->local_funcs, e->as.ref.decl);
        if (local && ty_is(e->ty, TY_FUNC) && e->ty->as.func.escaping) look_at_captures(u, local);
    }
    return true;
}

static void record_condition_owners(Uses *u, const TtCond *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (conds[i].kind != TT_COND_PATTERN || !conds[i].pat || !conds[i].expr) continue;
        const TtPat *pat = conds[i].pat;
        if (pat->kind == TT_P_SOME && pat->sub_count == 1) pat = pat->subs[0];
        if (pat->kind != TT_P_VAR || !pat->decl || !is_kept_back(u, conds[i].expr->ty)) continue;
        const Origins o = expr_origins(u, conds[i].expr);
        if (o.unknown) continue;
        record_local_owners(u, &o, conds[i].expr->loc, (void *)(uintptr_t)conds[i].expr, NULL);
        Origins *saved = ONE_NEW(u->cx->arena, Origins);
        *saved = o;
        *tt_map_at(&u->var_origins, pat->decl) = saved;
    }
}

static void look_at_conditions(Uses *u, const TtCond *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        judge(u, conds[i].expr, conds[i].kind == TT_COND_BOOL ? LOOKS : TAKES);
}

static TtVisit make_visit(Uses *u);

typedef struct DepSearch { const Dcl *dep; bool found; } DepSearch;

static bool search_dep_expr(void *ctx, const TtExpr *e) {
    DepSearch *ds = ctx;
    if (ds->found) return false;
    if (e->kind == TT_E_VAR && e->as.ref.decl == ds->dep) { ds->found = true; return false; }
    return true;
}

static void prune_dead_owners(Uses *u, uint32_t mark, TtStmt *const *items, uint32_t from, uint32_t count) {
    if (u->owner_undo.count <= mark) return;
    const TtVisit sv = {.ctx = NULL, .expr = search_dep_expr};
    const uint32_t n = u->owner_undo.count - mark;
    OwnerUndo *kept = ONE_NEW_N(u->cx->scratch, OwnerUndo, n);
    uint32_t kcount = 0;
    /* All owners of one binding are adjacent and share its last use. */
    const Dcl *previous = NULL;
    bool live = true;
    for (uint32_t k = mark; k < u->owner_undo.count; k++) {
        OwnerUndo e = u->owner_undo.items[k];
        if (!e.dep) live = true;
        else if (e.dep != previous) {
            DepSearch ds = {.dep = e.dep, .found = false};
            TtVisit v = sv;
            v.ctx = &ds;
            for (uint32_t j = from; j < count && !ds.found; j++) tt_walk_stmt(&v, items[j]);
            live = ds.found;
        }
        previous = e.dep;
        if (live) kept[kcount++] = e;
    }
    if (kcount == n) return;
    restore_owners(u, mark);
    for (uint32_t k = 0; k < kcount; k++) record_owner_dep(u, kept[k].var, kept[k].site, kept[k].dep);
}

static void walk_stmt_list_scoped(Uses *u, const TtVisit *v, TtStmt *const *items, uint32_t count) {
    const uint32_t mark = u->owner_undo.count;
    bool has_defer = false;
    for (uint32_t i = 0; i < count; i++) {
        if (!has_defer) prune_dead_owners(u, mark, items, i, count);
        tt_walk_stmt(v, items[i]);
        if (items[i] && items[i]->kind == TT_S_DEFER) has_defer = true;
    }
    restore_owners(u, mark);
}

static void walk_cond_list(Uses *u, const TtVisit *v, const TtCond *conds, uint32_t count) {
    look_at_conditions(u, conds, count);
    for (uint32_t i = 0; i < count; i++) {
        tt_walk_pat(v, conds[i].pat);
        tt_walk_expr(v, conds[i].expr);
    }
    record_condition_owners(u, conds, count);
}

static void walk_clause_list_scoped(Uses *u, const TtVisit *v, const TtClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const TtClause *c = &clauses[i];
        const uint32_t mark = u->owner_undo.count;
        for (uint32_t j = 0; j < c->pat_count; j++) {
            tt_walk_pat(v, c->pats[j]);
            if (c->wheres) tt_walk_expr(v, c->wheres[j]);
        }
        walk_stmt_list_scoped(u, v, c->body, c->body_count);
        restore_owners(u, mark);
    }
}

static bool on_stmt(void *ctx, const TtStmt *s) {
    Uses *u = ctx;
    const TtVisit v = make_visit(u);
    switch (s->kind) {
    case TT_S_LET_VAR:
        look_at_binding(u, s);
        tt_walk_pat(&v, s->as.let_var.pat);
        tt_walk_expr(&v, s->as.let_var.init);
        record_binding_owner(u, s);
        return false;
    case TT_S_BLOCK:
        walk_stmt_list_scoped(u, &v, s->as.block.items, s->as.block.count);
        return false;
    case TT_S_EXPR: judge(u, s->as.expr, LOOKS); break;
    case TT_S_RETURN:
        judge(u, s->as.expr, TAKES);
        if (s->as.expr) tt_walk_expr(&v, s->as.expr);
        check_return_lifetime(u, s->as.expr);
        return false;
    case TT_S_THROW: case TT_S_YIELD_VALUE: judge(u, s->as.expr, TAKES); break;
    case TT_S_IF: {
        const uint32_t mark = u->owner_undo.count;
        walk_cond_list(u, &v, s->as.if_.conds, s->as.if_.cond_count);
        walk_stmt_list_scoped(u, &v, s->as.if_.then_items, s->as.if_.then_count);
        restore_owners(u, mark);
        walk_stmt_list_scoped(u, &v, s->as.if_.else_items, s->as.if_.else_count);
        return false;
    }
    case TT_S_GUARD:
        walk_cond_list(u, &v, s->as.if_.conds, s->as.if_.cond_count);
        walk_stmt_list_scoped(u, &v, s->as.if_.else_items, s->as.if_.else_count);
        return false;
    case TT_S_WHILE: case TT_S_REPEAT: {
        const uint32_t mark = u->owner_undo.count;
        walk_cond_list(u, &v, s->as.loop.conds, s->as.loop.cond_count);
        walk_stmt_list_scoped(u, &v, s->as.loop.items, s->as.loop.count);
        restore_owners(u, mark);
        return false;
    }
    case TT_S_DEFER:
        walk_stmt_list_scoped(u, &v, s->as.block.items, s->as.block.count);
        return false;
    case TT_S_FOR_IN: {
        const uint32_t mark = u->owner_undo.count;
        tt_walk_pat(&v, s->as.for_in.pat);
        tt_walk_expr(&v, s->as.for_in.make_iterator);
        tt_walk_expr(&v, s->as.for_in.next);
        tt_walk_expr(&v, s->as.for_in.where);
        walk_stmt_list_scoped(u, &v, s->as.for_in.items, s->as.for_in.count);
        restore_owners(u, mark);
        return false;
    }
    case TT_S_SWITCH:
        judge(u, s->as.switch_.subject, LOOKS);
        tt_walk_expr(&v, s->as.switch_.subject);
        walk_clause_list_scoped(u, &v, s->as.switch_.clauses, s->as.switch_.clause_count);
        return false;
    case TT_S_DO:
        walk_stmt_list_scoped(u, &v, s->as.do_.items, s->as.do_.count);
        walk_clause_list_scoped(u, &v, s->as.do_.catches, s->as.do_.catch_count);
        return false;
    case TT_S_FUNC:
        *tt_map_at(&u->local_funcs, s->as.func->decl) = s->as.func;
        if (s->as.func->decl && s->as.func->decl->kind == DCL_FUNC) own_check_local(u->cx, s->as.func->decl);
        break;
    case TT_S_TYPE: if (s->as.decl->kind != DCL_EXTENSION) own_check_local(u->cx, s->as.decl); break;
    default: break;
    }
    return true;
}

/* `a && b`: a value that is all of an autoclosure is a capture for stock, one that is only looked at there is not. */
static void look_at_autoclosure(Uses *u, const TtBody *b) {
    const TtExpr *whole = b->stmt_count == 1 && b->stmts[0]->kind == TT_S_RETURN ? core(b->stmts[0]->as.expr) : NULL;
    const Dcl *param = lent_variable(u, whole);
    if (!param) return;
    own_error(u->cx, param->loc, sil_movechecking_borrowed_parameter_captured_by_closure, SV(param->name));
    *tt_map_at(&u->lent, param) = NULL;
}

/* A closure and a function in a body are walked with it: what they capture keeps its rules there. */
static bool on_body(void *ctx, const TtBody *b) {
    Uses *u = ctx;
    if (b->refused || !ty_is(b->type, TY_FUNC)) return !b->refused;
    /* A closure copies what its type only lends it, unless `borrowing` is written at its own parameter. */
    const TyFunc *type = &b->type->as.func;
    if (b->autoclosure) look_at_autoclosure(u, b);
    if (!b->decl && b->outer && is_kept_back(u, type->result)) not_followed(u, b->loc, "a closure gives a value back");
    for (uint32_t i = 0; i < b->param_count; i++) {
        const Dcl *param = b->params[i];
        const bool is_self = b->has_self && i + 1 == b->param_count;
        if (!param || (!is_self && i >= type->param_count)) continue;
        const TyOwn own = is_self ? (b->decl && (b->decl->flags & DCL_F_BORROWING) ? TY_OWN_BORROWING : TY_OWN_DEFAULT)
                                  : type->params[i].own;
        const TyAnswer copyable = is_self || own == TY_OWN_BORROWING || !b->decl
                                      ? own_can(u->cx, dcl_type(u->cx, param), DCL_K_COPYABLE, b->sig) : TY_YES;
        const bool is_lent = own == TY_OWN_BORROWING && (b->decl || (param->flags & DCL_F_BORROWING));
        if (is_lent && copyable == TY_YES) *tt_map_at(&u->lent, param) = (void *)(uintptr_t)param;
        if (own == TY_OWN_DEFAULT && !b->decl && !b->autoclosure && copyable == TY_NO)
            own_error(u->cx, param->loc, noncopyable_parameter_requires_ownership, ty_say(u->cx, dcl_type(u->cx, param), NULL));
    }
    return true;
}

/* A local function may introduce new generic parameters. Its captures are evaluated in the outer scope. */
static void enter_body(void *ctx, const TtBody *b) {
    Uses *u = ctx;
    if (!b->outer || !b->decl) return;
    *ONE_PUSH(u->cx->arena, &u->outer) = u->scope;
    *ONE_PUSH(u->cx->arena, &u->lives) = body_life_of(u, b);
    u->scope = b->decl;
    u->sig = b->sig;
}

static void leave_body(void *ctx, const TtBody *b) {
    Uses *u = ctx;
    if (!b->outer || !b->decl) return;
    u->scope = u->outer.items[--u->outer.count];
    u->lives.count--;
    u->sig = b->outer->sig;
}

static TtVisit make_visit(Uses *u) {
    return (TtVisit){.ctx = u, .expr = on_expr, .stmt = on_stmt, .body = on_body, .start = enter_body, .leave = leave_body};
}

static void walk(Uses *u, const TtBody *b) {
    const TtVisit v = make_visit(u);
    if (!b) return;
    u->sig = b->sig;
    u->scope = b->decl;
    /* Scoped statement traversal needs the same parameter checks as tt_walk_body. */
    if (!on_body(u, b)) return;
    *ONE_PUSH(u->cx->arena, &u->lives) = body_life_of(u, b);
    const Dcl *self = b->decl && b->decl->kind == DCL_DEINIT && b->has_self ? b->params[b->param_count - 1] : NULL;
    u->dying = self && is_single(u, dcl_type(u->cx, self)) ? self : NULL;
    for (uint32_t i = 0; i < b->capture_count; i++) tt_walk_expr(&v, b->captures[i].init);
    enter_body(u, b);
    walk_stmt_list_scoped(u, &v, b->stmts, b->stmt_count);
    leave_body(u, b);
    u->lives.count--;
}

void own_check_tree(OneCx *cx, const TtFile *file) {
    Arena *arena = cx->arena;
    Uses u = {.cx = cx, .lent = {.arena = arena}, .judged = {.arena = arena}, .borrow_unwrap = {.arena = arena},
              .owners = {.arena = arena}, .var_origins = {.arena = arena}, .consumed = {.arena = arena},
              .local_funcs = {.arena = arena}};
    for (uint32_t i = 0; i < file->bodies.count; i++) walk(&u, file->bodies.items[i]);
    walk(&u, file->main);
    for (uint32_t i = 0; i < file->globals.count; i++) {
        const TtGlobal *g = &file->globals.items[i];
        walk(&u, g->init);
        if (g->init && ty_is(g->init->type, TY_FUNC) && is_kept_back(&u, g->init->type->as.func.result))
            own_error_plain(cx, g->init->loc, lifetime_value_outside_scope);
    }
}
