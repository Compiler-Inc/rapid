/*
 * tb_implicit.c: closures that the source does not write. Measured with the stock compiler: `\.a` as a function is
 * `{ [$kp$ = \.a] in $0[keyPath: $kp$] }`, and an init as a function is `{ T($0) }`, where a type that comes from a
 * value is evaluated once, outside. Both are counted with the autoclosures.
 */
#include "tb.h"

static const Dcl *implicit_let(TbFn *f, DclKind kind, const char *name, const Ty *type, SrcLoc loc) {
    Dcl like = {.kind = kind, .flags = DCL_F_IMPLICIT | DCL_F_LET, .name = sv_from_cstr(name), .parent = f->scope,
                .file = f->cx->file, .loc = loc};
    return dcl_add_fact(f->cx, &like, type, NULL, NULL, 0, NULL, (DclIso){0});
}

TtExpr *tb_implicit_var(TbFn *f, const Dcl *d, const Ty *type, SrcLoc loc) {
    TtExpr *e = tb_node(f, TT_E_VAR, type, loc);
    e->as.ref.decl = d;
    return e;
}

static bool unusual(TbFn *f, SrcLoc loc) {
    return tb_refuse(f, UNSUPPORTED, CLOSURES, loc, "a key path or an init stands for an unusual function");
}

static const Ty *param_var_type(OneCx *cx, const TyParam *p) {
    if (!p->variadic) return p->type;
    const Dcl *array = dcl_known(cx, DCL_K_ARRAY);
    return array ? ty_nominal(cx, array, &p->type, 1) : NULL;
}

static bool params_supported(const TyFunc *func, bool allow_inout, bool allow_special) {
    for (uint32_t i = 0; i < func->param_count; i++) {
        const TyParam *p = &func->params[i];
        if (p->autoclosure || p->type->kind == TY_PACK_EXPANSION) return false;
        if (!allow_special && !allow_inout && p->own == TY_OWN_INOUT) return false;
        if (!allow_special && (p->variadic || p->isolated)) return false;
    }
    return true;
}

typedef enum { IMPLICIT_FUNCTION, IMPLICIT_KEY_PATH, IMPLICIT_INIT } ImplicitKind;

static bool open_implicit(TbFn *g, TbFn *f, const Ty *func, DclIso iso, const char *name, TtExpr *held, SrcLoc loc,
                          ImplicitKind kind) {
    const TyFunc *t = &func->as.func;
    if (kind != IMPLICIT_INIT && ((func->flags | (held ? held->ty->flags : 0u)) & TY_HAS_SELF)) return unusual(f, loc);
    if (!params_supported(t, kind != IMPLICIT_FUNCTION, kind == IMPLICIT_KEY_PATH)) return unusual(f, loc);
    TtBody *body = ONE_NEW(f->cx->arena, TtBody);
    const Dcl **params = ONE_NEW_N(f->cx->arena, const Dcl *, t->param_count + 1u);
    const Ty **param_types = ONE_NEW_N(f->cx->arena, const Ty *, t->param_count + 1u);
    bool known = true;
    for (uint32_t i = 0; i < t->param_count; i++) {
        param_types[i] = param_var_type(f->cx, &t->params[i]);
        Dcl like = {.kind = DCL_PARAM, .flags = DCL_F_IMPLICIT | (t->params[i].own == TY_OWN_INOUT ? 0u : DCL_F_LET),
                    .name = sv_from_cstr(one_printf(f->cx->arena, "$%u", i)), .parent = f->scope,
                    .file = f->cx->file, .loc = loc, .sub = i};
        params[i] = param_types[i] ? dcl_add_fact(f->cx, &like, param_types[i], NULL, NULL, 0, NULL, (DclIso){0}) : NULL;
        known = known && params[i];
    }
    *body = (TtBody){.autoclosure = true, .type = func, .sig = tb_sig(f), .iso = iso, .loc = loc, .end = loc,
                     .params = params, .param_count = t->param_count};
    TtCapture *capture = held ? ONE_NEW(f->cx->arena, TtCapture) : NULL;
    if (held) {
        const Dcl *inner = implicit_let(f, DCL_VAR, name, held->ty, loc);
        *capture = (TtCapture){.kind = TT_CAP_VALUE, .inner = inner, .init = held, .type = held->ty};
        known = known && inner;
    }
    if (!known) return tb_refuse(f, UNKNOWN, CLOSURES, loc, "the variables of an implicit closure cannot be declared");
    body->number = f->counters->autoclosures++;
    tb_open(g, f->cx, f->tq, f->file, f, body, f->scope, t->result, t->escaping);
    if (held) tb_declare(g, capture->inner, TB_LET, held->ty);
    for (uint32_t i = 0; i < t->param_count; i++) {
        tb_declare(g, params[i], t->params[i].own == TY_OWN_INOUT ? TB_INOUT : TB_LET, param_types[i]);
    }
    body->captures = capture;       /* a use of dynamic Self also captures its metatype when the outer body closes */
    body->capture_count = held ? 1 : 0;
    return true;
}

