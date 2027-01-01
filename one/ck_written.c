/* ck_written.c: written types that mean nothing. The full walk is only for a file that is refused anyway.
 * A superclass written as an alias may have constraints that disappear with the alias, so check it directly. */
#include "ck.h"
#include "dcl_in.h"
#include "dcl_lists.h"
#include "dcl_sendable.h"
#include "desugar.h"

#include <string.h>

#define NAME(d) (int)(d)->name.len, (d)->name.ptr
#define TEXT(s) (int)(s).len, (s).ptr

typedef struct Walk {
    OneCx *cx;
    const DclFile *file;
    StrView text;
    const AstDecl *alias;           /* `typealias` or `associatedtype` around the type: no scope of its own */
    ONE_VEC(const AstType *) value_args;
} Walk;

static bool is_int_type_arg(const AstType *t) {
    t = dcl_plain_type(t);
    if (!t || t->kind != TYPE_NAMED || t->as.named.base || !t->as.named.name.name.len) return false;
    const StrView s = t->as.named.name.name;
    const uint32_t from = s.ptr[0] == '-';
    return from < s.len && s.ptr[from] >= '0' && s.ptr[from] <= '9';
}

static void note_value_args(Walk *w, const AstType *t, const Dcl *d) {
    const uint32_t given = t->as.named.generic_arg_count;
    const GenSig *sig = NULL;
    if (!given || !dcl_is_type(d) || !dcl_sig(w->cx, d, &sig) || !sig || sig->param_count < given) return;
    const uint32_t base = sig->param_count - given;
    for (uint32_t i = 0; i < given; i++) {
        if (sig->params[base + i].is_value && is_int_type_arg(t->as.named.generic_args[i]))
            *ONE_PUSH(w->cx->scratch, &w->value_args) = dcl_plain_type(t->as.named.generic_args[i]);
    }
}

static bool is_value_arg(const Walk *w, const AstType *t) {
    for (uint32_t i = 0; i < w->value_args.count; i++)
        if (w->value_args.items[i] == t) return true;
    return false;
}

/* What an expansion adds is not in the text of the file. */
static bool is_written(const Walk *w, const AstIdent *name) {
    if (!name->loc.line || name->loc.offset >= w->text.len) return false;
    const uint32_t from = name->loc.offset + (w->text.ptr[name->loc.offset] == '`');
    return name->name.len <= w->text.len - from && !memcmp(w->text.ptr + from, name->name.ptr, name->name.len);
}

static bool has_param(const AstGenericClause *g, StrView name) {
    for (uint32_t i = 0; i < g->param_count; i++)
        if (sv_eq(g->params[i].name.name, name)) return true;
    return false;
}

static const AstGenericClause *generics_of(const AstDecl *d) {
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT: return &d->as.func_decl.generics;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: return &d->as.alias_decl.generics;
        case DECL_STRUCT: case DECL_ENUM: case DECL_CLASS: case DECL_ACTOR: case DECL_PROTOCOL: return &d->as.type_decl.generics;
        default: return NULL;
    }
}

static const AstWhereClause *where_of(const AstDecl *d) {
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT: return &d->as.func_decl.where_clause;
        case DECL_STRUCT: case DECL_ENUM: case DECL_CLASS: case DECL_ACTOR: case DECL_EXTENSION: return &d->as.type_decl.where_clause;
        case DECL_ASSOCIATEDTYPE: return &d->as.alias_decl.where_clause;
        default: return NULL;
    }
}

/* The declaration of the module around the type. NULL: it stands in a local type, or names a parameter of a local function;
 * neither has an answer here. */
