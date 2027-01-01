/* Derived members of Equatable, Hashable, Comparable, CaseIterable, RawRepresentable and CodingKey. The contract is in
 * conf_synth.h; which of these a type needs is decided in conf_synth.c.
 *
 * The type is spelled `Self`, which means the same in the type, in its extensions and with generic parameters. The
 * statements, their order, and the names of locals are those of the stock compiler. */

#include "conf_synth.h"
#include "../sdk/target.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define PASS "conformances"

/* ---- Node builders ---- */

static StrView str(const char *s) {
    return sv_from_cstr(s);
}

static AstExpr *name_ref(DsCtx *c, const char *name, SrcLoc loc) {
    return ds_ident(c, str(name), loc);
}

static AstType *type_named(DsCtx *c, const char *name, SrcLoc loc) {
    AstType *t = ds_named_type(c, str(name), NULL, 0, loc);
    t->as.named.base = ds_named_type(c, str("Swift"), NULL, 0, loc);
    return t;
}

static AstType *self_type(DsCtx *c, SrcLoc loc) {
    AstType *t = ARENA_ALLOC(c->arena, AstType);
    t->kind = TYPE_SELF;
    t->loc = loc;
    return t;
}

/* `l0`, `r12` */
static StrView numbered(DsCtx *c, char letter, uint32_t n) {
    char text[16];
    int len = snprintf(text, sizeof(text), "%c%" PRIu32, letter, n);
    return arena_copy_sv(c->arena, sv_make(text, (uint32_t)len));
}

static AstExpr *case_ref(DsCtx *c, const AstEnumCaseElem *e, SrcLoc loc) {
    AstExpr *x = ds_expr(c, EXPR_IMPLICIT_MEMBER, loc);
    x->as.ident = e->name;
    x->as.ident.loc = loc;
    return x;
}

static AstExpr *binary(DsCtx *c, AstExpr *lhs, const char *op, AstExpr *rhs, SrcLoc loc) {
    AstExpr *x = ds_expr(c, EXPR_BINARY, loc);
    x->as.op_expr.op = str(op);
    x->as.op_expr.lhs = lhs;
    x->as.op_expr.rhs = rhs;
    return x;
}

static AstExpr *boolean(DsCtx *c, bool value, SrcLoc loc) {
    AstExpr *x = ds_expr(c, EXPR_BOOL, loc);
    x->as.bool_val = value;
    return x;
}

static AstPattern *new_pattern(DsCtx *c, AstPatternKind kind, SrcLoc loc) {
    AstPattern *p = ARENA_ALLOC(c->arena, AstPattern);
    p->kind = kind;
    p->loc = loc;
    return p;
}

static AstPattern *let_pattern(DsCtx *c, StrView name, SrcLoc loc) {
    AstPattern *p = new_pattern(c, PAT_VALUE_BINDING, loc);
    p->as.binding.inner = ds_name_pattern(c, name, loc);
    return p;
}

/* `.a`, or `.a(let l0, let l1)` if a letter is given and the case has values. */
static AstPattern *case_pattern(DsCtx *c, const AstEnumCaseElem *e, char letter, SrcLoc loc) {
    AstPattern *p = new_pattern(c, PAT_ENUM_CASE, loc);
    p->as.enum_case.case_name = e->name;
    p->as.enum_case.case_name.loc = loc;
    if (letter == 0 || e->assoc_count == 0) return p;
    AstPattern *values = new_pattern(c, PAT_TUPLE, loc);
    values->as.tuple.elem_count = e->assoc_count;
    values->as.tuple.elems = ARENA_ALLOC_N(c->arena, AstTuplePatElem, e->assoc_count);
    for (uint32_t i = 0; i < e->assoc_count; i++) {
        values->as.tuple.elems[i].pat = let_pattern(c, numbered(c, letter, i), loc);
    }
    p->as.enum_case.sub_pat = values;
    return p;
}

static AstPattern *pair_pattern(DsCtx *c, AstPattern *a, AstPattern *b, SrcLoc loc) {
    AstPattern *p = new_pattern(c, PAT_TUPLE, loc);
    p->as.tuple.elem_count = 2;
    p->as.tuple.elems = ARENA_ALLOC_N(c->arena, AstTuplePatElem, 2);
    p->as.tuple.elems[0].pat = a;
    p->as.tuple.elems[1].pat = b;
    return p;
}

static AstPattern *expr_pattern(DsCtx *c, AstExpr *e) {
    AstPattern *p = new_pattern(c, PAT_EXPR, e->loc);
    p->as.expr_pat.expr = e;
    return p;
}

typedef struct Switch {
    DsCtx *c;
    AstStmt *stmt;
    uint32_t cap;
} Switch;

static Switch new_switch(DsCtx *c, AstExpr *subject, uint32_t cap, SrcLoc loc) {
    Switch s = { c, ds_stmt(c, STMT_SWITCH, loc), cap };
    s.stmt->as.switch_stmt.subject = subject;
    if (cap > 0) s.stmt->as.switch_stmt.cases = ARENA_ALLOC_N(c->arena, AstSwitchCase, cap);
    return s;
}

/* A `NULL` pattern makes the default case. There is room for the number of cases given to new_switch. */
static void add_case(Switch *s, AstPattern *pattern, const DsVec *body) {
    AstSwitchCase *k = &s->stmt->as.switch_stmt.cases[s->stmt->as.switch_stmt.case_count++];
    k->loc = s->stmt->loc;
    k->stmts = (AstStmt **)body->items;
    k->stmt_count = body->count;
    k->is_default = pattern == NULL;
    if (!pattern) return;
    k->patterns = ARENA_ALLOC(s->c->arena, AstPattern *);
    k->patterns[0] = pattern;
    k->where_clauses = ARENA_ALLOC(s->c->arena, AstExpr *);
    k->pattern_count = 1;
}

