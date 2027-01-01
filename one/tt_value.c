/* tt_value.c: values that declarations state: their trees, and whether they can be made only on an actor. */
#include "own.h"
#include "tq.h"
#include "tt_priv.h"

static TtBody *nil_value(OneCx *cx, const Dcl *decl, const Ty *type) {
    TtBody *body = ONE_NEW(cx->arena, TtBody);
    TtStmt **stmts = ONE_NEW(cx->arena, TtStmt *);
    body->type = ty_func(cx, &(TyFunc){.result = type, .escaping = true});
    body->iso = (DclIso){.kind = DCL_ISO_NONE};
    body->loc = body->end = decl->loc;
    stmts[0] = tt_stmt(cx, TT_S_RETURN, body->loc);
    stmts[0]->as.expr = tt_expr(cx, TT_E_NIL, type, body->loc);
    body->stmts = stmts;
    body->stmt_count = 1;
    return body;
}

/* `written`: the type that the checker wants of the text. */
static TtBody *build_value(OneCx *cx, const Dcl *decl, const AstExpr *value, const Ty *type, const Ty *written) {
    const TqApi *tq = value ? tq_check_expr(cx, value, written, decl) : NULL;
    TtBody *body = !value ? nil_value(cx, decl, type) : tq ? tt_build_value(cx, tq, value, type, decl) : NULL;
    if (!body) return NULL;
    body->decl = decl;                                       /* closures in it are named after it */
    if (!dcl_sig(cx, decl->kind == DCL_PARAM ? decl->parent : decl, &body->sig)) {
        one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_BASE, body->loc, "the generic parameters around a value are not known");
        return NULL;
    }
    return tt_verify_body(cx, body) ? body : NULL;
}

/* These trees are built separately, after the ownership walk over the file's ordinary bodies. */
TtBody *tt_text_tree_as(OneCx *cx, const Dcl *decl, const AstExpr *value, const Ty *type, const Ty *written) {
    TtBody *body = build_value(cx, decl, value, type, written);
    if (!body || !value || decl->image || decl->file != cx->file) return body;
    TtFile tree = body->beside ? *body->beside : (TtFile){0};
    tree.main = body;
    uint32_t mark = one_mark(cx);
    own_check_tree(cx, &tree);
    return one_clean_since(cx, mark) ? body : NULL;
}

const TtBody *tt_text_tree(OneCx *cx, const Dcl *decl, const AstExpr *value, const Ty *type) {
    return build_value(cx, decl, value, type, type);
}

/* ---- What a value needs ---- */

/* What a value uses of the actor that its property belongs to. */
typedef struct Needs {
    OneCx *cx;
    DclIso actor;
    uint32_t depth;                 /* inits that nobody wrote, one in the value of the other */
    bool yes, unsure;
} Needs;

static TyAnswer value_needs(OneCx *cx, const Dcl *field, DclIso actor, uint32_t depth);

/* An init that nobody wrote belongs to the actor of its type only if the value of one of the properties needs that. */
static void look_at_unwritten(Needs *n, const Dcl *init) {
    DclList fields;
    if (n->depth > 16 || !dcl_init_fields(n->cx, dcl_nominal(n->cx, init), &fields)) { n->unsure = true; return; }
    for (uint32_t i = 0; i < fields.count && !n->yes; i++) {
        const DclIso iso = dcl_isolation(n->cx, fields.items[i]);
        if (iso.kind == DCL_ISO_UNKNOWN) n->unsure = true;
        if (!tt_iso_same(iso, n->actor)) continue;
        const TyAnswer needs = value_needs(n->cx, fields.items[i], n->actor, n->depth + 1);
        n->yes |= needs == TY_YES;
        n->unsure |= needs == TY_CANNOT_TELL;
    }
}

static void look_at_use(Needs *n, const Dcl *d, bool decides) {
    const DclIso iso = d ? dcl_isolation(n->cx, d) : (DclIso){.kind = DCL_ISO_NONE};
    if (iso.kind == DCL_ISO_UNKNOWN) n->unsure = true;
    if (!tt_iso_same(iso, n->actor)) return;
    const bool unwritten = d->kind == DCL_INIT && (d->flags & DCL_F_IMPLICIT) && !d->image;
    if (unwritten && iso.maybe) look_at_unwritten(n, d);
    else if (decides) n->yes = true;
    else n->unsure = true;
}