static const Dcl *scope_dcl(const Walk *w, const DsScope *scope, StrView name) {
    if (w->alias && has_param(generics_of(w->alias), name)) return NULL;
    for (; scope; scope = scope->parent) {
        if (!scope->decl) continue;
        const Dcl *d = dcl_of_ast(w->cx, scope->decl, 0);
        if (d && !dcl_rec(d)->local) return d;
        const AstGenericClause *g = generics_of(scope->decl);
        if (scope->decl->kind != DECL_FUNC && scope->decl->kind != DECL_VAR && scope->decl->kind != DECL_LET) return NULL;
        if (g && has_param(g, name)) return NULL;
    }
    return dcl_this_module(w->cx);
}

/* The arguments are as many as they should be: is each of them what the type asks for? */
static void check_requirements(OneCx *cx, const AstType *t, const Dcl *d, const Dcl *from, bool heritage) {
    const GenSig *sig, *in = NULL;
    const SrcLoc loc = t->as.named.name.loc;
    if (!dcl_sig(cx, d, &sig) || !sig || !sig->req_count || (from->kind != DCL_MODULE && !dcl_sig(cx, from, &in))) return;
    DclTypeCx place = {.cx = cx, .scope = from, .asked = from, .in = in, .heritage = heritage};
    const Ty *const *args = dcl_specialization_args(&place, d, t);
    if (!args) return;
    const DlPut put = dl_put_into(cx, sig, args, in);
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->proto && (r->proto->flags & DCL_F_MARKER)) {
            if (!heritage || cx->options->language_mode < 6 || !dcl_is_known(cx, r->proto, DCL_K_SENDABLE)) continue;
            const Ty *arg = dl_put(&put, r->subject);
            if (!arg || dcl_sendable(cx, arg, in).answer != TY_NO || dcl_is_excused(cx, arg) != TY_NO) continue;
            (void)ck_error(cx, ck_loc(cx, from), "non_sendable_type", "type '%s' does not conform to the 'Sendable' protocol", ck_type_text(cx, arg));
            return;
        }
        if (dl_meets(&put, r) != TY_NO) continue;
        const Ty *subject = dl_put(&put, r->subject), *type = r->type ? dl_put(&put, r->type) : NULL;
        const char *text = ck_type_text(cx, subject);
        switch (r->kind) {
            case GEN_CONFORMS:
                (void)ck_error(cx, loc, "type_does_not_conform", "type '%s' does not conform to protocol '%.*s'", text, NAME(r->proto));
                return;
            case GEN_SUPERCLASS:
                (void)ck_error(cx, loc, "type_does_not_inherit", "'%.*s' requires that '%s' inherit from '%s'", NAME(d), text, ck_type_text(cx, type));
                return;
            case GEN_ANY_OBJECT: (void)ck_error(cx, loc, "type_is_not_a_class", "'%.*s' requires that '%s' be a class type", NAME(d), text); return;
            case GEN_SAME_TYPE:
                (void)ck_error(cx, loc, "types_not_equal", "'%.*s' requires the types '%s' and '%s' be equivalent", NAME(d), text, ck_type_text(cx, type));
                return;
            default: return;
        }
    }
}

/* Explicitly written arguments, including ones on an alias. */
void ck_check_arguments(OneCx *cx, const AstType *t, const Dcl *d, const Dcl *from) {
    const uint32_t given = t->as.named.generic_arg_count;
    const SrcLoc loc = t->as.named.name.loc;
    AstGenericClause own;
    AstWhereClause where;
    if (!given) return;
    if (d->kind == DCL_PROTOCOL) {
        DclList primary;
        if (!dcl_primary(cx, d, &primary) || primary.count == given) return;
        if (!primary.count)
            (void)ck_error(cx, loc, "protocol_does_not_have_primary_assoc_type", "protocol '%.*s' does not have primary associated types that can be constrained", NAME(d));
        else
            (void)ck_error(cx, loc, "parameterized_protocol_type_argument_count_mismatch",
                           "protocol type '%.*s' specialized with %s type arguments (got %u, but expected %u)", NAME(d), given > primary.count ? "too many" : "too few",
                           given, primary.count);
        return;
    }
    if ((!dcl_is_type(d) && d->kind != DCL_TYPEALIAS) || !d->ast) return;
    (void)dcl_own_generics(d, &own, &where);
    /* An alias with no parameters can still name an unbound generic type. */
    if (d->kind == DCL_TYPEALIAS && !own.param_count) return;
    for (uint32_t i = 0; i < own.param_count; i++)
        if (own.params[i].is_pack) return;
    if (!own.param_count)
        (void)ck_error(cx, loc, "not_a_generic_type", "cannot specialize non-generic type '%.*s'", NAME(d));
    else if (given != own.param_count)
        (void)ck_error(cx, loc, given > own.param_count ? "too_many_generic_arguments" : "too_few_generic_arguments",
                       "generic type '%.*s' specialized with too %s type parameters (got %u, but expected %u)", NAME(d), given > own.param_count ? "many" : "few", given,
                       own.param_count);
    else check_requirements(cx, t, d, from, false);
}