/* `guard cond else { return result }` */
static AstStmt *guard_return(DsCtx *c, AstExpr *cond, AstExpr *result, SrcLoc loc) {
    AstStmt *s = ds_stmt(c, STMT_GUARD, loc);
    s->as.if_stmt.conds = ARENA_ALLOC(c->arena, AstCondition);
    s->as.if_stmt.conds[0].kind = COND_EXPR;
    s->as.if_stmt.conds[0].expr = cond;
    s->as.if_stmt.conds[0].loc = loc;
    s->as.if_stmt.cond_count = 1;
    s->as.if_stmt.else_body = ARENA_ALLOC(c->arena, AstStmt *);
    s->as.if_stmt.else_body[0] = ds_return(c, result, loc);
    s->as.if_stmt.else_count = 1;
    return s;
}

/* ---- Members ---- */

/* As visible as the type, but `private` is `fileprivate`: the type is private to what surrounds it. */
static uint64_t access_mods(const ConfSubject *s) {
    uint64_t mods = s->access;
    if (mods & (MOD_PUBLIC | MOD_OPEN)) return MOD_PUBLIC;
    if (mods & MOD_PACKAGE) return MOD_PACKAGE;
    if (mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) return MOD_FILEPRIVATE;
    return mods & MOD_INTERNAL;
}

static bool is_attr(const AstAttr *a, const char *name) {
    bool at = a->name.len > 0 && a->name.ptr[0] == '@';
    return sv_eq_cstr(at ? sv_make(a->name.ptr + 1, a->name.len - 1) : a->name, name);
}

static void add_attr(DsCtx *c, AstDecl *d, AstAttr attr) {
    AstAttr *items = ARENA_ALLOC_N(c->arena, AstAttr, d->attrs.count + 1);
    if (d->attrs.count > 0) memcpy(items, d->attrs.items, sizeof(*items) * d->attrs.count);
    items[d->attrs.count++] = attr;
    d->attrs.items = items;
}

/* The type belongs to a global actor, or is said to belong to none: then its derived members belong to none. */
static bool is_isolated(const DsCtx *c, const ConfSubject *s) {
    if (s->decl->kind == DECL_ACTOR || (s->decl->mods & MOD_NONISOLATED)) return true;
    for (uint32_t i = 0; i < s->decl->attrs.count; i++) {
        const AstAttr *a = &s->decl->attrs.items[i];
        if (is_attr(a, "nonisolated") || conf_is_global_actor(c, a)) return true;
    }
    return false;
}

static void finish_member(DsCtx *c, const ConfSubject *s, AstDecl *d, uint64_t extra) {
    d->mods = access_mods(s) | extra;
    if (d->kind != DECL_TYPEALIAS && is_isolated(c, s)) d->mods |= MOD_NONISOLATED;
    for (uint32_t i = 0; i < s->decl->attrs.count; i++) {
        if (is_attr(&s->decl->attrs.items[i], "usableFromInline")) add_attr(c, d, s->decl->attrs.items[i]);
    }
}

static AstDecl *new_func(DsCtx *c, AstDeclKind kind, const char *name, uint32_t params, AstType *result,
                         const DsVec *body, SrcLoc loc) {
    AstDecl *d = ARENA_ALLOC(c->arena, AstDecl);
    d->kind = kind;
    d->loc = loc;
    d->as.func_decl.name = ds_id(str(name), loc);
    d->as.func_decl.param_count = params;
    d->as.func_decl.params = ARENA_ALLOC_N(c->arena, AstParam, params);
    d->as.func_decl.ret_type = result;
    d->as.func_decl.body = (AstStmt **)body->items;
    d->as.func_decl.body_count = body->count;
    d->as.func_decl.has_body = true;
    return d;
}

static void set_param(AstDecl *d, uint32_t i, const char *label, const char *name, AstType *type) {
    AstParam *p = &d->as.func_decl.params[i];
    p->label = str(label);
    p->name = ds_id(str(name), d->loc);
    p->type = type;
}

/* `static func name(_ a: Self, _ b: Self) -> Bool` for the operator `op` of `proto`. */
static AstDecl *comparison(DsCtx *c, const ConfSubject *s, const char *name, const char *implements,
                           const char *semantics, const DsVec *body) {
    SrcLoc loc = s->decl->loc;
    AstDecl *d = new_func(c, DECL_FUNC, name, 2, type_named(c, "Bool", loc), body, loc);
    for (uint32_t i = 0; i < 2; i++) {
        AstType *operand = self_type(c, loc);
        if (s->noncopyable) {
            operand = ds_unary_type(c, TYPE_ATTRIBUTED, operand, loc);
            ast_add_specifier(c->arena, operand, "borrowing");
        }
        set_param(d, i, "_", i ? "b" : "a", operand);
    }
    if (semantics) {
        AstAttr known = { .name = str("@_semantics"), .raw_args = str(semantics), .has_args = true, .loc = loc };
        add_attr(c, d, known);
    }
    AstAttr attr = { .name = str("@_implements"), .raw_args = str(implements), .has_args = true, .loc = loc };
    add_attr(c, d, attr);
    finish_member(c, s, d, MOD_STATIC);
    return d;
}

