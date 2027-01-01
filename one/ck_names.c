/* ck_names.c: names that are declared twice, in a module, in a type with its extensions, in a parameter list or a body, and
 * raw values that two cases share. */
#include "ck.h"
#include "dcl_in.h"
#include "dcl_lists.h"
#include "desugar.h"

#include <string.h>

/* ---- What two declarations have in common ---- */

typedef enum Sort { SORT_TYPE = 0, SORT_VAR, SORT_FUNC, SORT_CASE, SORT_NONE } Sort;

static Sort sort_of(const Dcl *d) {
    switch (d->kind) {
        case DCL_STRUCT: case DCL_ENUM: case DCL_CLASS: case DCL_ACTOR: case DCL_PROTOCOL: case DCL_TYPEALIAS: case DCL_ASSOC:
            return SORT_TYPE;
        case DCL_VAR: return SORT_VAR;
        case DCL_FUNC: case DCL_INIT: case DCL_SUBSCRIPT: return SORT_FUNC;
        case DCL_CASE: return SORT_CASE;
        default: return SORT_NONE;
    }
}

static uint32_t label_count(const Dcl *d) {
    return d->kind == DCL_CASE ? d->ast->as.enum_case.elems[d->sub].assoc_count : d->ast->as.func_decl.param_count;
}

static StrView label_at(const Dcl *d, uint32_t i) {
    return dcl_label(d, d->kind == DCL_CASE ? &d->ast->as.enum_case.elems[d->sub].assoc_params[i] : &d->ast->as.func_decl.params[i]);
}

static bool same_labels(const Dcl *a, const Dcl *b) {
    if (label_count(a) != label_count(b)) return false;
    for (uint32_t i = 0; i < label_count(a); i++)
        if (!sv_eq(label_at(a, i), label_at(b, i))) return false;
    return true;
}

/* The generic signature belongs to the type: `f` in `extension G where T == Int` is another one. */
static bool same_sig(OneCx *cx, const Dcl *a, const Dcl *b, bool *known) {
    const GenSig *x = NULL, *y = NULL;
    *known = dcl_sig(cx, a, &x) && dcl_sig(cx, b, &y);
    return x == y;
}

/* `some P` twice, with the same name for P. Each is a type of its own, but no use tells them apart. */
static bool same_opaque(OneCx *cx, const Dcl *a, const Dcl *b) {
    const AstType *x = a->kind == DCL_FUNC && a->ast ? a->ast->as.func_decl.ret_type : NULL, *y = b->kind == DCL_FUNC && b->ast ? b->ast->as.func_decl.ret_type : NULL;
    if (!x || !y || x->kind != TYPE_OPAQUE || y->kind != TYPE_OPAQUE) return false;
    x = x->as.unary.inner;
    y = y->as.unary.inner;
    if (x->kind != TYPE_NAMED || y->kind != TYPE_NAMED || x->as.named.generic_arg_count || y->as.named.generic_arg_count) return false;
    const Dcl *p = dcl_type_written(cx, x, a, dcl_rec(a)->in, false);
    return p && p == dcl_type_written(cx, y, b, dcl_rec(b)->in, false);
}

/* What no overload can be told apart by does not count: throws, isolation, @Sendable. */
static bool same_type(OneCx *cx, const Dcl *a, const Dcl *b, bool *known) {
    const DclParam *x, *y;
    uint32_t n, m;
    const Ty *s = dcl_type(cx, a), *t = dcl_type(cx, b);
    *known = ty_known(s) && ty_known(t) && s->kind == TY_FUNC && t->kind == TY_FUNC && dcl_params(cx, a, &x, &n) && dcl_params(cx, b, &y, &m);
    if (!*known || n != m) return false;
    if (a->kind == DCL_FUNC && s->as.func.async != t->as.func.async) return false;
    if (a->kind != DCL_INIT && s->as.func.result != t->as.func.result && !same_opaque(cx, a, b)) return false;
    for (uint32_t i = 0; i < n; i++)
        if (dcl_escaping(cx, x[i].type) != dcl_escaping(cx, y[i].type) || x[i].variadic != y[i].variadic ||
            x[i].autoclosure != y[i].autoclosure || (x[i].own == TY_OWN_INOUT) != (y[i].own == TY_OWN_INOUT)) return false;
    return true;
}