/* The type behind an alias can have fewer requirements. A specialized superclass must be checked even when
 * the rest of the file is well formed and the full walk below never runs. */
void ck_check_super_alias(OneCx *cx, const AstType *t, const Dcl *from) {
    if (!t->as.named.generic_arg_count) return;
    const Dcl *d = dcl_type_written(cx, t, from, dcl_rec(from)->in, true);
    if (d && d->kind == DCL_TYPEALIAS) check_requirements(cx, t, d, from, true);
}

static const char *kind_of(const Dcl *d) {
    switch (d->kind) {
        case DCL_STRUCT: return "struct";
        case DCL_ENUM: return "enum";
        case DCL_CLASS: return "class";
        case DCL_ACTOR: return "actor";
        case DCL_PROTOCOL: return "protocol";
        default: return "type";
    }
}

static void check_bound(const Walk *w, const AstType *bound, StrView subject, const DsScope *scope);

static bool alias_is_existential(OneCx *cx, const Dcl *d, uint32_t depth);

static bool in_ext_target(const AstType *ext_type, const AstType *t) {
    for (const AstType *cur = dcl_plain_type(ext_type); cur && cur->kind == TYPE_NAMED; cur = dcl_plain_type(cur->as.named.base)) {
        if (cur == t) return true;
    }
    return false;
}

static DsWalk visit_type(void *ctx, AstType **slot, const DsScope *scope) {
    Walk *w = ctx;
    const AstType *t = *slot;
    if (is_value_arg(w, t)) return DS_GO;
    if (t->kind == TYPE_OPAQUE) {
        check_bound(w, t->as.unary.inner, sv_from_cstr("some"), scope);
        return DS_GO;
    }
    if (t->kind != TYPE_NAMED || !is_written(w, &t->as.named.name)) return DS_GO;
    const AstType *innermost = t;
    while (innermost->as.named.base && dcl_plain_type(innermost->as.named.base)->kind == TYPE_NAMED) innermost = dcl_plain_type(innermost->as.named.base);
    const Dcl *from = scope_dcl(w, scope, innermost->as.named.name.name), *about;
    if (!from) return DS_GO;
    bool heritage = false, is_ext_target = false;
    const AstDecl *around = scope ? scope->decl : NULL;
    const bool head = around && from->ast == around && (dcl_is_type(from) || from->kind == DCL_PROTOCOL || from->kind == DCL_EXTENSION);
    if (head && from->kind == DCL_EXTENSION && in_ext_target(around->as.type_decl.ext_type, t)) {
        is_ext_target = dcl_plain_type(around->as.type_decl.ext_type) == t;
        from = from->parent;
    }
    else if (head)
        for (uint32_t i = 0; i < around->as.type_decl.inherit_count; i++) heritage |= dcl_plain_type(around->as.type_decl.inherits[i]) == t;
    const StrView name = t->as.named.name.name;
    const SrcLoc loc = t->as.named.name.loc;
    switch (dcl_name_fault(w->cx, t, from, w->file, heritage, &about)) {
        case DCL_NAME_NOWHERE:
            (void)ck_error(w->cx, loc, "cannot_find_type_in_scope", "cannot find type '%.*s' in scope", TEXT(name));
            return DS_GO;
        case DCL_NAME_AMBIGUOUS:
            (void)ck_error(w->cx, loc, "ambiguous_type_base", "'%.*s' is ambiguous for type lookup in this context", TEXT(name));
            return DS_GO;
        case DCL_NAME_NO_MEMBER:
            (void)ck_error(w->cx, loc, "invalid_member_type", "'%.*s' is not a member type of %s '%s'", TEXT(name), kind_of(about), dcl_full_name(w->cx, about));
            return DS_GO;
        case DCL_NAME_NOT_IN_MODULE:
            (void)ck_error(w->cx, loc, "no_module_type", "no type named '%.*s' in module '%.*s'", TEXT(name), NAME(about));
            return DS_GO;
        case DCL_NAME_HIDDEN: (void)ck_use(w->cx, about, from, w->file->index, loc); return DS_GO;
        case DCL_NAME_FOUND:
            if (is_ext_target && about && alias_is_existential(w->cx, about, 0))
                (void)ck_error(w->cx, loc, "non_nominal_extension", "non-nominal type '%.*s' cannot be extended", TEXT(name));
            else if (about) {
                note_value_args(w, t, about);
                ck_check_arguments(w->cx, t, about, from);
            }
            return DS_GO;
        default: return DS_GO;
    }
}