static AstDecl *getter(DsCtx *c, const ConfSubject *s, const char *name, AstType *type, const DsVec *body,
                       uint64_t extra) {
    SrcLoc loc = s->decl->loc;
    AstDecl *d = ds_var(c, true, str(name), type, NULL, loc);
    AstPatternBinding *b = &d->as.var_decl.bindings[0];
    b->has_accessor_block = true;
    b->accessor_count = 1;
    b->accessors = ARENA_ALLOC(c->arena, AstAccessor);
    b->accessors[0].kind = str("get");
    b->accessors[0].has_body = true;
    b->accessors[0].body = (AstStmt **)body->items;
    b->accessors[0].body_count = body->count;
    finish_member(c, s, d, extra);
    return d;
}

static AstDecl *alias(DsCtx *c, const ConfSubject *s, const char *name, AstType *type) {
    AstDecl *d = ARENA_ALLOC(c->arena, AstDecl);
    d->kind = DECL_TYPEALIAS;
    d->loc = s->decl->loc;
    d->as.alias_decl.name = ds_id(str(name), d->loc);
    d->as.alias_decl.aliased_type = type;
    for (uint32_t i = 0; i < s->decl->attrs.count; i++) {
        if (is_attr(&s->decl->attrs.items[i], "available")) add_attr(c, d, s->decl->attrs.items[i]);
    }
    finish_member(c, s, d, 0);
    return d;
}

/* Derived code calls these functions of the standard library; a member of the same name would be found instead. */
static bool names_member(AstDecl *const *members, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; i++) {
        const AstDecl *m = members[i];
        if (m && m->kind == DECL_FUNC && sv_eq_cstr(m->as.func_decl.name.name, name)) return true;
    }
    return false;
}

static bool hides_function(const ConfSubject *s, const char *name) {
    if (names_member(s->decl->as.type_decl.members, s->decl->as.type_decl.member_count, name)) return true;
    for (uint32_t i = 0; i < s->extension_count; i++) {
        const AstDecl *e = s->extensions[i];
        if (names_member(e->as.type_decl.members, e->as.type_decl.member_count, name)) return true;
    }
    return false;
}

static bool refuse_hidden(DsCtx *c, const ConfSubject *s) {
    return ds_refuse(c, PASS, s->decl->loc, "a member hides a function that derived code calls");
}

/* ---- Cases ---- */

typedef struct Case {
    const AstEnumCaseElem *elem;
    const AstDecl *decl;
    ConfExistence exists;
} Case;

typedef struct Cases {
    Case *items;
    uint32_t count;
    bool any_payload, any_marked, any_gone;
} Cases;

bool conf_case_existence(DsCtx *c, const AstDecl *decl, ConfExistence *out) {
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i < decl->attrs.count; i++) out->marked |= is_attr(&decl->attrs.items[i], "available");
    if (!out->marked) return true;
    if (c->target.platform == 0) return ds_refuse(c, PASS, decl->loc, "a case has an attribute about a platform, and none is known");
    Avail a;
    if (!avail_of_attributes(&decl->attrs, &c->target, &a)) return true;
    out->gone = avail_is_gone(&a, &c->target);
    if (!out->gone && a.introduced > c->target.min_os) out->since = a.introduced;
    return true;
}

static bool read_cases(DsCtx *c, const ConfSubject *s, Cases *out) {
    memset(out, 0, sizeof(*out));
    out->items = ARENA_ALLOC_N(c->arena, Case, s->case_count + 1);
    for (uint32_t i = 0; i < s->decl->as.type_decl.member_count; i++) {
        const AstDecl *m = s->decl->as.type_decl.members[i];
        if (!m || m->kind != DECL_ENUM_CASE) continue;
        for (uint32_t k = 0; k < m->as.enum_case.elem_count && out->count < s->case_count; k++) {
            Case *it = &out->items[out->count++];
            it->elem = &m->as.enum_case.elems[k];
            it->decl = m;
            if (it->elem->has_assoc_params && it->elem->assoc_count == 0) {
                return ds_refuse(c, PASS, m->loc, "a case has empty parentheses");
            }
            if (!conf_case_existence(c, m, &it->exists)) return false;
            out->any_payload |= it->elem->assoc_count > 0;
            out->any_marked |= it->exists.marked;
            out->any_gone |= it->exists.gone;
        }
    }
    if (out->count != s->case_count) return ds_refuse(c, PASS, s->decl->loc, "the cases of the enum are not all known");
    return true;
}

/* Derived code that compares or hashes calls a hidden function of the standard library for a case that cannot exist, which
 * source cannot name. */
static bool all_exist(DsCtx *c, const ConfSubject *s, const Cases *cases) {
    return !cases->any_gone || ds_refuse(c, PASS, s->decl->loc, "a case is unavailable");
}

/* `var index_a: Int`, and a switch that sets it to the place of the case of `subject`. */
static void add_index(DsCtx *c, const ConfSubject *s, const Cases *cases, const char *name, AstExpr *subject, DsVec *body) {
    SrcLoc loc = s->decl->loc;
    ds_push(c, body, ds_decl_stmt(c, ds_var(c, true, str(name), type_named(c, "Int", loc), NULL, loc)));
    Switch sw = new_switch(c, subject, cases->count, loc);
    for (uint32_t i = 0; i < cases->count; i++) {
        DsVec set = {0};
        ds_push(c, &set, ds_expr_stmt(c, ds_assign(c, name_ref(c, name, loc), ds_int(c, i, loc), loc)));
        add_case(&sw, case_pattern(c, cases->items[i].elem, 0, loc), &set);
    }
    ds_push(c, body, sw.stmt);
}

/* ---- Do the parts conform? ---- */

