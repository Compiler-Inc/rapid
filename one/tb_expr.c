/*
 * tb_expr.c: expressions: literals, chains, assignment, casts, collections, and the way to the other files.
 *
 * tb_link builds one link of a chain and does not load it. tb_expr ends the chain: the OPT_SCOPE stands around the
 * outermost link, and an assignment or an operator that writes counts as a link, since `a?.b = c` does nothing if `a`
 * is nil. Measured with the stock compiler: a last link that is an Optional already is not wrapped again.
 */
#include "cast_levels.h"
#include "tb.h"
#include "sym.h"

#include "text_literal.h"

#include <string.h>

/* ---- Nodes ---- */

TtExpr *tb_node(TbFn *f, TtExprKind kind, const Ty *ty, SrcLoc loc) {
    if (ty && ty->flags & TY_HAS_SELF) tb_note_type(f, ty);
    return tt_expr(f->cx, kind, ty, loc);
}

TtExpr *tb_hole(TbFn *f, uint32_t hole, const Ty *ty, SrcLoc loc) {
    TtExpr *e = tt_expr(f->cx, TT_E_PLACEHOLDER, ty, loc);
    e->as.hole = hole;
    return e;
}

static TtExpr *unary(TbFn *f, TtExprKind kind, const Ty *ty, TtExpr *x, SrcLoc loc) {
    TtExpr *e = tb_node(f, kind, ty, loc);
    e->as.unary = x;
    return e;
}

static bool is_paren(const AstExpr *e) {
    return e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && e->as.tuple.elems[0].value &&
           e->as.tuple.elems[0].value->kind != EXPR_REPEAT;
}

const AstExpr *tb_core(const AstExpr *e) {
    for (;;) {
        if (is_paren(e)) e = e->as.tuple.elems[0].value;
        else if (e->kind == EXPR_UNSAFE) e = e->as.unary.inner;
        else return e;
    }
}

static const Ty *type_of(TbFn *f, const AstExpr *e) {
    const Ty *t = f->tq->type(f->tq->ctx, e);
    if (ty_known(t)) return t;
    const char *why = f->tq->why ? f->tq->why(f->tq->ctx) : NULL;
    tb_refuse(f, UNKNOWN, BASE, e->loc, "the type of an expression is not known%s%s", why ? ": " : "", why ? why : "");
    return NULL;
}

/* ---- Places and values ---- */

TtExpr *tb_read(TbFn *f, const AstExpr *ast, TtExpr *link) {
    TtExpr *e = tb_load(f, ast, link);
    return e && e->ty->kind == TY_REF ? tb_convert(f, e, e->ty->as.ref.type, false) : e;
}

TtExpr *tb_forced(TbFn *f, const AstExpr *ast, TtExpr *e) {
    const Ty *wrapped = e ? ty_wrapped(f->cx, e->ty) : NULL;
    if (!wrapped) return e;
    bool known = true;
    if (!f->tq->forces(f->tq->ctx, ast, &known) || !known) {
        tb_refuse(f, UNKNOWN, OPTIONALS, e->loc, "an Optional is used as a value, and nothing says that it is forced");
        return NULL;
    }
    TtExpr *n = tb_node(f, TT_E_CONVERT, wrapped, e->loc);
    n->as.convert.how = TT_C_IUO;
    n->as.convert.expr = e;
    n->lvalue = e->lvalue;
    return n;
}

/* `e` is a value: it becomes the body of every existential that was opened for a place in it. */
static TtExpr *close_opens(TbFn *f, TbOpen *mark, const AstExpr *ast, TtExpr *e) {
    if (e && f->opens != mark && e->ty->flags & TY_HAS_OPENED) {
        const Ty *outside = type_of(f, ast);
        e = outside ? tb_convert(f, e, outside, false) : NULL;
    }
    for (; e && f->opens != mark; f->opens = f->opens->up) {
        TtExpr *open = f->opens->node;
        open->ty = e->ty;
        open->as.open.body = e;
        e = open;
    }
    f->opens = mark;
    return e;
}

/* ---- Types as expressions ---- */

static bool is_type_decl(const Dcl *d) {
    return dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_TYPEALIAS || d->kind == DCL_ASSOC;
}

static bool has_metatype(TbFn *f, const AstExpr *e) {
    const Ty *t = f->tq->type(f->tq->ctx, e);
    return t && (t->kind == TY_METATYPE || t->kind == TY_EXIST_META);
}

bool tb_is_self_member(const AstExpr *e) {
    return e->kind == EXPR_MEMBER && !e->as.member.member.backticked && sv_eq_cstr(e->as.member.member.name, "self");
}

/* `N` of `struct Ring<let N: Int>`, else NULL. */
static const Ty *value_param(TbFn *f, const AstExpr *e) {
    if (!f->tq->value_param || (e->kind != EXPR_IDENT && e->kind != EXPR_MEMBER)) return NULL;
    return f->tq->value_param(f->tq->ctx, e);
}

bool tb_is_type_expr(TbFn *f, const AstExpr *e) {
    const AstExpr *whole = e;
    const AstExpr *opt = NULL;
    for (;;) {
        e = tb_core(e);
        if (e->kind == EXPR_OPTIONAL_CHAIN) { opt = e; e = e->as.unary.inner; }
        else if (tb_is_self_member(e)) e = e->as.member.base;
        else break;
    }
    const TqRef *r = NULL;
    if (value_param(f, e)) return false;
    switch (e->kind) {
        case EXPR_TYPE: return true;
        case EXPR_WILDCARD: return opt && has_metatype(f, opt);
        case EXPR_ARRAY:
        case EXPR_DICT:
        case EXPR_TUPLE:
        case EXPR_BINARY: return (has_metatype(f, e) || (whole != e && has_metatype(f, whole))) && !f->tq->call(f->tq->ctx, e);
        case EXPR_SPECIALIZE: r = f->tq->ref(f->tq->ctx, e->as.specialize.base); break;
        case EXPR_IDENT: r = f->tq->ref(f->tq->ctx, e); break;
        case EXPR_MEMBER: {
            r = f->tq->ref(f->tq->ctx, e);
            const Ty *base = r ? NULL : f->tq->type(f->tq->ctx, e->as.member.base);
            if (base && base->kind == TY_TUPLE) return false;
            break;
        }
        default: return false;
    }
    return r && r->decl ? is_type_decl(r->decl) : has_metatype(f, e);
}

/* ---- Text of literals ---- */

static StrView without_underscores(TbFn *f, StrView s) {
    char *out = one_alloc(f->cx->arena, s.len + 1u);
    uint32_t n = 0;
    for (uint32_t i = 0; i < s.len; i++)
        if (s.ptr[i] != '_') out[n++] = s.ptr[i];
    return sv_make(out, n);
}

/* ---- Literals ---- */

bool tb_member_substs(TbFn *f, const Dcl *member, const Ty *type, SrcLoc loc, const Substs **out) {
    const GenSig *sig = NULL;
    *out = NULL;
    if (!dcl_sig(f->cx, member, &sig)) {
        return tb_refuse(f, UNKNOWN, BASE, loc, "the generic signature of a member is not known");
    }
    if (!sig) return true;
    const Dcl *owner = dcl_nominal(f->cx, member);
    const Ty *const *types = &type;
    uint32_t count = 1;
    if (owner && owner->kind != DCL_PROTOCOL) {
        const Ty *t = type->kind == TY_SELF ? type->as.inner : type;
        while (ty_known(t) && t->kind == TY_NOMINAL && t->as.nominal.decl != owner) {
            t = ty_superclass(f->cx, t, tb_sig(f));
        }
        bool fits = ty_known(t) && t->kind == TY_NOMINAL;
        types = fits ? t->as.nominal.args : NULL;
        count = fits ? t->as.nominal.arg_count : 0;
    }
    if (types && count == sig->param_count) *out = ty_substs(f->cx, sig, types, tb_sig(f));
    return *out || tb_refuse(f, UNKNOWN, BASE, loc, "the generic arguments of a member are not known");
}