/* `T: S` where S is a struct, or `T: Q` where `typealias Q = any P`. */
static bool alias_is_existential(OneCx *cx, const Dcl *d, uint32_t depth) {
    if (!d || d->kind != DCL_TYPEALIAS || !d->ast || depth > 8) return false;
    const AstType *u = dcl_plain_type(d->ast->as.alias_decl.aliased_type);
    if (!u) return false;
    if (u->kind == TYPE_EXISTENTIAL) return true;
    if (u->kind != TYPE_NAMED) return false;
    const Dcl *next = dcl_type_written(cx, u, d->parent ? d->parent : d, dcl_rec(d)->in, false);
    return alias_is_existential(cx, next, depth + 1);
}

static void check_bound(const Walk *w, const AstType *bound, StrView subject, const DsScope *scope) {
    const AstType *t = dcl_plain_type(bound);
    if (!t || t->kind != TYPE_NAMED || !is_written(w, &t->as.named.name)) return;
    const Dcl *from = scope_dcl(w, scope, t->as.named.name.name);
    if (!from) return;
    const Dcl *written = dcl_type_written(w->cx, t, from, w->file, false);
    if (written && alias_is_existential(w->cx, written, 0)) {
        (void)ck_error(w->cx, t->as.named.name.loc, "requires_conformance_nonprotocol",
                       "type '%.*s' constrained to non-protocol, non-class type '%.*s'", TEXT(subject), NAME(written));
        return;
    }
    const Dcl *d = dcl_nominal_named(w->cx, t, from, w->file);
    if (d && (d->kind == DCL_STRUCT || d->kind == DCL_ENUM || d->kind == DCL_ACTOR))
        (void)ck_error(w->cx, t->as.named.name.loc, "requires_conformance_nonprotocol", "type '%.*s' constrained to non-protocol, non-class type '%.*s'",
                       TEXT(subject), NAME(d));
}