static bool check_part(DsCtx *c, const ConfFacts *f, const ConfPart *part, const AstType *type) {
    char why[96];
    ConfAnswer a = type && f && f->conforms ? f->conforms(f->ctx, part->where, type, part->proto) : CONF_UNKNOWN;
    if (a == CONF_YES || (a == CONF_UNKNOWN && f && f->check_later && f->check_later(f->ctx, part))) return true;
    if (!type) return ds_refuse(c, PASS, part->loc, "the type of a property without annotation is not known");
    snprintf(why, sizeof(why), a == CONF_NO ? "a part of the type is not %s" : "whether a part of the type is %s is not known",
             part->proto);
    return ds_refuse(c, PASS, part->loc, why);
}

static bool check_stored(DsCtx *c, const ConfFacts *f, const ConfSubject *s, const ConfDerived *out, const char *proto) {
    for (uint32_t i = 0; i < s->stored_count; i++) {
        const AstPatternBinding *b = s->stored[i];
        const AstPattern *p = b->pattern;
        ConfPart part = {
            .type = s->decl, .where = out->where, .property = s->stored_decls[i], .written = b->type, .proto = proto,
            .name = p && p->kind == PAT_IDENT ? p->as.ident.name : sv_empty(), .loc = p ? p->loc : s->decl->loc,
        };
        if (!check_part(c, f, &part, b->type || !f || !f->binding_type ? b->type : f->binding_type(f->ctx, s->decl, b))) return false;
    }
    return true;
}

static bool check_payloads(DsCtx *c, const ConfFacts *f, const ConfSubject *s, const ConfDerived *out, const Cases *cases,
                           const char *proto) {
    for (uint32_t i = 0; i < cases->count; i++) {
        const AstEnumCaseElem *e = cases->items[i].elem;
        for (uint32_t k = 0; k < e->assoc_count; k++) {
            const AstType *type = e->assoc_params[k].type;
            const ConfPart part = {
                .type = s->decl, .where = out->where, .written = type, .proto = proto, .loc = cases->items[i].decl->loc,
            };
            if (!check_part(c, f, &part, type)) return false;
        }
    }
    return true;
}

static StrView stored_name(const AstPatternBinding *b, bool *backticked) {
    *backticked = b->pattern->as.ident.backticked;
    return b->pattern->as.ident.name;
}

static AstExpr *property_of(DsCtx *c, AstExpr *base, const AstPatternBinding *b, SrcLoc loc) {
    bool ticks;
    AstExpr *e = ds_member_sv(c, base, stored_name(b, &ticks), loc);
    e->as.member.member.backticked = ticks;
    return e;
}

/* ---- Equatable ---- */

static void equals_struct(DsCtx *c, const ConfSubject *s, DsVec *body) {
    SrcLoc loc = s->decl->loc;
    for (uint32_t i = 0; i < s->stored_count; i++) {
        AstExpr *a = property_of(c, name_ref(c, "a", loc), s->stored[i], loc);
        AstExpr *b = property_of(c, name_ref(c, "b", loc), s->stored[i], loc);
        ds_push(c, body, guard_return(c, binary(c, a, "==", b, loc), boolean(c, false, loc), loc));
    }
    ds_push(c, body, ds_return(c, boolean(c, true, loc), loc));
}

/* `switch (a, b)` */
static Switch switch_pair(DsCtx *c, uint32_t cap, SrcLoc loc) {
    AstExpr *pair = ds_expr(c, EXPR_TUPLE, loc);
    pair->as.tuple.elem_count = 2;
    pair->as.tuple.elems = ARENA_ALLOC_N(c->arena, AstCallArg, 2);
    pair->as.tuple.elems[0].value = name_ref(c, "a", loc);
    pair->as.tuple.elems[1].value = name_ref(c, "b", loc);
    return new_switch(c, pair, cap, loc);
}

static void return_index_test(DsCtx *c, const ConfSubject *s, const Cases *cases, const char *op, DsVec *body) {
    SrcLoc loc = s->decl->loc;
    add_index(c, s, cases, "index_a", name_ref(c, "a", loc), body);
    add_index(c, s, cases, "index_b", name_ref(c, "b", loc), body);
    ds_push(c, body, ds_return(c, binary(c, name_ref(c, "index_a", loc), op, name_ref(c, "index_b", loc), loc), loc));
}

static void equals_payloads(DsCtx *c, const ConfSubject *s, const Cases *cases, DsVec *body) {
    SrcLoc loc = s->decl->loc;
    Switch sw = switch_pair(c, cases->count + 1, loc);
    for (uint32_t i = 0; i < cases->count; i++) {
        const AstEnumCaseElem *e = cases->items[i].elem;
        DsVec same = {0};
        for (uint32_t k = 0; k < e->assoc_count; k++) {
            AstExpr *test = binary(c, ds_ident(c, numbered(c, 'l', k), loc), "==", ds_ident(c, numbered(c, 'r', k), loc), loc);
            ds_push(c, &same, guard_return(c, test, boolean(c, false, loc), loc));
        }
        ds_push(c, &same, ds_return(c, boolean(c, true, loc), loc));
        add_case(&sw, pair_pattern(c, case_pattern(c, e, 'l', loc), case_pattern(c, e, 'r', loc), loc), &same);
    }
    if (cases->count > 1) {
        DsVec other = {0};
        ds_push(c, &other, ds_return(c, boolean(c, false, loc), loc));
        add_case(&sw, NULL, &other);
    }
    ds_push(c, body, sw.stmt);
}