/* One of them holds only for some versions: then both may stand. */
static bool has_versions(const Dcl *d) {
    const AstAttrList attrs = dcl_attrs(d);
    for (uint32_t i = 0; i < attrs.count; i++)
        if (sv_eq_cstr(attrs.items[i].name, "@available") || sv_eq_cstr(attrs.items[i].name, "@_disfavoredOverload")) return true;
    return false;
}

static bool is_async(const Dcl *d) { return sort_of(d) == SORT_FUNC && d->flags & DCL_F_ASYNC; }

static bool conflict(OneCx *cx, const Dcl *a, const Dcl *b) {
    const Sort s = sort_of(a), t = sort_of(b);
    if ((a->flags ^ b->flags) & DCL_F_STATIC && s != SORT_TYPE && t != SORT_TYPE && s != SORT_CASE && t != SORT_CASE) return false;
    /* A type and a case belong to the type itself, as what is static does. */
    if ((s == SORT_TYPE || s == SORT_CASE) && (t == SORT_VAR || t == SORT_FUNC) && b->parent->kind != DCL_MODULE && !(b->flags & DCL_F_STATIC)) return false;
    if ((t == SORT_TYPE || t == SORT_CASE) && (s == SORT_VAR || s == SORT_FUNC) && a->parent->kind != DCL_MODULE && !(a->flags & DCL_F_STATIC)) return false;
    if (has_versions(a) || has_versions(b)) return false;
    if (is_async(a) != is_async(b)) return false;                            /* the place of a use tells them apart */
    if ((dcl_mods(a) ^ dcl_mods(b)) & (MOD_PREFIX | MOD_POSTFIX)) return false;
    bool known = false;
    const bool a_labels = s == SORT_FUNC || (s == SORT_CASE && a->ast->as.enum_case.elems[a->sub].has_assoc_params);
    const bool b_labels = t == SORT_FUNC || (t == SORT_CASE && b->ast->as.enum_case.elems[b->sub].has_assoc_params);
    if (a_labels != b_labels) {
        const Dcl *with = a_labels ? a : b;
        /* `var f` beside `f(x:)` is right, beside `f()` it is not. */
        if ((s == SORT_VAR || t == SORT_VAR) && label_count(with)) return false;
    } else if (a_labels && !same_labels(a, b)) {
        return false;
    }
    if (s == SORT_CASE && t == SORT_CASE) return true;
    if (s != t) return !((s == SORT_CASE && t == SORT_FUNC) || (s == SORT_FUNC && t == SORT_CASE));     /* those may differ in their types */
    if (!same_sig(cx, a, b, &known) || !known) return false;
    return s != SORT_FUNC || (same_type(cx, a, b, &known) && known);
}

/* ---- One table for each scope ---- */

typedef struct Name { StrView name; const Dcl *d; uint32_t next; } Name;            /* next: index + 1 */
typedef struct Names { ONE_VEC(Name) all; uint32_t *heads, cap; } Names;

static void open_names(OneCx *cx, Names *n, uint32_t count) {
    n->cap = 16;
    while (n->cap < count * 2) n->cap *= 2;
    n->heads = ONE_NEW_N(cx->scratch, uint32_t, n->cap);
}

static bool hides_from(const Dcl *a, const Dcl *b) { return a->file != b->file && a->access <= DCL_FILEPRIVATE; }

/* Of two in one file the later one is wrong. Of two in different files it is the one that sees the other: the hidden one, or
 * that in the file that comes first. */
static bool is_wrong_one(const Dcl *d, const Dcl *other) {
    if (d->file == other->file) return d->loc.offset > other->loc.offset;
    if (hides_from(other, d)) return false;
    return hides_from(d, other) || d->file < other->file;
}

static const char *title(OneCx *cx, const Dcl *d) {
    const char *full = one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr);
    if (sort_of(d) != SORT_FUNC && !(d->kind == DCL_CASE && d->ast->as.enum_case.elems[d->sub].has_assoc_params)) return full;
    full = one_printf(cx->arena, "%s(", full);
    for (uint32_t i = 0; i < label_count(d); i++) {
        const StrView label = label_at(d, i);
        full = one_printf(cx->arena, "%s%.*s:", full, label.len ? (int)label.len : 1, label.len ? label.ptr : "_");
    }
    return one_printf(cx->arena, "%s)", full);
}