/* The init of a literal protocol, as the type or the requirement gives it. */
static bool literal_init(TbFn *f, const TqLiteral *lit, SrcLoc loc, TtRef *out) {
    if (!lit->conf && !lit->init) return true;
    if (!lit->init) return tb_refuse(f, UNKNOWN, BASE, loc, "the init that takes a literal is not known");
    out->decl = lit->init;
    out->allocating = true;
    if (!tb_member_substs(f, lit->init, lit->type, loc, &out->subs)) return false;
    const Dcl *in = lit->init->parent;
    if (!in || in->kind != DCL_PROTOCOL) return true;
    out->dispatch = TT_WITNESS;
    out->conf = tb_self_conf(out->subs, in);
    return out->conf || tb_refuse(f, UNKNOWN, PROTOCOLS, loc, "the conformance to a literal protocol is not known");
}

static TtExpr *literal_node(TbFn *f, TtExprKind kind, const TqLiteral *lit, StrView text, SrcLoc loc) {
    if (!lit || !ty_known(lit->type)) {
        tb_refuse(f, UNKNOWN, BASE, loc, "the type of a literal is not known");
        return NULL;
    }
    TtExpr *e = tb_node(f, kind, lit->type, loc);
    if (kind != TT_E_NIL) e->as.lit.text = text;
    if (kind == TT_E_NIL && ty_wrapped(f->cx, lit->type)) return e;
    e->as.lit.conf = lit->conf;
    e->as.lit.raw = lit->conf ? lit->raw : NULL;
    return literal_init(f, lit, loc, &e->as.lit.init) ? e : NULL;
}

TtExpr *tb_string(TbFn *f, const TqLiteral *lit, StrView text, SrcLoc loc) {
    return literal_node(f, TT_E_STRING, lit, text, loc);
}

static TtExpr *literal(TbFn *f, const AstExpr *e) {
    const TqLiteral *lit = f->tq->literal(f->tq->ctx, e);
    switch (e->kind) {
        case EXPR_INT: return literal_node(f, TT_E_INT, lit, without_underscores(f, e->as.lit), e->loc);
        case EXPR_FLOAT: return literal_node(f, TT_E_FLOAT, lit, without_underscores(f, e->as.lit), e->loc);
        case EXPR_BOOL: return literal_node(f, TT_E_BOOL, lit, sv_from_cstr(e->as.bool_val ? "true" : "false"), e->loc);
        case EXPR_REGEX: return literal_node(f, TT_E_REGEX, lit, e->as.lit, e->loc);
        case EXPR_NIL: return literal_node(f, TT_E_NIL, lit, sv_empty(), e->loc);
        default: break;
    }
    /* Encode the complete entry name only once the method's generic signature is known. */
    const Dcl *func = f->body ? f->body->decl : NULL;
    if (func && func->kind == DCL_FUNC && func->ast && e == func->ast->as.func_decl.distributed_target) {
        const char *target = sym_func(f->cx, (TlFuncRef){.decl = func});
        if (target) return tb_string(f, lit, sv_from_cstr(target), e->loc);
        tb_refuse(f, UNKNOWN, ACTORS, e->loc, "the distributed method has no entry name");
        return NULL;
    }
    TextValue value;
    if (text_value(f->cx->arena, e->as.lit, &value)) return tb_string(f, lit, value.bytes, e->loc);
    tb_refuse(f, SOURCE, STRINGS, e->loc, "a string has an escape or an indentation that is not allowed");
    return NULL;
}

/* `-5` is one literal, if the checker says so. */
static TtExpr *negative_literal(TbFn *f, const AstExpr *e) {
    const AstExpr *x = e->as.op_expr.rhs;
    if (!sv_eq_cstr(e->as.op_expr.op, "-") || !x || (x->kind != EXPR_INT && x->kind != EXPR_FLOAT)) return NULL;
    const TqLiteral *lit = f->tq->literal(f->tq->ctx, e);
    if (!lit) return NULL;
    TtExprKind kind = x->kind == EXPR_INT ? TT_E_INT : TT_E_FLOAT;
    TtExpr *n = literal_node(f, kind, lit, without_underscores(f, x->as.lit), e->loc);
    if (n) n->as.lit.negative = true;
    return n;
}

/* ---- #line and its like ---- */

/* `f(_:b:)` */
static StrView full_name(TbFn *f, const Dcl *d) {
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!dcl_params(f->cx, d, &params, &count)) return sv_empty();
    OneText t = {.arena = f->cx->arena};
    one_text_sv(&t, d->name);
    one_text(&t, "(");
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].label.len) one_text_sv(&t, params[i].label);
        else one_text(&t, "_");
        one_text(&t, ":");
    }
    one_text(&t, ")");
    return sv_make(t.items, t.count);
}

/* Measured: a closure has the name of the function around it, an accessor that of its property, and an initial value
 * that of the type around it or of the module. Empty: not known. */
static StrView function_name(TbFn *f) {
    const Dcl *d = f->scope;
    bool is_code = false;
    for (; d; d = d->parent) {
        if (d->kind == DCL_ACCESSOR) {
            is_code = true;
            continue;
        }
        if (d->kind == DCL_FUNC || d->kind == DCL_INIT) return full_name(f, d);
        if (d->kind == DCL_SUBSCRIPT && is_code) return full_name(f, d);
        if (d->kind == DCL_DEINIT || (d->kind == DCL_VAR && is_code)) return d->name;
        if (dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_MODULE) return d->name;
        if (d->kind == DCL_EXTENSION) {
            const Dcl *type = dcl_nominal(f->cx, d);
            return type ? type->name : sv_empty();
        }
    }
    return sv_from_cstr(f->cx->options->module_name);
}

static StrView file_path(TbFn *f) {
    const OneModule *m = f->cx->module;
    bool known = f->cx->file < m->file_count && m->files[f->cx->file].path;
    return known ? sv_from_cstr(m->files[f->cx->file].path) : sv_empty();
}

static StrView file_id(TbFn *f) {
    StrView path = file_path(f);
    if (!path.len) return path;
    uint32_t from = path.len;
    while (from && path.ptr[from - 1] != '/') from--;
    return sv_from_cstr(one_printf(f->cx->arena, "%s/%.*s", f->cx->options->module_name, (int)(path.len - from),
                                   path.ptr + from));
}

static StrView trim_ws_sv(StrView s) {
    while (s.len && (s.ptr[0] == ' ' || s.ptr[0] == '\t' || s.ptr[0] == '\r' || s.ptr[0] == '\n')) {
        s.ptr++;
        s.len--;
    }
    while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\r' ||
                     s.ptr[s.len - 1] == '\n')) {
        s.len--;
    }
    return s;
}

static bool is_single_type(const DclList *found, const Dcl **out) {
    const Dcl *hit = NULL;
    for (uint32_t i = 0; i < found->count; i++) {
        if (!is_type_decl(found->items[i])) return false;
        if (!hit) hit = found->items[i];
    }
    if (out) *out = hit;
    return hit != NULL;
}