bool conf_derive_equatable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out) {
    DsVec body = {0};
    const char *name = "__derived_struct_equals";
    if (s->decl->kind == DECL_ENUM) {
        Cases cases;
        name = "__derived_enum_equals";
        if (!read_cases(c, s, &cases)) return false;
        if (!all_exist(c, s, &cases) || !check_payloads(c, f, s, out, &cases, "Equatable")) return false;
        if (cases.any_payload || cases.count == 0) equals_payloads(c, s, &cases, &body);
        else return_index_test(c, s, &cases, "==", &body);
    } else {
        if (!check_stored(c, f, s, out, "Equatable")) return false;
        equals_struct(c, s, &body);
    }
    conf_add_member(c, out, comparison(c, s, name, "(Equatable, ==(_:_:))",
                                       s->decl->kind == DECL_ENUM ? "(\"derived_enum_equals\")" : NULL, &body), "==");
    return true;
}

/* ---- Hashable ---- */

static void combine(DsCtx *c, AstExpr *value, DsVec *body, SrcLoc loc) {
    AstExpr *call = ds_call1(c, ds_member(c, name_ref(c, "hasher", loc), "combine", loc), NULL, value, loc);
    ds_push(c, body, ds_expr_stmt(c, call));
}

static void hash_payloads(DsCtx *c, const ConfSubject *s, const Cases *cases, DsVec *body) {
    SrcLoc loc = s->decl->loc;
    Switch sw = new_switch(c, ds_self(c, loc), cases->count, loc);
    for (uint32_t i = 0; i < cases->count; i++) {
        const AstEnumCaseElem *e = cases->items[i].elem;
        DsVec parts = {0};
        combine(c, ds_int(c, i, loc), &parts, loc);
        for (uint32_t k = 0; k < e->assoc_count; k++) combine(c, ds_ident(c, numbered(c, 'a', k), loc), &parts, loc);
        add_case(&sw, case_pattern(c, e, 'a', loc), &parts);
    }
    ds_push(c, body, sw.stmt);
}

static bool derive_hash_into(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out) {
    SrcLoc loc = s->decl->loc;
    DsVec body = {0};
    if (out->has_hash_value) {
        combine(c, ds_member(c, ds_self(c, loc), "hashValue", loc), &body, loc);
    } else if (s->decl->kind == DECL_ENUM) {
        Cases cases;
        if (!read_cases(c, s, &cases)) return false;
        if (!all_exist(c, s, &cases) || !check_payloads(c, f, s, out, &cases, "Hashable")) return false;
        if (cases.any_payload) {
            hash_payloads(c, s, &cases, &body);
        } else {
            add_index(c, s, &cases, "discriminator", ds_self(c, loc), &body);
            combine(c, name_ref(c, "discriminator", loc), &body, loc);
        }
    } else {
        if (!check_stored(c, f, s, out, "Hashable")) return false;
        for (uint32_t i = 0; i < s->stored_count; i++) {
            combine(c, property_of(c, ds_self(c, loc), s->stored[i], loc), &body, loc);
        }
    }
    AstDecl *into = new_func(c, DECL_FUNC, "hash", 1, NULL, &body, loc);
    AstType *hasher = ds_unary_type(c, TYPE_ATTRIBUTED, type_named(c, "Hasher", loc), loc);
    ast_add_specifier(c->arena, hasher, "inout");
    set_param(into, 0, "into", "hasher", hasher);
    finish_member(c, s, into, 0);
    conf_add_member(c, out, into, "hash(into:)");
    return true;
}

bool conf_derive_hashable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out) {
    SrcLoc loc = s->decl->loc;
    if (!out->hashes_by_hand && !derive_hash_into(c, f, s, out)) return false;
    if (out->has_hash_value) return true;
    if (hides_function(s, "_hashValue")) return refuse_hidden(c, s);
    DsVec value = {0};
    ds_push(c, &value, ds_return(c, ds_call1(c, name_ref(c, "_hashValue", loc), "for", ds_self(c, loc), loc), loc));
    conf_add_member(c, out, getter(c, s, "hashValue", type_named(c, "Int", loc), &value, 0), "hashValue");
    return true;
}

/* ---- Comparable, for enums ---- */

static void less_payloads(DsCtx *c, const ConfSubject *s, const Cases *cases, DsVec *body) {
    SrcLoc loc = s->decl->loc;
    Switch sw = switch_pair(c, cases->count + 1, loc);
    for (uint32_t i = 0; i < cases->count; i++) {
        const AstEnumCaseElem *e = cases->items[i].elem;
        DsVec same = {0};
        for (uint32_t k = 0; k < e->assoc_count; k++) {
            StrView l = numbered(c, 'l', k), r = numbered(c, 'r', k);
            AstExpr *equal = binary(c, ds_ident(c, l, loc), "==", ds_ident(c, r, loc), loc);
            AstExpr *less = binary(c, ds_ident(c, l, loc), "<", ds_ident(c, r, loc), loc);
            ds_push(c, &same, guard_return(c, equal, less, loc));
        }
        ds_push(c, &same, ds_return(c, boolean(c, false, loc), loc));
        add_case(&sw, pair_pattern(c, case_pattern(c, e, 'l', loc), case_pattern(c, e, 'r', loc), loc), &same);
    }
    if (cases->count > 1) {
        DsVec other = {0};
        return_index_test(c, s, cases, "<", &other);
        add_case(&sw, NULL, &other);
    }
    ds_push(c, body, sw.stmt);
}

bool conf_derive_comparable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out) {
    Cases cases;
    DsVec body = {0};
    if (!read_cases(c, s, &cases)) return false;
    if (!all_exist(c, s, &cases)) return false;
    if (cases.any_marked) return ds_refuse(c, PASS, s->decl->loc, "a case is not always available");
    if (!check_payloads(c, f, s, out, &cases, "Comparable")) return false;
    if (cases.any_payload) less_payloads(c, s, &cases, &body);
    else return_index_test(c, s, &cases, "<", &body);
    conf_add_member(c, out, comparison(c, s, "__derived_enum_less_than", "(Comparable, <(_:_:))", NULL, &body), "<");
    return true;
}