static void add_name(OneCx *cx, Names *n, const Dcl *d) {
    if (sort_of(d) == SORT_NONE || !d->ast || (d->flags & DCL_F_IMPLICIT) || !d->name.len || dcl_rec(d)->local) return;
    const uint32_t at = sv_hash(d->name) & (n->cap - 1);
    *ONE_PUSH(cx->scratch, &n->all) = (Name){d->name, d, n->heads[at]};
    n->heads[at] = n->all.count;
}

/* Only the declarations of this file are said to be wrong; another file says it of its own. */
static void compare(OneCx *cx, const Names *n) {
    for (uint32_t i = 0; i < n->all.count; i++) {
        const Dcl *d = n->all.items[i].d;
        if (d->file != cx->file || !ck_is_written(cx, d)) continue;
        for (uint32_t k = n->heads[sv_hash(d->name) & (n->cap - 1)]; k; k = n->all.items[k - 1].next) {
            const Dcl *o = n->all.items[k - 1].d;
            if (o == d || !sv_eq(o->name, d->name) || !is_wrong_one(d, o)) continue;
            if (!conflict(cx, d, o)) continue;
            (void)ck_error(cx, ck_loc(cx, d), "invalid_redecl", "invalid redeclaration of '%s'", title(cx, d));
            break;
        }
    }
}

static void check_module(OneCx *cx) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < cx->module->file_count; i++) {
        const DclFile *f = dcl_file_of(cx, i);
        count += f ? f->top.count : 0;
    }
    Names n = {0};
    open_names(cx, &n, count);
    for (uint32_t i = 0; i < cx->module->file_count; i++) {
        const DclFile *f = dcl_file_of(cx, i);
        for (uint32_t k = 0; f && k < f->top.count; k++)
            if (f->top.items[k]->kind != DCL_EXTENSION) add_name(cx, &n, f->top.items[k]);
    }
    compare(cx, &n);
}

/* ---- Raw values ---- */

/* The text of a literal without what does not count: `1_000`, `0x3e8`. Numbers go by value, up to 64 bits. */
typedef struct Raw { enum { RAW_UNKNOWN = 0, RAW_INT, RAW_TEXT } kind; uint64_t size; bool minus; StrView text; } Raw;

static Raw raw_of(const AstExpr *e) {
    bool minus = false;
    if (e && e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-")) {
        minus = true;
        e = e->as.op_expr.rhs;
    }
    if (!e) return (Raw){0};
    if (e->kind == EXPR_STRING && !minus) return (Raw){.kind = RAW_TEXT, .text = e->as.lit};
    if (e->kind != EXPR_INT) return (Raw){0};
    const StrView t = e->as.lit;
    uint64_t value = 0;
    uint32_t i = 0, base = 10;
    if (t.len > 2 && t.ptr[0] == '0' && (t.ptr[1] == 'x' || t.ptr[1] == 'b' || t.ptr[1] == 'o')) {
        base = t.ptr[1] == 'x' ? 16 : t.ptr[1] == 'b' ? 2 : 8;
        i = 2;
    }
    for (; i < t.len; i++) {
        const char c = t.ptr[i];
        if (c == '_') continue;
        const uint32_t digit = c >= '0' && c <= '9' ? (uint32_t)(c - '0') : c >= 'a' && c <= 'f' ? (uint32_t)(c - 'a') + 10
                               : c >= 'A' && c <= 'F' ? (uint32_t)(c - 'A') + 10 : 99;
        if (digit >= base || value > (UINT64_MAX - digit) / base) return (Raw){0};
        value = value * base + digit;
    }
    return (Raw){.kind = RAW_INT, .size = value, .minus = minus && value};
}

static uint32_t raw_hash(const Raw *r) {
    return r->kind == RAW_TEXT ? sv_hash(r->text) : (uint32_t)((r->size * 0x9E3779B97F4A7C15u) >> 32) ^ r->minus;
}