/* Turns `#keyPath(Type.prop.sub)` into `"prop.sub"` by stripping leading `self` or type qualifiers. */
static StrView objc_keypath_string(TbFn *f, StrView raw) {
    uint32_t open = 0;
    while (open < raw.len && raw.ptr[open] != '(') open++;
    if (open >= raw.len) return sv_empty();
    uint32_t close = raw.len;
    while (close > open + 1 && raw.ptr[close - 1] != ')') close--;
    if (close <= open + 1) return sv_empty();
    StrView inner = trim_ws_sv(sv_make(raw.ptr + open + 1, close - open - 2));
    if (!inner.len) return sv_empty();

    ONE_VEC(StrView) comps = {0};
    uint32_t at = 0;
    while (at < inner.len) {
        uint32_t begin = at;
        int depth = 0;
        while (at < inner.len && (depth > 0 || inner.ptr[at] != '.')) {
            if (inner.ptr[at] == '(') depth++;
            else if (inner.ptr[at] == ')' && depth > 0) depth--;
            at++;
        }
        StrView part = trim_ws_sv(sv_make(inner.ptr + begin, at - begin));
        for (uint32_t k = 0; k < part.len; k++) {
            if (part.ptr[k] == '(') { part = trim_ws_sv(sv_make(part.ptr, k)); break; }
        }
        if (part.len) *ONE_PUSH(f->cx->arena, &comps) = part;
        if (at < inner.len && inner.ptr[at] == '.') at++;
    }
    if (!comps.count) return sv_empty();

    uint32_t start = 0;
    if (comps.count > 1 && sv_eq_cstr(comps.items[0], "self")) {
        start = 1;
    } else if (comps.count > 1 && f->scope && f->scope->file != UINT32_MAX) {
        const Dcl *cur = NULL;
        DclList found = {0};
        if (dcl_top_named(f->cx, f->scope->file, comps.items[0], &found) && is_single_type(&found, &cur)) {
            start = 1;
            while (start + 1 < comps.count && cur) {
                const Dcl *next = NULL;
                DclList sub = {0};
                if (dcl_lookup(f->cx, cur, comps.items[start], &sub) && is_single_type(&sub, &next)) {
                    cur = next;
                    start++;
                } else {
                    break;
                }
            }
        }
    }

    uint32_t total = 0;
    for (uint32_t i = start; i < comps.count; i++) total += comps.items[i].len + (i > start ? 1u : 0u);
    char *buf = ONE_NEW_N(f->cx->arena, char, total + 1);
    uint32_t pos = 0;
    for (uint32_t i = start; i < comps.count; i++) {
        if (i > start) buf[pos++] = '.';
        memcpy(buf + pos, comps.items[i].ptr, comps.items[i].len);
        pos += comps.items[i].len;
    }
    buf[pos] = '\0';
    return sv_make(buf, pos);
}

TtExpr *tb_magic(TbFn *f, const TqApi *tq, const AstExpr *lit, const Ty *want, SrcLoc loc) {
    StrView name = lit->kind == EXPR_POUND_EXPR ? lit->as.pound.name : sv_empty(), text = sv_empty();
    if (sv_eq_cstr(name, "#isolation")) {                    /* declared to have the type of its place */
        const Ty *t = want ? want : tq->type(tq->ctx, lit);
        if (ty_known(t)) return tb_node(f, TT_E_CURRENT_ISO, t, loc);
    }
    if (sv_eq_cstr(name, "#dsohandle")) {
        const Dcl *pointer = dcl_known(f->cx, DCL_K_UNSAFE_RAW_POINTER);
        if (pointer) return tb_node(f, TT_E_IMAGE_HANDLE, dcl_self_type(f->cx, pointer), loc);
    }
    const TqLiteral *kind = tq->literal(tq->ctx, lit);
    if (sv_eq_cstr(name, "#line") || sv_eq_cstr(name, "#column")) {
        uint32_t number = sv_eq_cstr(name, "#line") ? loc.line : loc.col;
        return literal_node(f, TT_E_INT, kind, sv_from_cstr(one_printf(f->cx->arena, "%u", number)), loc);
    }
    if (sv_eq_cstr(name, "#function")) text = function_name(f);
    else if (sv_eq_cstr(name, "#filePath")) text = file_path(f);
    else if (sv_eq_cstr(name, "#fileID")) text = file_id(f);
    else if (sv_eq_cstr(name, "#file")) text = one_has_6(f->cx->options, "ConciseMagicFile") ? file_id(f) : file_path(f);
    else if (sv_eq_cstr(name, "#keyPath")) text = objc_keypath_string(f, lit->as.pound.text);
    if (text.len) return tb_string(f, kind, text, loc);
    tb_refuse(f, UNSUPPORTED, BASE, loc, "the value of a `#` literal is not known");
    return NULL;
}