/* A closure that takes over the actor needs it as soon as something in it does; one whose type names the actor, or that
 * runs elsewhere, does not. */
static bool look_for_actor(void *ctx, const TtExpr *e) {
    Needs *n = ctx;
    switch (e->kind) {
        case TT_E_CALL: case TT_E_SUBSCRIPT:
            look_at_use(n, e->as.call.callee.decl, true);
            if (!e->as.call.callee.decl && e->as.call.func_type->as.func.iso != TY_ISO_NONE) n->unsure = true;
            return true;
        case TT_E_VAR: case TT_E_MEMBER: {
            const Dcl *d = e->as.ref.decl;
            const bool may_be_free = !d || d->kind != DCL_VAR || ((d->flags & DCL_F_LET) && !(d->flags & DCL_F_STATIC));
            look_at_use(n, d, !may_be_free);
            return true;
        }
        case TT_E_KEYPATH:
            for (uint32_t i = 0; e->as.keypath && i < e->as.keypath->part_count; i++) {
                look_at_use(n, e->as.keypath->parts[i].ref.decl, false);
            }
            return true;
        case TT_E_CLOSURE: {
            const TtBody *body = e->as.closure;
            const TyFunc *t = body && ty_is(body->type, TY_FUNC) ? &body->type->as.func : NULL;
            if (!t || t->iso == TY_ISO_GLOBAL_ACTOR || !tt_iso_same(body->iso, n->actor)) return false;
            Needs inside = {.cx = n->cx, .actor = n->actor, .depth = n->depth};
            const TtVisit visit = {.ctx = &inside, .expr = look_for_actor};
            tt_walk_body(&visit, body);
            if (t->async || t->sendable) n->unsure |= inside.yes || inside.unsure;
            else n->yes |= inside.yes, n->unsure |= inside.unsure;
            return false;
        }
        default: return true;
    }
}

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

static const Ty *init_type_of(OneCx *cx, const Dcl *field, const AstExpr *init) {
    if (field->kind == DCL_VAR && field->ast && !(field->flags & DCL_F_IMPLICIT) &&
        (field->ast->kind == DECL_VAR || field->ast->kind == DECL_LET)) {
        uint32_t rem = field->sub;
        for (uint32_t i = 0; i < field->ast->as.var_decl.binding_count; i++) {
            const AstPatternBinding *b = &field->ast->as.var_decl.bindings[i];
            const uint32_t n = count_pat_names(b->pattern);
            if (rem < n) {
                const AstPattern *inner = unwrap_single_pat(b->pattern);
                if (inner && inner->kind != PAT_IDENT && b->init == init) {
                    const TqApi *tq = tq_check_expr(cx, init, NULL, field);
                    return tq ? tq->binding_type(tq->ctx, field->ast, i) : NULL;
                }
                break;
            }
            rem -= n;
        }
    }
    return dcl_type(cx, field);
}

static TyAnswer value_needs(OneCx *cx, const Dcl *field, DclIso actor, uint32_t depth) {
    DclStorage st;
    if (!dcl_storage(cx, field, &st)) return TY_CANNOT_TELL;
    if (!st.init) return TY_NO;
    const Ty *want = init_type_of(cx, field, st.init);
    if (!want || !ty_known(want)) return TY_CANNOT_TELL;
    const TtBody *body = tt_text_tree(cx, field, st.init, want);
    Needs needs = {.cx = cx, .actor = actor, .depth = depth, .unsure = !body};
    const TtVisit visit = {.ctx = &needs, .expr = look_for_actor};
    tt_walk_body(&visit, body);
    return needs.yes ? TY_YES : needs.unsure ? TY_CANNOT_TELL : TY_NO;
}

TyAnswer tt_value_needs(OneCx *cx, const Dcl *field, DclIso actor) { return value_needs(cx, field, actor, 0); }