/* A case without a value has its name, or one more than the case before it. */
static void check_raw_values(OneCx *cx, const Dcl *type) {
    const DclBody *b = dcl_rec(type)->body;
    bool raw = false;
    if (!dcl_has_raw_type(cx, type, &raw)) return;
    for (uint32_t i = 0; !raw && i < b->members.count; i++) {
        const Dcl *d = b->members.items[i];
        const AstExpr *written = d->kind == DCL_CASE && d->ast ? d->ast->as.enum_case.elems[d->sub].raw_value : NULL;
        if (written && ck_is_written(cx, d))
            (void)ck_error(cx, ck_loc(cx, d), "enum_raw_value_without_raw_type", "enum case cannot have a raw value if the enum does not have a raw type");
    }
    if (!raw || !type->ast->as.type_decl.inherit_count) return;
    const Dcl *of = dcl_inherited(cx, type->ast->as.type_decl.inherits[0], type);     /* it stands first */
    const bool text = dcl_is_known(cx, of, DCL_K_STRING);
    uint32_t cap = 16;
    while (cap < b->members.count * 2) cap *= 2;
    typedef struct Slot { Raw raw; bool used; } Slot;
    Slot *slots = ONE_NEW_N(cx->scratch, Slot, cap);
    Raw last = {.kind = RAW_INT, .size = 1, .minus = true};
    for (uint32_t i = 0; i < b->members.count; i++) {
        const Dcl *d = b->members.items[i];
        if (d->kind != DCL_CASE || !d->ast) continue;
        const AstExpr *written = d->ast->as.enum_case.elems[d->sub].raw_value;
        Raw r = {0};
        if (written) r = raw_of(written);
        else if (text) r = (Raw){.kind = RAW_TEXT, .text = d->name};
        else if (last.kind == RAW_INT)
            r = last.minus ? (Raw){.kind = RAW_INT, .size = last.size - 1, .minus = last.size > 1} : (Raw){.kind = RAW_INT, .size = last.size + 1};
        last = r;
        if (r.kind == RAW_UNKNOWN) continue;
        uint32_t at = raw_hash(&r) & (cap - 1);
        while (slots[at].used && !(slots[at].raw.kind == r.kind && slots[at].raw.minus == r.minus &&
                                   (r.kind == RAW_TEXT ? sv_eq(slots[at].raw.text, r.text) : slots[at].raw.size == r.size))) at = (at + 1) & (cap - 1);
        if (slots[at].used && ck_is_written(cx, d))
            (void)ck_error(cx, written ? written->loc : ck_loc(cx, d), "enum_raw_value_not_unique", "raw value for enum case is not unique");
        slots[at] = (Slot){r, true};
    }
}

/* Another module may have a member of that name: ours is another one. */
static bool from_here(const Dcl *ext) { return ext->file != UINT32_MAX && !dcl_from_image(ext); }

static void check_type(OneCx *cx, const Dcl *type) {
    const DclBody *b = dcl_rec(type)->body;
    const bool own_type = from_here(type);
    uint32_t count = own_type ? b->members.count : 0;
    for (uint32_t i = 0; i < b->extensions.count; i++) count += from_here(b->extensions.items[i]) ? dcl_rec(b->extensions.items[i])->body->members.count : 0;
    if (count > 1) {
        Names n = {0};
        open_names(cx, &n, count);
        if (own_type)
            for (uint32_t i = 0; i < b->members.count; i++) add_name(cx, &n, b->members.items[i]);
        const uint32_t own = n.all.count;
        for (uint32_t i = 0; i < b->extensions.count; i++) {
            if (!from_here(b->extensions.items[i])) continue;
            const DclBody *e = dcl_rec(b->extensions.items[i])->body;
            for (uint32_t k = 0; k < e->members.count; k++) add_name(cx, &n, e->members.items[k]);
        }
        /* A requirement and the member of an extension that satisfies it have one name. */
        if (type->kind == DCL_PROTOCOL && own && n.all.count > own) {
            Names ext = {0};
            open_names(cx, &ext, n.all.count - own);
            for (uint32_t i = own; i < n.all.count; i++) add_name(cx, &ext, n.all.items[i].d);
            compare(cx, &ext);
            Names requirements = {0};
            open_names(cx, &requirements, own);
            for (uint32_t i = 0; i < own; i++) add_name(cx, &requirements, n.all.items[i].d);
            n = requirements;
        }
        compare(cx, &n);
    }
    if (type->kind == DCL_ENUM && type->file == cx->file && type->ast) check_raw_values(cx, type);
}

/* ---- Parameters and bodies ---- */