/* ---- CaseIterable ---- */

bool conf_derive_case_iterable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out) {
    (void)f;
    SrcLoc loc = s->decl->loc;
    Cases cases;
    if (!read_cases(c, s, &cases)) return false;
    if (cases.any_payload) return ds_refuse(c, PASS, loc, "a case with associated values cannot be listed");
    if (cases.any_marked) return ds_refuse(c, PASS, loc, "a case is not always available");
    AstExpr *list = ds_expr(c, EXPR_ARRAY, loc);
    list->as.array.elem_count = cases.count;
    list->as.array.elems = ARENA_ALLOC_N(c->arena, AstExpr *, cases.count + 1);
    for (uint32_t i = 0; i < cases.count; i++) list->as.array.elems[i] = case_ref(c, cases.items[i].elem, loc);
    AstType *array = ds_unary_type(c, TYPE_ARRAY, self_type(c, loc), loc);
    conf_add_member(c, out, alias(c, s, "AllCases", array), "AllCases");
    DsVec body = {0};
    ds_push(c, &body, ds_return(c, list, loc));
    AstDecl *all = getter(c, s, "allCases", ds_clone_type(c, array), &body, MOD_STATIC | MOD_NONISOLATED);
    conf_add_member(c, out, all, "allCases");
    return true;
}

/* ---- Raw values ---- */

typedef enum RawKind { RAW_OTHER, RAW_STRING, RAW_INT, RAW_FLOAT } RawKind;

static RawKind raw_kind(const AstType *t) {
    static const char *const k_ints[] = {
        "Int", "Int8", "Int16", "Int32", "Int64", "Int128", "UInt", "UInt8", "UInt16", "UInt32", "UInt64", "UInt128",
    };
    static const char *const k_floats[] = { "Double", "Float", "Float16", "Float80" };
    if (!t || t->kind != TYPE_NAMED) return RAW_OTHER;
    const AstType *base = t->as.named.base;                 /* `Swift.String`: a type `Swift` of the files is no raw type */
    if (base && (base->kind != TYPE_NAMED || base->as.named.base || !sv_eq_cstr(base->as.named.name.name, "Swift"))) return RAW_OTHER;
    StrView n = t->as.named.name.name;
    if (sv_eq_cstr(n, "String")) return RAW_STRING;
    for (size_t i = 0; i < sizeof(k_ints) / sizeof(k_ints[0]); i++) {
        if (sv_eq_cstr(n, k_ints[i])) return RAW_INT;
    }
    for (size_t i = 0; i < sizeof(k_floats) / sizeof(k_floats[0]); i++) {
        if (sv_eq_cstr(n, k_floats[i])) return RAW_FLOAT;
    }
    return RAW_OTHER;
}

/* `"name"` */
static AstExpr *name_literal(DsCtx *c, StrView name, SrcLoc loc) {
    char *text = (char *)arena_alloc(c->arena, (size_t)name.len * 2 + 2, 1);
    uint32_t n = 0;
    text[n++] = '"';
    for (uint32_t i = 0; i < name.len; i++) {
        if (name.ptr[i] == '"' || name.ptr[i] == '\\') text[n++] = '\\';
        text[n++] = name.ptr[i];
    }
    text[n++] = '"';
    AstExpr *e = ds_expr(c, EXPR_STRING, loc);
    e->as.lit = sv_make(text, n);
    return e;
}

static int digit_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 99;
}

/* False if the literal does not fit into 64 bits. */
static bool read_int(StrView lit, uint64_t *out) {
    uint32_t i = 0;
    uint64_t base = 10, value = 0;
    if (lit.len > 2 && lit.ptr[0] == '0') {
        char kind = lit.ptr[1];
        base = kind == 'x' ? 16 : kind == 'o' ? 8 : kind == 'b' ? 2 : 10;
        if (base != 10) i = 2;
    }
    if (i == lit.len) return false;
    for (; i < lit.len; i++) {
        if (lit.ptr[i] == '_') continue;
        uint64_t digit = (uint64_t)digit_value(lit.ptr[i]);
        if (digit >= base || value > (UINT64_MAX - digit) / base) return false;
        value = value * base + digit;
    }
    *out = value;
    return true;
}

/* A counter for cases without a value: one more than the case before. */
typedef struct Counter {
    bool known, negative;
    uint64_t size;      /* without sign */
} Counter;

static Counter read_counter(const AstExpr *e) {
    Counter k = {0};
    if (e->kind == EXPR_PREFIX) {
        k.negative = true;
        e = e->as.op_expr.rhs;
    }
    k.known = e && e->kind == EXPR_INT && read_int(e->as.lit, &k.size);
    if (k.size == 0) k.negative = false;
    return k;
}

static bool count_up(Counter *k) {
    if (!k->negative && k->size == UINT64_MAX) return false;
    k->size = k->negative ? k->size - 1 : k->size + 1;
    if (k->size == 0) k->negative = false;
    return true;
}

static AstExpr *counter_literal(DsCtx *c, const Counter *k, SrcLoc loc) {
    AstExpr *e = ds_int(c, k->size, loc);
    if (!k->negative) return e;
    AstExpr *minus = ds_expr(c, EXPR_PREFIX, loc);
    minus->as.op_expr.op = str("-");
    minus->as.op_expr.rhs = e;
    return minus;
}