bool tb_implicit_open(TbFn *g, TbFn *f, const Ty *func, DclIso iso, const char *name, TtExpr *held, SrcLoc loc) {
    return open_implicit(g, f, func, iso, name, held, loc, IMPLICIT_FUNCTION);
}

bool tb_implicit_open_keypath(TbFn *g, TbFn *f, const Ty *func, DclIso iso, const char *name, TtExpr *held, SrcLoc loc) {
    return open_implicit(g, f, func, iso, name, held, loc, IMPLICIT_KEY_PATH);
}

TtExpr *tb_implicit_close(TbFn *g, TbFn *f, TtExpr *value) {
    TtBody *body = g->body;
    if (value) {
        TtStmt **stmts = ONE_NEW(f->cx->arena, TtStmt *);
        stmts[0] = tt_stmt(f->cx, TT_S_RETURN, body->loc);
        stmts[0]->as.expr = value;
        body->stmts = stmts;
        body->stmt_count = 1;
    } else tb_failed(g);
    if (!tb_close(g)) return NULL;
    TtExpr *e = tb_node(f, TT_E_CLOSURE, body->type, body->loc);
    e->as.closure = body;
    return e;
}

/* `T.init`, `type.init(a:)`: `made` is the init with its base, `func` its type. */
TtExpr *tb_init_value(TbFn *f, const TtRef *made, const Ty *func, SrcLoc loc) {
    if (!made->base || !made->allocating) {
        tb_refuse(f, UNSUPPORTED, CLOSURES, loc, "self.init or super.init is used as a value");
        return NULL;
    }
    const bool names_type = made->base->kind == TT_E_TYPE;
    TbFn g;
    if ((func->flags | made->base->ty->flags) & TY_HAS_OPENED) { unusual(f, loc); return NULL; }
    if (!open_implicit(&g, f, func, tb_autoclosure_iso(f, &func->as.func), "$type$", names_type ? NULL : made->base, loc, IMPLICIT_INIT)) return NULL;
    const TyFunc *t = &func->as.func;
    TtExpr *call = tb_node(&g, TT_E_CALL, t->result, loc);
    TtArg *args = ONE_NEW_N(f->cx->arena, TtArg, t->param_count + 1u);
    uint32_t *order = ONE_NEW_N(f->cx->arena, uint32_t, t->param_count + 1u);
    for (uint32_t i = 0; i < t->param_count; i++) {
        TtExpr *arg = tb_implicit_var(&g, g.body->params[i], t->params[i].type, loc);
        if (t->params[i].own == TY_OWN_INOUT) {
            arg->lvalue = true;
            TtExpr *io = tb_node(&g, TT_E_INOUT, t->params[i].type, loc);
            io->as.unary = arg;
            arg = io;
        }
        args[i].expr = arg;
        order[i] = i;
    }
    call->as.call = (TtCall){.callee = *made, .func_type = func, .args = args, .arg_count = t->param_count,
                             .order = order, .can_throw = t->thrown != NULL, .is_async = t->async};
    if (!names_type) call->as.call.callee.base = tb_implicit_var(&g, g.body->captures[0].inner, made->base->ty, loc);
    return tb_implicit_close(&g, f, call);
}

/* `xs.map(E.a)`: a case with values as a function is `{ E.a($0) }`. */
TtExpr *tb_case_function(TbFn *f, const TtRef *the_case, const Ty *func, SrcLoc loc) {
    const TyFunc *t = &func->as.func;
    const uint32_t count = t->param_count;
    TbFn g;
    if (!tb_implicit_open(&g, f, func, tb_autoclosure_iso(f, t), NULL, NULL, loc)) return NULL;
    TtArg *args = ONE_NEW_N(f->cx->arena, TtArg, count);
    uint32_t *order = ONE_NEW_N(f->cx->arena, uint32_t, count);
    for (uint32_t i = 0; i < count; i++) {
        args[i].expr = tb_implicit_var(&g, g.body->params[i], t->params[i].type, loc);
        order[i] = i;
    }
    TtExpr *made = tb_node(&g, TT_E_CASE, t->result, loc);
    made->as.call = (TtCall){.callee = *the_case, .func_type = func, .args = args, .arg_count = count, .order = order};
    tb_drop_type_base(&made->as.call.callee);
    return tb_implicit_close(&g, f, made);
}