static void check_params(OneCx *cx, const AstParam *params, uint32_t count) {
    for (uint32_t i = 1; i < count; i++) {
        const AstIdent *a = &params[i].name;
        if (!a->name.len || sv_eq_cstr(a->name, "_") || !a->loc.line) continue;
        for (uint32_t k = 0; k < i; k++) {
            if (!sv_eq(params[k].name.name, a->name)) continue;
            (void)ck_error(cx, a->loc, "invalid_redecl", "invalid redeclaration of '%.*s'", (int)a->name.len, a->name.ptr);
            break;
        }
    }
}

static void check_generics(OneCx *cx, const AstGenericClause *g) {
    for (uint32_t i = 1; i < g->param_count; i++) {
        const AstIdent *a = &g->params[i].name;
        for (uint32_t k = 0; k < i; k++) {
            if (!sv_eq(g->params[k].name.name, a->name)) continue;
            (void)ck_error(cx, a->loc, "invalid_redecl", "invalid redeclaration of '%.*s'", (int)a->name.len, a->name.ptr);
            break;
        }
    }
}

typedef struct Local { StrView name; SrcLoc loc; const AstDecl *func; bool guard; } Local;   /* bound by `guard let`; a function */
typedef ONE_VEC(Local) Locals;

static void add_pattern(OneCx *cx, Locals *to, const AstPattern *p, bool guard) {
    if (!p) return;
    switch (p->kind) {
        case PAT_IDENT: *ONE_PUSH(cx->scratch, to) = (Local){.name = p->as.ident.name, .loc = p->loc, .guard = guard}; return;
        case PAT_VALUE_BINDING: add_pattern(cx, to, p->as.binding.inner, guard); return;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) add_pattern(cx, to, p->as.tuple.elems[i].pat, guard);
            return;
        case PAT_OPTIONAL: add_pattern(cx, to, p->as.optional.inner, guard); return;
        case PAT_ENUM_CASE: add_pattern(cx, to, p->as.enum_case.sub_pat, guard); return;
        default: return;
    }
}

/* Two functions without parameters and generics that give back the same, as far as that can be read. The effects tell
 * them apart by `async` only. */
static bool same_function(const AstDecl *a, const AstDecl *b) {
    const AstType *x = a->as.func_decl.ret_type, *y = b->as.func_decl.ret_type;
    if (a->as.func_decl.param_count || b->as.func_decl.param_count || a->as.func_decl.generics.param_count || b->as.func_decl.generics.param_count) return false;
    if ((a->mods ^ b->mods) & MOD_ASYNC || a->attrs.count || b->attrs.count) return false;
    if (!x || !y) return !x && !y;
    return x->kind == TYPE_NAMED && y->kind == TYPE_NAMED && !x->as.named.base && !y->as.named.base && !x->as.named.generic_arg_count &&
           !y->as.named.generic_arg_count && sv_eq(x->as.named.name.name, y->as.named.name.name);
}

/* What `guard let` binds hides an earlier name, but no later one may be declared. A function beside a value is left open. */
static bool is_twice(const Local *before, const Local *l) {
    if (l->guard) return false;
    if (before->func || l->func) return before->func && l->func && same_function(before->func, l->func);
    return true;
}