bool conf_raw_number(const AstEnumCaseElem *e, const uint64_t *before, uint64_t *out) {
    *out = before ? *before + 1 : 0;
    if (!e->raw_value) return true;
    const Counter k = read_counter(e->raw_value);
    *out = k.negative ? 0 - k.size : k.size;
    return k.known;
}

/* The raw value of each case as a literal, or NULL after a refusal. */
static AstExpr **raw_values(DsCtx *c, const ConfSubject *s, const Cases *cases) {
    RawKind kind = raw_kind(s->raw_type);
    AstExpr **values = ARENA_ALLOC_N(c->arena, AstExpr *, cases->count + 1);
    Counter next = { .known = true };
    for (uint32_t i = 0; i < cases->count; i++) {
        const AstEnumCaseElem *e = cases->items[i].elem;
        SrcLoc loc = cases->items[i].decl->loc;
        if (e->raw_value) {
            values[i] = ds_clone_expr(c, e->raw_value);
            next = read_counter(e->raw_value);
        } else if (kind == RAW_STRING) {
            values[i] = name_literal(c, e->name.name, loc);
            continue;
        } else if ((kind == RAW_INT || kind == RAW_FLOAT) && next.known) {
            values[i] = counter_literal(c, &next, loc);
        } else {
            ds_refuse(c, PASS, loc, "the raw value of a case is not known");
            return NULL;
        }
        if (next.known) next.known = count_up(&next);
    }
    return values;
}

/* `_findStringSwitchCase(cases: ["a", "b"], string: rawValue)` is the place of the string in the list. */
static AstExpr *find_string(DsCtx *c, AstExpr *string, AstExpr *const *values, uint32_t count, SrcLoc loc) {
    AstExpr *list = ds_expr(c, EXPR_ARRAY, loc);
    list->as.array.elem_count = count;
    list->as.array.elems = ARENA_ALLOC_N(c->arena, AstExpr *, count);
    for (uint32_t i = 0; i < count; i++) list->as.array.elems[i] = ds_clone_expr(c, values[i]);
    const char *labels[2] = { "cases", "string" };
    AstExpr *args[2] = { list, string };
    return ds_call(c, name_ref(c, "_findStringSwitchCase", loc), labels, args, 2, loc);
}

/* `guard #available(macOS 15.0.0, *) else { return nil }` */
static AstStmt *guard_available(DsCtx *c, uint32_t since, SrcLoc loc) {
    char text[64];
    const SdkPlatform *platform = sdk_platform(c->target.platform);
    const int len = snprintf(text, sizeof(text), "(%s %u.%u.%u, *)", platform ? platform->name : "iOS",
                             since >> 16, since >> 8 & 255, since & 255);
    const StrView when = sv_make(memcpy(arena_alloc(c->arena, (size_t)len, 1), text, (size_t)len), (uint32_t)len);
    AstStmt *s = guard_return(c, NULL, ds_nil(c, loc), loc);
    s->as.if_stmt.conds[0].kind = COND_AVAILABILITY;
    s->as.if_stmt.conds[0].avail_text = when;
    s->as.if_stmt.conds[0].loc.len = (uint32_t)strlen("#available");
    return s;
}


static AstStmt *assign_self(DsCtx *c, const Case *k, SrcLoc loc) {
    return ds_expr_stmt(c, ds_assign(c, ds_self(c, loc), case_ref(c, k->elem, loc), loc));
}

static AstDecl *failable_init(DsCtx *c, const ConfSubject *s, const char *label, AstType *type, const DsVec *body) {
    AstDecl *d = new_func(c, DECL_INIT, "init", 1, NULL, body, s->decl->loc);
    d->as.func_decl.failable = str("?");
    set_param(d, 0, label, label, type);
    finish_member(c, s, d, 0);
    return d;
}

bool conf_derive_raw_representable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out) {
    (void)f;
    SrcLoc loc = s->decl->loc;
    Cases cases;
    if (!s->raw_type) return ds_refuse(c, PASS, loc, "the enum has no raw type");
    if (!read_cases(c, s, &cases)) return false;
    if (cases.any_payload) return ds_refuse(c, PASS, loc, "an enum with a raw type has associated values");
    if (cases.count == 0) return ds_refuse(c, PASS, loc, "an enum with a raw type has no cases");
    if (hides_function(s, "~=")) {
        return ds_refuse(c, PASS, loc, "the enum declares how patterns match");
    }
    AstExpr **values = raw_values(c, s, &cases);
    if (!values) return false;
    conf_add_member(c, out, alias(c, s, "RawValue", ds_clone_type(c, s->raw_type)), "RawValue");

    /* Objective-C sees an enum as its raw value, and may have stored one that no case has. */
    bool is_number = false;
    for (uint32_t i = 0; i < s->decl->attrs.count; i++) is_number |= sv_eq_cstr(s->decl->attrs.items[i].name, "@objc");
    if (is_number && hides_function(s, "unsafeBitCast")) return refuse_hidden(c, s);
    bool strings = raw_kind(s->raw_type) == RAW_STRING;
    if (strings && hides_function(s, "_findStringSwitchCase")) return refuse_hidden(c, s);
    AstExpr *subject = name_ref(c, "rawValue", loc);
    if (strings) subject = find_string(c, subject, values, cases.count, loc);
    Switch from = new_switch(c, subject, cases.count + 1, loc);
    Switch to = new_switch(c, ds_self(c, loc), cases.count, loc);
    for (uint32_t i = 0; i < cases.count; i++) {
        const ConfExistence *exists = &cases.items[i].exists;
        DsVec set = {0}, get = {0};
        if (exists->since) ds_push(c, &set, guard_available(c, exists->since, loc));
        ds_push(c, &set, assign_self(c, &cases.items[i], loc));
        /* No raw value makes a case that cannot exist. */
        if (!exists->gone) add_case(&from, expr_pattern(c, strings ? ds_int(c, i, loc) : ds_clone_expr(c, values[i])), &set);
        ds_push(c, &get, ds_return(c, values[i], loc));
        add_case(&to, case_pattern(c, cases.items[i].elem, 0, loc), &get);
    }
    DsVec none = {0}, init_body = {0}, get_body = {0};
    ds_push(c, &none, ds_return(c, ds_nil(c, loc), loc));
    add_case(&from, NULL, &none);
    ds_push(c, &init_body, from.stmt);
    if (is_number) {
        const char *labels[2] = { NULL, "to" };
        AstExpr *args[2] = { ds_self(c, loc), ds_member(c, ds_type_expr(c, ds_clone_type(c, s->raw_type), loc), "self", loc) };
        ds_push(c, &get_body, ds_return(c, ds_call(c, name_ref(c, "unsafeBitCast", loc), labels, args, 2, loc), loc));
    } else {
        ds_push(c, &get_body, to.stmt);
    }
    AstDecl *init = failable_init(c, s, "rawValue", ds_clone_type(c, s->raw_type), &init_body);
    init->mods |= MOD_NONISOLATED;                           /* both, also where the default isolation has the enum */
    conf_add_member(c, out, init, "init(rawValue:)");
    conf_add_member(c, out, getter(c, s, "rawValue", ds_clone_type(c, s->raw_type), &get_body, MOD_NONISOLATED), "rawValue");
    return true;
}