static bool is_magic(StrView name) {
    static const char *const names[] = {"#line", "#column", "#function", "#file", "#fileID", "#filePath", "#isolation",
                                        "#dsohandle", "#keyPath"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (sv_eq_cstr(name, names[i])) return true;
    return false;
}

static TtExpr *selector(TbFn *f, const AstExpr *e) {
    const TqRef *r = f->tq->ref(f->tq->ctx, e);
    const Ty *ty = type_of(f, e);
    if (!ty) return NULL;
    if (!r || !r->decl) {
        tb_refuse(f, UNKNOWN, OBJC_CALLS, e->loc, "it is not known which method a selector names");
        return NULL;
    }
    TtExpr *n = tb_node(f, TT_E_SELECTOR, ty, e->loc);
    n->as.ref = (TtRef){.decl = r->decl, .dispatch = TT_OBJC};      /* only a name: nothing is read or called */
    return n;
}

static TtExpr *pound(TbFn *f, const AstExpr *e) {
    const AstExpr *made = ast_is_expanded(e) || ast_is_object_literal(e) ? f->tq->replaced(f->tq->ctx, e) : NULL;
    if (made) return tb_value(f, made);
    if (is_magic(e->as.pound.name)) return tb_magic(f, f->tq, e, NULL, e->loc);
    if (sv_eq_cstr(e->as.pound.name, "#selector")) return selector(f, e);
    tb_refuse(f, UNSUPPORTED, MACROS, e->loc, "a macro or `#` expression is left in the source");
    return NULL;
}

/* ---- Links of a chain ---- */

/* An element of a tuple: `t.0`, `t.x`, and `f.isolation` of a function that carries its actor. */
static TtExpr *element(TbFn *f, const AstExpr *e) {
    const AstExpr *base = e->as.member.base;
    TtExpr *t = tb_border(f, tb_core(base), tb_link(f, base));
    if (t && ty_wrapped(f->cx, t->ty)) t = tb_forced(f, base, t);
    if (!t) return NULL;
    StrView name = e->as.member.member.name;
    if (t->ty->kind == TY_FUNC && t->ty->as.func.iso == TY_ISO_ERASED && sv_eq_cstr(name, "isolation")) {
        const Ty *actor = f->tq->type(f->tq->ctx, e);
        TtExpr **arg = ONE_NEW(f->cx->arena, TtExpr *), *n = actor ? tb_node(f, TT_E_BUILTIN, actor, e->loc) : NULL;
        if (!n || !(*arg = tb_read(f, tb_core(base), t))) return NULL;
        n->as.builtin.name = sv_from_cstr("extractFunctionIsolation");
        n->as.builtin.args = arg;
        n->as.builtin.arg_count = 1;
        return n;
    }
    uint32_t number = 0, digits = 0;
    while (digits < name.len && name.ptr[digits] >= '0' && name.ptr[digits] <= '9' && number < 100000000)
        number = number * 10 + (uint32_t)(name.ptr[digits++] - '0');
    if (t->ty->kind == TY_TUPLE) {
        const TyElem *elems = t->ty->as.tuple.elems;
        for (uint32_t i = 0; i < t->ty->as.tuple.count; i++) {
            if (digits == name.len ? number != i : !sv_eq(elems[i].label, name)) continue;
            TtExpr *n = tb_node(f, TT_E_ELEM, elems[i].type, tt_place(e));
            n->as.elem.base = t;
            n->as.elem.index = i;
            n->lvalue = t->lvalue;
            return n;
        }
    }
    tb_refuse(f, UNKNOWN, BASE, e->loc, "it is not known what a member refers to");
    return NULL;
}

static TtExpr *member(TbFn *f, const AstExpr *e) {
    if (tb_is_self_member(e)) {
        const Ty *ty = f->tq->type(f->tq->ctx, e);
        if (ty && ty_is(ty, TY_METATYPE)) {
            const Ty *base_ty = f->tq->type(f->tq->ctx, e->as.member.base);
            if (base_ty && !ty_is(base_ty, TY_METATYPE)) return tb_node(f, TT_E_TYPE, ty, e->loc);
        }
        return tb_link(f, e->as.member.base);
    }
    const TqRef *r = f->tq->ref(f->tq->ctx, e);
    return r && r->decl ? tb_ref(f, r, e, e->as.member.base, tt_place(e)) : element(f, e);
}

/* A name with `<T>` or argument labels behind it. */
static TtExpr *full_name_ref(TbFn *f, const AstExpr *e, const AstExpr *name) {
    const TqRef *r = f->tq->ref(f->tq->ctx, e);
    name = tb_core(name);
    if (!r || !r->decl) r = f->tq->ref(f->tq->ctx, name);
    return tb_ref(f, r, e, name->kind == EXPR_MEMBER ? name->as.member.base : NULL, tt_place(e));
}

/* `x?` and `x!`: a place if x is one. The checker may say that `x!` is only read: then x is read as a whole. */
static TtExpr *unwrap(TbFn *f, const AstExpr *e, TtExprKind kind) {
    const AstExpr *inner = e->as.unary.inner;
    TtExpr *x = tb_border(f, tb_core(inner), tb_link(f, inner));
    bool place = true;
    bool is_read = kind == TT_E_FORCE && f->tq->is_lvalue(f->tq->ctx, e, &place) && !place;
    if (x && (x->ty->kind == TY_REF ? (!f->write_depth || !x->lvalue || is_read) : (x->lvalue && is_read)))
        x = tb_read(f, tb_core(inner), x);
    if (!x) return NULL;
    /* A weak place opens as a strong Optional with writeback on modification. */
    const Ty *value = x->ty->kind == TY_REF ? x->ty->as.ref.type : x->ty;
    const Ty *wrapped = ty_wrapped(f->cx, value);
    if (!wrapped) {
        tb_refuse(f, BUG, OPTIONALS, e->loc, "something that is no Optional is unwrapped");
        return NULL;
    }
    TtExpr *n = unary(f, kind, wrapped, x, e->loc);
    n->lvalue = x->lvalue;
    if (kind == TT_E_OPT_BIND) f->bound = true;
    return n;
}

/* ---- Assignment ---- */

static TtExpr *assign_node(TbFn *f, TtExpr *place, TtExpr *value, SrcLoc loc) {
    TtExpr *e = tb_node(f, TT_E_ASSIGN, ty_void(f->cx), loc);
    e->as.binary.lhs = place;
    e->as.binary.rhs = value;
    return e;
}

/* A constant that has its value already: a local one, or a property of the self that an init makes. NULL: it is something else. */
static const char *constant_behind(TbFn *f, const TtExpr *x) {
    const char *lead = "";
    const Dcl *constant = NULL;
    for (;;) {
        if (x->kind == TT_E_LOAD) { x = x->as.load.place; continue; }
        if (x->kind == TT_E_ELEM) { x = x->as.elem.base; continue; }
        if (x->kind != TT_E_MEMBER || !x->as.ref.base) break;
        constant = x->as.ref.decl;
        x = x->as.ref.base;
    }
    if (x->kind != TT_E_VAR || x->as.ref.base) return NULL;
    const Dcl *root = x->as.ref.decl;
    if (root->kind == DCL_VAR && dcl_is_in_code(root)) constant = root;
    else if (root->kind == DCL_PARAM && root->sub == UINT32_MAX && root->parent && root->parent->kind == DCL_INIT) lead = "self.";
    else return NULL;
    if (!constant || !(constant->flags & DCL_F_LET)) return NULL;
    return one_printf(f->cx->arena, "%s%.*s", lead, (int)constant->name.len, constant->name.ptr);
}

/* The place on the left. A local `let` that was declared without a value gets it here, a tuple also part by part. `at`: where
 * the assignment stands. */
static TtExpr *target(TbFn *f, const AstExpr *e, SrcLoc at) {
    f->write_depth++;
    TtExpr *x = tb_link(f, e);
    f->write_depth--;
    if (!x) return NULL;
    const TtExpr *whole = x;
    while (whole->kind == TT_E_ELEM) whole = whole->as.elem.base;
    const Dcl *vd = whole->kind == TT_E_VAR && !whole->as.ref.base ? whole->as.ref.decl : NULL;
    const bool is_local = vd && vd->kind == DCL_VAR && dcl_is_in_code(vd);
    DclStorage st = {0};
    const bool is_script_let = !is_local && vd && vd->kind == DCL_VAR && (vd->flags & DCL_F_LET) &&
                               vd->parent && vd->parent->kind == DCL_MODULE &&
                               f->scope && f->scope->kind == DCL_MODULE && vd->file == f->cx->file &&
                               dcl_storage(f->cx, vd, &st) && !st.init;
    if ((is_local || is_script_let) && vd->flags & DCL_F_LET) {
        for (TtExpr *part = x;; part = part->as.elem.base) {
            part->lvalue = true;
            if (part == whole) break;
        }
    }
    if (x->lvalue) return x;
    const char *constant = constant_behind(f, x);
    if (constant) tb_refuse(f, SOURCE, BASE, at, "immutable value '%s' may only be initialized once", constant);
    else tb_refuse(f, UNKNOWN, ACCESSORS, x->loc, "something is assigned that cannot be written");
    return NULL;
}

/* One place, or the parts of a tuple. `place` and `parts` both missing: `_`. */
typedef struct Dest {
    StrView label;
    TtExpr *place;
    struct Dest *parts;
    uint32_t count;
    SrcLoc loc;
} Dest;

static bool is_to_pointer(const TtExpr *e) {
    TtConvKind how = e->kind == TT_E_CONVERT ? e->as.convert.how : TT_C_NONE;
    return how == TT_C_INOUT_TO_PTR || how == TT_C_ARRAY_TO_PTR || how == TT_C_STRING_TO_PTR;
}

static bool may_repeat(TbFn *f, const TtExpr *e);

/* Does it matter when the closure is made? The values of its capture list are taken then. */
static bool takes_values(TbFn *f, const TtBody *closure) {
    uint32_t count;
    const TtCapture *listed = tb_listed(f, closure, &count);
    for (uint32_t i = 0; i < count; i++) if (!may_repeat(f, listed[i].init)) return true;
    return false;
}

/* Gives the same value at any time and does nothing else. */
static bool may_repeat(TbFn *f, const TtExpr *e) {
    switch (e->kind) {
        case TT_E_PLACEHOLDER: case TT_E_TYPE: case TT_E_TYPE_VALUE: return true;
        case TT_E_VAR:
            return !e->lvalue && !e->as.ref.base && (e->as.ref.decl->kind == DCL_PARAM || dcl_is_in_code(e->as.ref.decl));
        case TT_E_FUNC: return !e->as.ref.base;
        case TT_E_CLOSURE: return !takes_values(f, e->as.closure);
        case TT_E_CONVERT: return !is_to_pointer(e) && may_repeat(f, e->as.convert.expr);
        default: return false;
    }
}

static bool hoist(TbFn *f, TtExpr **slot);

/* A function that does not escape stays where it is used. Of a closure only the values that it takes come first. */
static bool hoist_function(TbFn *f, const TtExpr *e) {
    const SrcLoc loc = e->loc;
    while (e->kind == TT_E_CONVERT && !is_to_pointer(e)) e = e->as.convert.expr;
    uint32_t count = 0;
    TtCapture *listed = e->kind == TT_E_CLOSURE ? tb_listed(f, e->as.closure, &count) : NULL;
    bool ok = count != 0;
    for (uint32_t i = 0; i < count; i++) ok = ok && listed[i].kind == TT_CAP_VALUE;     /* others do not hold the object */
    if (!ok) return tb_refuse(f, UNSUPPORTED, CLOSURES, loc, "a closure that does not escape is made ahead of its use");
    for (uint32_t i = 0; i < count; i++) if (!hoist(f, &listed[i].init)) return false;
    return true;
}

/* Evaluates a value in front of what is being built and leaves its placeholder. */
static bool hoist(TbFn *f, TtExpr **slot) {
    TtExpr *e = *slot;
    if (!e || may_repeat(f, e)) return true;
    if (e->ty->kind == TY_FUNC && !e->ty->as.func.escaping) return hoist_function(f, e);
    TbOpen *let = ONE_NEW(f->cx->arena, TbOpen);
    let->node = tt_expr(f->cx, TT_E_LET, NULL, e->loc);
    let->node->as.open.value = e;
    let->node->as.open.hole = tt_new_hole(f->cx);
    let->up = f->opens;
    f->opens = let;
    *slot = tb_hole(f, let->node->as.open.hole, e->ty, e->loc);
    return true;
}

static bool hoist_place(TbFn *f, TtExpr *e);

static bool hoist_argument(TbFn *f, TtArg *a, SrcLoc loc) {
    if (a->kind != TT_ARG_VALUE) {
        return tb_refuse(f, UNSUPPORTED, ACCESSORS, loc, "a variadic argument is evaluated ahead of a place");
    }
    TtExpr **slot = &a->expr;
    while (is_to_pointer(*slot)) slot = &(*slot)->as.convert.expr;
    return (*slot)->kind == TT_E_INOUT ? hoist_place(f, (*slot)->as.unary) : hoist(f, slot);
}

static bool hoist_arguments(TbFn *f, TtExpr *e) {
    TtCall *c = &e->as.call;
    TtArg *args = c->arg_count ? ONE_NEW_N(f->cx->arena, TtArg, c->arg_count) : NULL;
    for (uint32_t i = 0; i < c->arg_count; i++) args[i] = c->args[i];
    for (uint32_t i = 0; i < c->arg_count; i++)
        if (!hoist_argument(f, &args[c->order[i]], e->loc)) return false;
    c->args = args;
    return true;
}

/* All that is evaluated to find a place comes before what follows it in the source; the place itself is used after. */
static bool hoist_place(TbFn *f, TtExpr *e) {
    for (;;) {
        TtExpr **base;
        switch (e->kind) {
            case TT_E_VAR:
            case TT_E_PLACEHOLDER: return true;
            case TT_E_MEMBER: base = &e->as.ref.base; break;
            case TT_E_SUBSCRIPT: base = &e->as.call.callee.base; break;
            case TT_E_ELEM: base = &e->as.elem.base; break;
            case TT_E_FORCE: base = &e->as.unary; break;
            case TT_E_CONVERT: base = &e->as.convert.expr; break;
            default: return tb_refuse(f, UNSUPPORTED, TUPLES, e->loc, "an unusual place is found ahead of its use");
        }
        bool is_place = *base && (*base)->lvalue;
        if (!is_place && !hoist(f, base)) return false;
        if (e->kind == TT_E_SUBSCRIPT) return (!is_place || hoist_place(f, *base)) && hoist_arguments(f, e);
        if (!is_place) return true;
        e = *base;
    }
}

/* A variable or a part of one: finding it does nothing. */
static bool is_quiet(TbFn *f, const TtExpr *e) {
    while (e->lvalue && (e->kind == TT_E_ELEM || (e->kind == TT_E_MEMBER && e->as.ref.direct_storage))) {
        e = e->kind == TT_E_ELEM ? e->as.elem.base : e->as.ref.base;
    }
    return may_repeat(f, e) || (e->kind == TT_E_VAR && !e->as.ref.base && dcl_is_in_code(e->as.ref.decl));
}

bool tb_keep_order(TbFn *f, TbOpen *mark, TtExpr **first, TtArg *args, const uint32_t *order, uint32_t count) {
    TbOpen *late = f->opens, *last = late;
    bool quiet = true;
    for (TbOpen *o = late; o != mark; o = o->up) {
        quiet = quiet && is_quiet(f, o->node->as.open.value);
        last = o;
    }
    if (quiet) return true;
    f->opens = mark;
    bool ok = !first || !*first || ((*first)->lvalue ? hoist_place(f, *first) : hoist(f, first));
    for (uint32_t i = 0; ok && i < count; i++) ok = hoist_argument(f, &args[order[i]], late->node->loc);
    last->up = f->opens;
    f->opens = late;
    return ok;
}

static bool find_places(TbFn *f, const AstExpr *e, SrcLoc at, Dest *out) {
    e = tb_core(e);
    out->loc = e->loc;
    if (e->kind == EXPR_WILDCARD) return true;
    if (e->kind != EXPR_TUPLE) {
        out->place = target(f, e, at);
        return out->place && hoist_place(f, out->place);
    }
    out->count = e->as.tuple.elem_count;
    out->parts = ONE_NEW_N(f->cx->arena, Dest, out->count + 1u);
    for (uint32_t i = 0; i < out->count; i++) {
        out->parts[i].label = e->as.tuple.elems[i].label;
        if (!find_places(f, e->as.tuple.elems[i].value, at, &out->parts[i])) return false;
    }
    return true;
}

/* An element of the value on the right, by its way through nested tuples. */
typedef struct Way {
    const struct Way *up;
    uint32_t index;
} Way;

static TtExpr *walk(TbFn *f, const Way *way, uint32_t hole, const Ty *whole, SrcLoc loc) {
    if (!way) return tb_hole(f, hole, whole, loc);
    TtExpr *base = walk(f, way->up, hole, whole, loc);
    if (!base || base->ty->kind != TY_TUPLE || way->index >= base->ty->as.tuple.count) {
        if (base) tb_refuse(f, BUG, TUPLES, loc, "a tuple is assigned to another number of places");
        return NULL;
    }
    TtExpr *e = tb_node(f, TT_E_ELEM, base->ty->as.tuple.elems[way->index].type, loc);
    e->as.elem.base = base;
    e->as.elem.index = way->index;
    return e;
}

typedef struct Exprs { ONE_VEC(TtExpr *) list; } Exprs;

/* Which element of a `value` each part gets: that of its label, where both have one. NULL: refused. */
static const uint32_t *order_of_parts(TbFn *f, const Dest *d, const Ty *value) {
    if (value->kind != TY_TUPLE || value->as.tuple.count != d->count) {
        tb_refuse(f, BUG, TUPLES, d->loc, "a tuple is assigned to another number of places");
        return NULL;
    }
    TyElem *elems = ONE_NEW_N(f->cx->arena, TyElem, d->count);
    for (uint32_t i = 0; i < d->count; i++)
        elems[i] = (TyElem){.label = d->parts[i].label, .type = value->as.tuple.elems[i].type};
    const uint32_t *order = ty_tuple_order(f->cx, value, ty_tuple(f->cx, elems, d->count));
    if (!order) tb_refuse(f, SOURCE, TUPLES, d->loc, "the labels of a tuple are not those of the places it is assigned to");
    return order;
}

/* `ty`: of the value for `d`. */
static bool assign_parts(TbFn *f, const Dest *d, const Way *way, const Ty *ty, const TtExpr *let, Exprs *out) {
    const uint32_t *order = d->count ? order_of_parts(f, d, ty) : NULL;
    if (d->count && !order) return false;
    for (uint32_t i = 0; i < d->count; i++) {
        Way next = {way, order[i]};
        if (!assign_parts(f, &d->parts[i], &next, ty->as.tuple.elems[order[i]].type, let, out)) return false;
    }
    if (!d->place) return true;
    TtExpr *value = walk(f, way, let->as.open.hole, let->as.open.value->ty, d->loc);
    value = tb_convert(f, value, d->place->ty, false);
    if (!value) return false;
    *ONE_PUSH(f->cx->arena, &out->list) = assign_node(f, d->place, value, d->loc);
    return true;
}

static TtExpr *sequence(TbFn *f, const Exprs *all, SrcLoc loc) {
    if (all->list.count == 1) return all->list.items[0];
    TyElem *types = ONE_NEW_N(f->cx->arena, TyElem, all->list.count + 1u);
    for (uint32_t i = 0; i < all->list.count; i++) types[i].type = ty_void(f->cx);
    TtExpr *tuple = tb_node(f, TT_E_TUPLE, ty_tuple(f->cx, types, all->list.count), loc);
    tuple->as.list.items = all->list.items;
    tuple->as.list.count = all->list.count;
    return all->list.count ? unary(f, TT_E_DISCARD, ty_void(f->cx), tuple, loc) : tuple;
}

/* `(a, b.c) = f()`. Measured: the places are found first, then the value, then all are set from left to right. */
static TtExpr *assign_tuple(TbFn *f, const AstExpr *lhs, const AstExpr *rhs, SrcLoc loc) {
    Dest dest = {0};
    if (!find_places(f, lhs, loc, &dest)) return NULL;
    TtExpr *let = tt_expr(f->cx, TT_E_LET, ty_void(f->cx), loc);
    let->as.open.value = tb_value_any(f, rhs);
    let->as.open.hole = tt_new_hole(f->cx);
    Exprs all = {0};
    if (!let->as.open.value || !assign_parts(f, &dest, NULL, let->as.open.value->ty, let, &all)) return NULL;
    let->as.open.body = sequence(f, &all, loc);
    return let;
}

/* What is only moved from one place to another is read where the assignment stands. A local constant is a place as well. */
static TtExpr *moved_at(TtExpr *value, const AstExpr *written, SrcLoc loc) {
    const bool is_var = value && value->kind == TT_E_VAR && !value->as.ref.base && dcl_is_in_code(value->as.ref.decl);
    if (written->kind != EXPR_TUPLE && value && (is_var || value->kind == TT_E_LOAD)) value->loc = loc;
    return value;
}

static TtExpr *assign(TbFn *f, const AstExpr *e) {
    const AstExpr *lhs = tb_core(e->as.op_expr.lhs), *rhs = e->as.op_expr.rhs;
    if (lhs->kind == EXPR_WILDCARD) {
        TtExpr *value = moved_at(tb_value_any(f, rhs), rhs, e->loc);
        return value ? unary(f, TT_E_DISCARD, ty_void(f->cx), value, e->loc) : NULL;
    }
    if (lhs->kind == EXPR_TUPLE) return assign_tuple(f, lhs, rhs, e->loc);
    TtExpr *place = target(f, lhs, e->loc);
    if (!place) return NULL;
    bool is_ref = place->ty->kind == TY_REF;
    const TbGiven outer = f->given;
    const Dcl *storage = place->kind == TT_E_VAR || place->kind == TT_E_MEMBER ? place->as.ref.decl
                       : place->kind == TT_E_SUBSCRIPT ? place->as.call.callee.decl : NULL;
    f->given = (TbGiven){.expr = rhs, .to = storage};
    TtExpr *value = moved_at(tb_value_as(f, rhs, is_ref ? place->ty->as.ref.type : place->ty), rhs, e->loc);
    f->given = outer;
    if (is_ref) value = tb_convert(f, value, place->ty, false);
    return value ? assign_node(f, place, value, e->loc) : NULL;
}

/* ---- Casts and choices ---- */

/* Does the cast go between a Swift type and its Objective-C class? */
static bool cast_bridges(TbFn *f, const Ty *from, const Ty *to, bool *bridges, SrcLoc loc) {
    const Dcl *proto = dcl_known(f->cx, DCL_K_OBJC_BRIDGEABLE);
    bool from_class = ty_is_class(f->cx, from, tb_sig(f)), to_class = ty_is_class(f->cx, to, tb_sig(f));
    *bridges = false;
    if (!proto || from_class == to_class) return true;
    const Conf *conf = NULL;
    TyAnswer a = ty_conforms(f->cx, from_class ? to : from, proto, tb_sig(f), &conf);
    *bridges = a == TY_YES;
    return a != TY_CANNOT_TELL
        || tb_refuse(f, UNKNOWN, CASTS, loc, "it is not known whether a cast bridges to an object");
}

static TtExpr *cast(TbFn *f, const AstExpr *e) {
    StrView op = e->as.cast.op;
    const Ty *ty = type_of(f, e), *to;
    if (!ty) return NULL;
    /* `x as Set`: the checker knows more than what is written. */
    to = sv_eq_cstr(op, "is") ? f->tq->written(f->tq->ctx, e->as.cast.type) : sv_eq_cstr(op, "as?") ? ty_wrapped(f->cx, ty) : ty;
    if (!ty_known(to)) {
        tb_refuse(f, UNKNOWN, CASTS, e->loc, "the type of a cast is not known");
        return NULL;
    }
    if (sv_eq_cstr(op, "as")) return tb_convert(f, tb_value_any(f, e->as.cast.expr), to, true);
    TtExprKind kind = sv_eq_cstr(op, "is") ? TT_E_IS : sv_eq_cstr(op, "as?") ? TT_E_AS_OPT : TT_E_AS_FORCE;
    TtExpr *x = tb_value_any(f, e->as.cast.expr), *n = tb_node(f, kind, ty, e->loc);
    if (x && x->ty->kind == TY_REF) x = tb_convert(f, x, x->ty->as.ref.type, false);
    CastLevels levels;
    if (!x) return NULL;
    if (!cast_levels(f->cx, x->ty, to, kind == TT_E_IS, tb_sig(f), &levels)) {
        tb_refuse(f, UNKNOWN, CASTS, e->loc, "it is not known whether a cast takes an Optional as it is");
        return NULL;
    }
    if (!cast_bridges(f, levels.from, levels.to, &n->as.cast.bridges, e->loc)) return NULL;
    n->as.cast.expr = x;                    /* whole: the lowering asks cast_levels again */
    n->as.cast.to = to;
    return n;
}

static TtExpr *ternary(TbFn *f, const AstExpr *e) {
    const Ty *ty = type_of(f, e);
    if (!ty) return NULL;
    TtExpr *cond = tb_value(f, e->as.ternary.cond), *yes = tb_result(f, e->as.ternary.then_expr, ty);
    TtExpr *no = tb_result(f, e->as.ternary.else_expr, ty);
    if (!cond || !yes || !no) return NULL;
    TtExpr *n = tb_node(f, TT_E_TERNARY, ty, e->loc);
    n->as.ternary.cond = cond;
    n->as.ternary.yes = yes;
    n->as.ternary.no = no;
    return n;
}

static bool fills_self(const TtExpr *x);

/* `try? self.init(...)` inside a failable init fails the enclosing init on throw. */
static TtExpr *try_opt_init(TbFn *f, TtExpr *x, SrcLoc loc) {
    const Dcl *init = f->body->decl;
    if (!init || init->kind != DCL_INIT || !(init->flags & DCL_F_FAILABLE)) {
        tb_refuse(f, SOURCE, ERRORS, loc,
                  "a non-failable initializer cannot use 'try?' to delegate to another initializer");
        return NULL;
    }
    const Dcl *error_proto = dcl_known(f->cx, DCL_K_ERROR);
    if (!error_proto) {
        tb_refuse(f, UNKNOWN, ERRORS, loc, "the protocol Error is not known");
        return NULL;
    }
    const Ty *thrown = ty_exist(f->cx, &error_proto, 1, NULL, false, NULL, 0);
    const Ty *optional = ty_wrapped(f->cx, f->result) ? f->result : ty_optional(f->cx, f->result);
    TtStmt *call = tt_stmt(f->cx, TT_S_EXPR, loc);
    call->as.expr = x;
    TtStmt *ret = tt_stmt(f->cx, TT_S_RETURN, loc);
    ret->as.expr = tb_node(f, TT_E_NIL, optional, loc);
    TtStmt **items = ONE_NEW(f->cx->arena, TtStmt *);
    items[0] = call;
    TtStmt *d = tt_stmt(f->cx, TT_S_DO, loc);
    d->as.do_.items = items;
    d->as.do_.count = 1;
    d->as.do_.thrown = thrown;
    d->as.do_.exhaustive = true;
    TtPat **pats = ONE_NEW(f->cx->arena, TtPat *);
    pats[0] = tb_new_pat(f, TT_P_ANY, thrown, loc);
    TtStmt **body = ONE_NEW(f->cx->arena, TtStmt *);
    body[0] = ret;
    TtClause *c = ONE_NEW(f->cx->arena, TtClause);
    c->pats = pats;
    c->wheres = ONE_NEW(f->cx->arena, TtExpr *);
    c->pat_count = 1;
    c->body = body;
    c->body_count = 1;
    c->place = loc;
    d->as.do_.catches = c;
    d->as.do_.catch_count = 1;
    TtExpr *stmt = tb_node(f, TT_E_STMT, ty_void(f->cx), loc);
    stmt->as.stmt = d;
    return stmt;
}

static TtExpr *try_expr(TbFn *f, const AstExpr *e) {
    bool is_opt = sv_eq_cstr(e->as.try_expr.qualifier, "?"), is_force = sv_eq_cstr(e->as.try_expr.qualifier, "!");
    TtExpr *x = tb_value_any(f, e->as.try_expr.expr);
    if (!x) return NULL;
    if (!is_opt) return unary(f, is_force ? TT_E_TRY_FORCE : TT_E_TRY, x->ty, x, e->loc);
    if (fills_self(x)) return try_opt_init(f, x, e->loc);
    const Ty *ty = type_of(f, e);
    x = ty ? tb_convert(f, x, ty, false) : NULL;
    return x ? unary(f, TT_E_TRY_OPT, ty, x, e->loc) : NULL;
}

/* ---- Tuples and collections ---- */

static TtExpr *tuple(TbFn *f, const AstExpr *e) {
    const Ty *ty = type_of(f, e);
    uint32_t count = e->as.tuple.elem_count;
    if (!ty) return NULL;
    if (ty->kind != TY_TUPLE || ty->as.tuple.count != count) {
        tb_refuse(f, UNKNOWN, TUPLES, e->loc, "a tuple has another type than its elements make");
        return NULL;
    }
    TtExpr *n = tb_node(f, TT_E_TUPLE, ty, e->loc), **items = count ? ONE_NEW_N(f->cx->arena, TtExpr *, count) : NULL;
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) {
        items[i] = tb_value_as(f, e->as.tuple.elems[i].value, ty->as.tuple.elems[i].type);
        ok = items[i] && ok;
    }
    n->as.list.items = items;
    n->as.list.count = count;
    return ok ? n : NULL;
}