/* The names that one list of statements declares. Functions may share one, if their types differ. */
static void check_block(OneCx *cx, AstStmt *const *body, uint32_t count) {
    Locals here = {0};
    for (uint32_t i = 0; i < count; i++) {
        const AstStmt *s = body[i];
        if (s && (s->kind == STMT_GUARD || s->kind == STMT_WHILE)) ck_note_reached(cx, body, i, count);
        if (s && s->kind == STMT_GUARD)
            for (uint32_t k = 0; k < s->as.if_stmt.cond_count; k++) add_pattern(cx, &here, s->as.if_stmt.conds[k].pattern, true);
        if (!s || s->kind != STMT_DECL || !s->as.decl) continue;
        const AstDecl *d = s->as.decl;
        switch (d->kind) {
            case DECL_VAR: case DECL_LET:
                for (uint32_t b = 0; b < d->as.var_decl.binding_count; b++) add_pattern(cx, &here, d->as.var_decl.bindings[b].pattern, false);
                break;
            case DECL_FUNC: *ONE_PUSH(cx->scratch, &here) = (Local){.name = d->as.func_decl.name.name, .loc = d->as.func_decl.name.loc, .func = d}; break;
            case DECL_STRUCT: case DECL_CLASS: case DECL_ENUM: case DECL_ACTOR: case DECL_PROTOCOL:
                *ONE_PUSH(cx->scratch, &here) = (Local){.name = d->as.type_decl.name.name, .loc = d->as.type_decl.name.loc};
                break;
            default: break;
        }
    }
    if (here.count < 2) return;
    uint32_t cap = 16;
    while (cap < here.count * 2) cap *= 2;
    uint32_t *slots = ONE_NEW_N(cx->scratch, uint32_t, cap), *earlier = ONE_NEW_N(cx->scratch, uint32_t, here.count);    /* index + 1 */
    for (uint32_t i = 0; i < here.count; i++) {
        const Local *l = &here.items[i];
        if (!l->name.len || !l->loc.line || l->name.ptr[0] == '$' || sv_eq_cstr(l->name, "_")) continue;
        uint32_t at = sv_hash(l->name) & (cap - 1);
        while (slots[at] && !sv_eq(here.items[slots[at] - 1].name, l->name)) at = (at + 1) & (cap - 1);
        for (uint32_t k = slots[at]; k; k = earlier[k - 1]) {
            if (!is_twice(&here.items[k - 1], l)) continue;
            (void)ck_error(cx, l->loc, "invalid_redecl", "invalid redeclaration of '%.*s'", (int)l->name.len, l->name.ptr);
            break;
        }
        earlier[i] = slots[at];
        slots[at] = i + 1;
    }
}

static void check_accessors(OneCx *cx, const AstAccessor *a, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) check_block(cx, a[i].body, a[i].body_count);
}

static DsWalk walk_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    OneCx *cx = ctx;
    const AstDecl *d = *slot;
    (void)scope;
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            check_params(cx, d->as.func_decl.params, d->as.func_decl.param_count);
            check_generics(cx, &d->as.func_decl.generics);
            check_block(cx, d->as.func_decl.body, d->as.func_decl.body_count);
            check_accessors(cx, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            break;
        case DECL_VAR: case DECL_LET:
            for (uint32_t b = 0; b < d->as.var_decl.binding_count; b++)
                check_accessors(cx, d->as.var_decl.bindings[b].accessors, d->as.var_decl.bindings[b].accessor_count);
            break;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ENUM: case DECL_ACTOR: check_generics(cx, &d->as.type_decl.generics); break;
        case DECL_MACRO: return DS_SKIP;
        default: break;
    }
    return DS_GO;
}

static DsWalk walk_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    OneCx *cx = ctx;
    const AstStmt *s = *slot;
    (void)scope;
    switch (s->kind) {
        case STMT_DEFER: check_block(cx, s->as.block.body, s->as.block.body_count); break;
        case STMT_IF: ck_note_reached(cx, slot, 0, 1);        /* fall through */
        case STMT_GUARD:
            check_block(cx, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            check_block(cx, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            break;
        case STMT_SWITCH:
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++)
                check_block(cx, s->as.switch_stmt.cases[i].stmts, s->as.switch_stmt.cases[i].stmt_count);
            break;
        case STMT_FOR_IN: check_block(cx, s->as.for_in.body, s->as.for_in.body_count); break;
        case STMT_WHILE: check_block(cx, s->as.while_stmt.body, s->as.while_stmt.body_count); break;
        case STMT_REPEAT_WHILE: check_block(cx, s->as.repeat_while.body, s->as.repeat_while.body_count); break;
        case STMT_DO:
            check_block(cx, s->as.do_stmt.body, s->as.do_stmt.body_count);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++)
                check_block(cx, s->as.do_stmt.catches[i].body, s->as.do_stmt.catches[i].body_count);
            break;
        default: break;
    }
    return DS_GO;
}

static DsWalk walk_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    OneCx *cx = ctx;
    const AstExpr *e = *slot;
    (void)scope;
    if (e->kind == EXPR_CLOSURE) check_block(cx, e->as.closure.body, e->as.closure.body_count);
    return DS_GO;
}

/* As it is written, before anything is expanded. */
void ck_local_names(OneCx *cx, SourceFile *source) {
    const DsVisitor v = {.ctx = cx, .decl = walk_decl, .stmt = walk_stmt, .expr = walk_expr};
    (void)ds_walk_file(&v, source);
}

void ck_check_names(OneCx *cx, const Dcl *type) {
    if (!type) check_module(cx);
    else check_type(cx, type);
}