/* ---- CodingKey ---- */

/* `return expr` as the whole body. */
static DsVec returning(DsCtx *c, AstExpr *e, SrcLoc loc) {
    DsVec body = {0};
    ds_push(c, &body, ds_return(c, e, loc));
    return body;
}

static DsVec key_from_string(DsCtx *c, const Cases *cases, SrcLoc loc) {
    DsVec body = {0};
    Switch sw = new_switch(c, name_ref(c, "stringValue", loc), cases->count + 1, loc);
    for (uint32_t i = 0; i < cases->count; i++) {
        DsVec set = {0};
        ds_push(c, &set, assign_self(c, &cases->items[i], loc));
        add_case(&sw, expr_pattern(c, name_literal(c, cases->items[i].elem->name.name, loc)), &set);
    }
    DsVec none = returning(c, ds_nil(c, loc), loc);
    add_case(&sw, NULL, &none);
    ds_push(c, &body, sw.stmt);
    return body;
}

static DsVec key_to_string(DsCtx *c, const Cases *cases, SrcLoc loc) {
    DsVec body = {0};
    Switch sw = new_switch(c, ds_self(c, loc), cases->count, loc);
    for (uint32_t i = 0; i < cases->count; i++) {
        DsVec get = returning(c, name_literal(c, cases->items[i].elem->name.name, loc), loc);
        add_case(&sw, case_pattern(c, cases->items[i].elem, 0, loc), &get);
    }
    ds_push(c, &body, sw.stmt);
    return body;
}

static DsVec key_from_raw(DsCtx *c, const char *param, SrcLoc loc) {
    DsVec body = {0};
    AstExpr *init = ds_member(c, ds_self(c, loc), "init", loc);
    ds_push(c, &body, ds_expr_stmt(c, ds_call1(c, init, "rawValue", name_ref(c, param, loc), loc)));
    return body;
}

bool conf_derive_coding_key(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out) {
    (void)f;
    SrcLoc loc = s->decl->loc;
    Cases cases;
    if (!read_cases(c, s, &cases)) return false;
    if (cases.any_payload) return ds_refuse(c, PASS, loc, "a coding key has associated values");
    if (!all_exist(c, s, &cases)) return false;
    RawKind raw = raw_kind(s->raw_type);
    bool is_string = s->raw_type && raw == RAW_STRING;
    bool is_int = s->raw_type && sv_eq_cstr(s->raw_type->as.named.name.name, "Int") && raw == RAW_INT;
    if (s->raw_type && !is_string && !is_int) return ds_refuse(c, PASS, loc, "the raw type of a coding key is neither String nor Int");
    AstType *string = type_named(c, "String", loc), *integer = type_named(c, "Int", loc);

    DsVec to_string = is_string ? returning(c, ds_member(c, ds_self(c, loc), "rawValue", loc), loc)
                      : cases.count == 0 ? returning(c, name_literal(c, str(""), loc), loc)
                                         : key_to_string(c, &cases, loc);
    conf_add_member(c, out, getter(c, s, "stringValue", string, &to_string, 0), "stringValue");

    DsVec from_string = is_string ? key_from_raw(c, "stringValue", loc)
                        : cases.count == 0 ? returning(c, ds_nil(c, loc), loc)
                                           : key_from_string(c, &cases, loc);
    AstDecl *init = failable_init(c, s, "stringValue", ds_clone_type(c, string), &from_string);
    conf_add_member(c, out, init, "init(stringValue:)");

    DsVec to_int = returning(c, is_int ? ds_member(c, ds_self(c, loc), "rawValue", loc) : ds_nil(c, loc), loc);
    AstType *maybe = ds_unary_type(c, TYPE_OPTIONAL, integer, loc);
    conf_add_member(c, out, getter(c, s, "intValue", maybe, &to_int, 0), "intValue");

    DsVec from_int = is_int ? key_from_raw(c, "intValue", loc) : returning(c, ds_nil(c, loc), loc);
    init = failable_init(c, s, "intValue", ds_clone_type(c, integer), &from_int);
    conf_add_member(c, out, init, "init(intValue:)");
    return true;
}