/* What the items of a collection literal are converted to. *key NULL: an array. */
static bool item_types(TbFn *f, const TtExpr *n, bool is_dict, const Ty **key, const Ty **value) {
    const Ty *t = n->ty, *param = NULL;
    *key = *value = NULL;
    if (!n->as.list.conf) {
        uint32_t wanted = is_dict ? 2 : 1;
        if (t->kind == TY_NOMINAL && t->as.nominal.arg_count == wanted) {
            *key = is_dict ? t->as.nominal.args[0] : NULL;
            *value = t->as.nominal.args[wanted - 1];
        }
    } else {
        t = dcl_type(f->cx, n->as.list.init.decl);
        if (ty_known(t)) t = ty_subst(f->cx, t, n->as.list.init.subs, tb_sig(f));
        if (ty_known(t) && t->kind == TY_FUNC && t->as.func.param_count == 1) param = t->as.func.params[0].type;
        if (param && !is_dict) *value = param;
        if (param && is_dict && param->kind == TY_TUPLE && param->as.tuple.count == 2) {
            *key = param->as.tuple.elems[0].type;
            *value = param->as.tuple.elems[1].type;
        }
    }
    return *value || tb_refuse(f, UNKNOWN, COLLECTIONS, n->loc, "the element type of a collection is not known");
}