/* `S` for `struct S<T>`, where no value says what T is. Inside of S and its extensions it is S<T>. */
static void check_bare(const Walk *w, const AstType *t, const DsScope *scope) {
    t = dcl_plain_type(t);
    if (!t) return;
    switch (t->kind) {
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: check_bare(w, t->as.unary.inner, scope); return;
        case TYPE_DICT: check_bare(w, t->as.dict.key, scope); check_bare(w, t->as.dict.value, scope); return;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) check_bare(w, t->as.tuple.elems[i].type, scope);
            return;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) check_bare(w, t->as.func.params[i], scope);
            check_bare(w, t->as.func.ret_type, scope);
            return;
        case TYPE_NAMED: break;
        default: return;
    }
    for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) check_bare(w, t->as.named.generic_args[i], scope);
    if (t->as.named.generic_arg_count || t->as.named.base || !is_written(w, &t->as.named.name)) return;
    const Dcl *from = scope_dcl(w, scope, t->as.named.name.name), *d;
    if (!from || dcl_name_fault(w->cx, t, from, w->file, false, &d) != DCL_NAME_FOUND || !d || !dcl_is_type(d) || !d->ast) return;
    AstGenericClause own;
    AstWhereClause where;
    (void)dcl_own_generics(d, &own, &where);
    if (!own.param_count) return;
    for (const Dcl *o = from; o; o = o->parent)
        if (o == d || (o->kind == DCL_EXTENSION && dcl_rec(o)->body->nominal == d)) return;
    (void)ck_error(w->cx, t->as.named.name.loc, "generic_type_requires_arguments", "reference to generic type '%.*s' requires arguments in <...>", NAME(d));
}

/* The types that nothing else can complete. */
static void check_all_bare(const Walk *w, const AstDecl *d, const DsScope *scope) {
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
            for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) check_bare(w, d->as.func_decl.params[i].type, scope);
            check_bare(w, d->as.func_decl.ret_type, scope);
            return;
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++)
                if (!d->as.var_decl.bindings[i].init) check_bare(w, d->as.var_decl.bindings[i].type, scope);
            return;
        default: return;
    }
}

static DsWalk visit_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Walk *w = ctx;
    AstDecl *d = *slot;
    if (d->kind == DECL_IF_CONFIG || d->kind == DECL_MACRO || d->kind == DECL_POUND_EXPR) return DS_SKIP;
    w->alias = d->kind == DECL_TYPEALIAS || d->kind == DECL_ASSOCIATEDTYPE ? d : NULL;
    const AstGenericClause *g = generics_of(d);
    const DsScope own = {.parent = scope, .decl = d};
    const AstWhereClause *where = where_of(d);
    const Dcl *declared = d->kind == DECL_ENUM ? dcl_of_ast(w->cx, d, 0) : NULL;
    if (declared) ck_check_contained(w->cx, declared);
    for (uint32_t i = 0; where && i < where->req_count; i++) {
        const AstType *subject = where->reqs[i].kind == REQ_CONFORM ? dcl_plain_type(where->reqs[i].lhs) : NULL;
        if (subject && subject->kind == TYPE_NAMED) check_bound(w, where->reqs[i].rhs, subject->as.named.name.name, &own);
    }
    for (uint32_t i = 0; g && i < g->param_count; i++)
        if (!g->params[i].is_value) check_bound(w, g->params[i].constraint, g->params[i].name.name, w->alias ? scope : &own);
    check_all_bare(w, d, d->kind == DECL_VAR || d->kind == DECL_LET ? scope : &own);
    return DS_GO;
}

static void leave_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)slot, (void)scope;
    ((Walk *)ctx)->alias = NULL;
}

/* `case a.b` may name a variable. */
static DsWalk visit_pattern(void *ctx, AstPattern **slot, const DsScope *scope) {
    (void)ctx, (void)scope;
    return (*slot)->kind == PAT_ENUM_CASE ? DS_SKIP : DS_GO;
}

void ck_written(OneCx *cx) {
    SourceFile *source = cx->module->files[cx->file].source;
    Walk w = {.cx = cx, .file = dcl_file_of(cx, cx->file), .text = cx->module->files[cx->file].text};
    const DsVisitor v = {.ctx = &w, .type = visit_type, .decl = visit_decl, .leave_decl = leave_decl, .pattern = visit_pattern};
    if (w.file && source && w.text.len) (void)ds_walk_file(&v, source);
}