static TtExpr *collection(TbFn *f, const AstExpr *e) {
    const TqLiteral *lit = f->tq->literal(f->tq->ctx, e);
    bool is_dict = e->kind == EXPR_DICT, ok = true;
    if (!lit || !ty_known(lit->type)) {
        tb_refuse(f, UNKNOWN, COLLECTIONS, e->loc, "the type of a collection is not known");
        return NULL;
    }
    TtExpr *n = tb_node(f, is_dict ? TT_E_DICT : TT_E_ARRAY, lit->type, e->loc);
    const Dcl *plain = dcl_known(f->cx, is_dict ? DCL_K_DICTIONARY : DCL_K_ARRAY);
    if (!plain || lit->type->kind != TY_NOMINAL || lit->type->as.nominal.decl != plain) {
        if (!lit->conf) {
            tb_refuse(f, UNKNOWN, COLLECTIONS, e->loc, "the conformance of a collection to its literal is not known");
            return NULL;
        }
        n->as.list.conf = lit->conf;
        if (!literal_init(f, lit, e->loc, &n->as.list.init)) return NULL;
    }
    const Ty *key, *value;
    if (!item_types(f, n, is_dict, &key, &value)) return NULL;
    uint32_t count = is_dict ? 2 * e->as.dict.elem_count : e->as.array.elem_count;
    TtExpr **items = count ? ONE_NEW_N(f->cx->arena, TtExpr *, count) : NULL;
    for (uint32_t i = 0; i < count; i++) {
        const AstDictElem *pair = is_dict ? &e->as.dict.elems[i / 2] : NULL;
        const AstExpr *x = !pair ? e->as.array.elems[i] : i & 1 ? pair->value : pair->key;
        items[i] = tb_value_as(f, x, pair && !(i & 1) ? key : value);
        ok = items[i] && ok;
    }
    n->as.list.items = items;
    n->as.list.count = count;
    return ok ? n : NULL;
}

/* ---- All expressions ---- */

/* An operand that stays as it is and only gets a mark. */
static TtExpr *marked(TbFn *f, const AstExpr *e, TtExprKind kind) {
    const AstExpr *inner = e->as.unary.inner;
    TtExpr *x = kind == TT_E_CONSUME ? tb_link(f, inner) : tb_value_any(f, inner);
    return x ? unary(f, kind, x->ty, x, e->loc) : NULL;
}

static TtExpr *pack(TbFn *f, const AstExpr *e, TtExprKind kind) {
    const Ty *ty = type_of(f, e);
    if (ty && kind == TT_E_PACK_EACH && ty_is(ty, TY_METATYPE)) return tb_node(f, TT_E_TYPE, ty, e->loc);
    TtExpr *x = !ty ? NULL : kind == TT_E_PACK_EACH ? tb_expr(f, e->as.unary.inner) : tb_value(f, e->as.unary.inner);
    return x ? unary(f, kind, ty, x, e->loc) : NULL;
}

static TtExpr *self_expr(TbFn *f, const AstExpr *e) {
    const TqRef *r = f->tq->ref(f->tq->ctx, e);
    if (r && r->decl && r->decl->kind == DCL_FUNC) return tb_ref(f, r, e, NULL, e->loc);
    const Ty *ty = type_of(f, e);
    return ty ? tb_self(f, r ? r->decl : NULL, ty, e->loc) : NULL;
}

static TtExpr *link(TbFn *f, const AstExpr *e) {
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_BOOL: case EXPR_NIL: case EXPR_REGEX:
            return literal(f, e);
        case EXPR_IDENT:
        case EXPR_IMPLICIT_MEMBER: return tb_ref(f, f->tq->ref(f->tq->ctx, e), e, NULL, e->loc);
        case EXPR_SELF: return self_expr(f, e);
        case EXPR_MEMBER: return member(f, e);
        case EXPR_OPTIONAL_CHAIN: return unwrap(f, e, TT_E_OPT_BIND);
        case EXPR_FORCE_UNWRAP: return unwrap(f, e, TT_E_FORCE);
        case EXPR_CALL:
            if (e->as.call.arg_count && !e->as.call.args[0].value) return tb_expr(f, e->as.call.callee);     /* `f(a:)` */
            return tb_call(f, e);
        case EXPR_SPECIALIZE: return full_name_ref(f, e, e->as.specialize.base);
        case EXPR_PREFIX: {
            TtExpr *lit = negative_literal(f, e);
            return lit ? lit : tb_call(f, e);
        }
        case EXPR_SUBSCRIPT:
        case EXPR_POSTFIX:
        case EXPR_BINARY: return tb_call(f, e);
        case EXPR_ASSIGN: return sv_eq_cstr(e->as.op_expr.op, "=") ? assign(f, e) : tb_call(f, e);
        case EXPR_TERNARY: return ternary(f, e);
        case EXPR_CAST: return cast(f, e);
        case EXPR_TRY: return try_expr(f, e);
        case EXPR_AWAIT: return marked(f, e, TT_E_AWAIT);
        case EXPR_CONSUME: return marked(f, e, TT_E_CONSUME);
        case EXPR_COPY: return marked(f, e, TT_E_COPY);
        case EXPR_UNSAFE: return tb_expr(f, e->as.unary.inner);
        case EXPR_EACH: return pack(f, e, TT_E_PACK_EACH);
        case EXPR_REPEAT: return pack(f, e, TT_E_PACK_EXPAND);
        case EXPR_CLOSURE: return tb_closure(f, e);
        case EXPR_TUPLE: return is_paren(e) ? tb_expr(f, e->as.tuple.elems[0].value) : tuple(f, e);
        case EXPR_ARRAY:
        case EXPR_DICT: return collection(f, e);
        case EXPR_KEYPATH: return tb_keypath(f, e);
        case EXPR_POUND_EXPR: return pound(f, e);
        case EXPR_IF:
        case EXPR_SWITCH:
        case EXPR_DO: {
            const Ty *ty = type_of(f, e);
            return ty ? tb_stmt_value(f, e->as.stmt_expr.stmt, ty) : NULL;
        }
        case EXPR_STRING_INTERP:
            tb_refuse(f, UNKNOWN, INTERPOLATION, e->loc, "the calls that build an interpolated string are not known");
            return NULL;
        case EXPR_IF_CONFIG:
            tb_refuse(f, BUG, BASE, e->loc, "a `#if` is left in the source");
            return NULL;
        case EXPR_INOUT:
            tb_refuse(f, UNSUPPORTED, ACCESSORS, e->loc, "`&` stands somewhere else than in front of an argument");
            return NULL;
        case EXPR_ERROR: case EXPR_SUPER: case EXPR_WILDCARD: case EXPR_TYPE: break;
    }
    tb_refuse(f, SOURCE, BASE, e->loc, "something stands here that is no value");
    return NULL;
}

/* `N` or `Ring<3>.N`: the value of a value parameter. */
static TtExpr *type_value(TbFn *f, const Ty *value, SrcLoc loc) {
    const Dcl *number = dcl_known(f->cx, DCL_K_INT);
    if (!number) return NULL;
    TtExpr *type = tb_node(f, TT_E_TYPE, ty_metatype(f->cx, value), loc);
    return unary(f, TT_E_TYPE_VALUE, ty_nominal(f->cx, number, NULL, 0), type, loc);
}

TtExpr *tb_link(TbFn *f, const AstExpr *e) {
    TbOpen *mark = f->opens;
    const Ty *value = value_param(f, e);
    if (value) return type_value(f, value, e->loc);
    const AstExpr *replaced = f->tq->replaced(f->tq->ctx, e);
    if (replaced && replaced != e && e->kind != EXPR_POUND_EXPR) {
        if (e->kind == EXPR_STRING_INTERP && !one_use(f->cx, ONE_TREE, ONE_CAP_INTERPOLATION, e->loc)) return NULL;
        return tb_link(f, replaced);
    }
    if (e->fold_error) {
        tb_refuse(f, SOURCE, BASE, e->loc, "the operators of an expression have no clear order");
        return NULL;
    }
    /* Diagnostics for a metatype point to the type, before the optional `.self`. */
    TtExpr *x;
    if (tb_is_type_expr(f, e)) {
        const AstExpr *name = tb_is_self_member(e) ? e->as.member.base : e;
        x = tb_type_value(f, f->tq->type(f->tq->ctx, e), tt_place(name));
    } else x = link(f, e);
    /* A bound method captures the unwrapped base. Its inferred sendability is on the payload of the chain. */
    if (f->bound && x && x->kind == TT_E_FUNC && ty_is(x->ty, TY_FUNC) && !x->ty->as.func.sendable) {
        const Ty *seen = f->tq->type(f->tq->ctx, e);
        const Ty *payload = seen ? ty_wrapped(f->cx, seen) : NULL;
        if (ty_is(payload, TY_FUNC) && payload->as.func.sendable) {
            TyFunc fn = x->ty->as.func;
            fn.sendable = true;
            if (ty_func(f->cx, &fn) == payload) x->ty = payload;
        }
    }
    if (!x) f->opens = mark;
    if (!x || x->lvalue || f->opens == mark) return x;
    /* What reading it does, waiting or throwing, happens while the box is open. */
    return close_opens(f, mark, e, tb_border(f, tb_core(e), x));
}

/* `a?.b`: nil if a link found nil, else the last value, wrapped. */
static TtExpr *end_chain(TbFn *f, const AstExpr *e, TbOpen *mark, TtExpr *x) {
    x = close_opens(f, mark, e, tb_read(f, tb_core(e), x));
    if (x && !ty_wrapped(f->cx, x->ty)) x = tb_convert(f, x, ty_optional(f->cx, x->ty), false);
    return x ? unary(f, TT_E_OPT_SCOPE, x->ty, x, e->loc) : NULL;
}

/* `super.init(x)` and `self.init(x)`, also behind `try`, `try?`, `try!`, `await`, `!`, opened existentials and
 * actor-holding lets: it fills the object that is there. */
static bool fills_self(const TtExpr *x) {
    while (x) {
        if (x->kind == TT_E_TRY || x->kind == TT_E_TRY_FORCE || x->kind == TT_E_TRY_OPT || x->kind == TT_E_AWAIT || x->kind == TT_E_FORCE) {
            x = x->as.unary;
        } else if (x->kind == TT_E_OPEN || x->kind == TT_E_LET) {
            x = x->as.open.body;
        } else {
            break;
        }
    }
    if (x && x->kind == TT_E_STMT && x->as.stmt && x->as.stmt->kind == TT_S_DO &&
        x->as.stmt->as.do_.count == 1 && x->as.stmt->as.do_.items[0]->kind == TT_S_EXPR) {
        return fills_self(x->as.stmt->as.do_.items[0]->as.expr);
    }
    return x && x->kind == TT_E_CALL && x->as.call.callee.decl && x->as.call.callee.decl->kind == DCL_INIT
        && !x->as.call.callee.allocating;
}

/* The checker may omit dynamic Self where a call on a class receiver keeps it. */
static bool same_without_self(const Ty *want, const Ty *have) {
    if (want == have) return true;
    if (!want || !have || !(have->flags & TY_HAS_SELF)) return false;
    if (have->kind == TY_SELF) return want == have->as.inner;
    if (want->kind != have->kind) return false;
    switch (have->kind) {
        case TY_NOMINAL:
            if (want->as.nominal.decl != have->as.nominal.decl ||
                want->as.nominal.arg_count != have->as.nominal.arg_count) return false;
            for (uint32_t i = 0; i < have->as.nominal.arg_count; i++)
                if (!same_without_self(want->as.nominal.args[i], have->as.nominal.args[i])) return false;
            return true;
        case TY_TUPLE:
            if (want->as.tuple.count != have->as.tuple.count) return false;
            for (uint32_t i = 0; i < have->as.tuple.count; i++)
                if (!sv_eq(want->as.tuple.elems[i].label, have->as.tuple.elems[i].label) ||
                    !same_without_self(want->as.tuple.elems[i].type, have->as.tuple.elems[i].type)) return false;
            return true;
        case TY_METATYPE:
        case TY_EXIST_META:
            return same_without_self(want->as.inner, have->as.inner);
        default:
            return false;
    }
}

/* The checker and the builder must see the same type. Behind `some P` one of them may name the hidden one, and the
 * checker may say which object an init fills where the tree has `()`. */
static TtExpr *agreed(TbFn *f, const AstExpr *e, TtExpr *x) {
    const Ty *want = type_of(f, e), *have = x->ty->kind == TY_REF ? x->ty->as.ref.type : x->ty;
    if (!want) return NULL;
    if (want != have && fills_self(x)) return x;
    /* A closure for its caller's actor is converted already (tb_closure). */
    if (want != have && tb_core(e)->kind == EXPR_CLOSURE && have->kind == TY_FUNC && have->as.func.iso == TY_ISO_CALLER) return x;
    if (want != have && (have->flags & TY_HAS_SELF) && !(want->flags & TY_HAS_SELF) && same_without_self(want, have)) return x;
    if (want == have || (want->flags | have->flags) & TY_HAS_OPAQUE) return x;
    tb_refuse(f, BUG, BASE, e->loc, "checker and tree builder see different types for an expression: %s and %s",
              ty_str(f->cx, want), ty_str(f->cx, have));
    return NULL;
}

TtExpr *tb_expr(TbFn *f, const AstExpr *e) {
    if (!e) return NULL;
    bool bound = f->bound;
    TbOpen *mark = f->opens;
    f->bound = false;
    TtExpr *x = tb_link(f, e);
    if (x && f->bound) x = end_chain(f, e, mark, x);
    else if (x && f->opens != mark) x = close_opens(f, mark, e, tb_read(f, tb_core(e), x));
    f->bound = bound;
    f->opens = mark;
    return x ? agreed(f, e, x) : NULL;
}
