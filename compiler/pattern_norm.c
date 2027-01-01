/*
 * pattern_norm.c: syntax tree + types -> PmPat (see pattern.h).
 *
 * The parser leaves a pattern either as an AstPattern or as an expression that has to be read as a pattern
 * (`(a, _)`, `.some(1)`, `E.a`, `x as T`). A `Source` is one of the two and a `View` says what it means, so that the
 * rules below exist once for both.
 */
#include "pattern.h"

#include <inttypes.h>
#include <stdio.h>

#define PM_MAX_DEPTH 1000u
#define NO_CASE UINT32_MAX
#define SV(s) (int)(s).len, (s).ptr

typedef struct Source {
    const AstPattern *pat;
    const AstExpr *expr;
} Source;

typedef struct Item { /* an element of a tuple or payload */
    StrView label;
    SrcLoc loc;
    Source src;
} Item;

/* Do bare names bind (inside let, var, inout), and how? */
typedef struct Names {
    bool bind, is_var, is_inout;
} Names;

typedef struct Norm {
    PmJob *job;
    const AstPattern *ast; /* the innermost pattern of the tree we are in */
    Names names;
    PmBind *binds;
    uint32_t bind_count, bind_cap;
    uint32_t depth;
} Norm;

typedef enum ViewKind {
    VIEW_ANY,
    VIEW_NAME,
    VIEW_TUPLE,
    VIEW_CASE, /* `.a`, `E.a`, with or without a payload; perhaps only a static member */
    VIEW_OPTIONAL,
    VIEW_CAST,
    VIEW_EXPR,
} ViewKind;

typedef struct View {
    ViewKind kind;
    SrcLoc loc;
    AstIdent name;       /* NAME, CASE */
    const AstType *type; /* CASE: the `E` of `E.a`, NULL for `.a`; CAST */
    const Item *items;   /* TUPLE, CASE */
    uint32_t item_count;
    SrcLoc items_loc;
    bool has_items;
    Source inner; /* OPTIONAL; CAST: empty for `is T` */
    Source whole;
} View;

static PmPat *normalize(Norm *n, Source src, const PmPlace *place);

static Source from_pat(const AstPattern *pat) {
    return (Source){.pat = pat};
}

static Source from_expr(const AstExpr *expr) {
    return (Source){.expr = expr};
}

static PmPat *refuse(Norm *n, const char *reason) {
    pm_refuse(n->job, "%s", reason);
    return NULL;
}

static bool enter(Norm *n) {
    if (n->depth >= PM_MAX_DEPTH) return pm_refuse(n->job, "a pattern is nested too deeply");
    n->depth++;
    return true;
}

static void leave(Norm *n) {
    n->depth--;
}

/* ---- Types ---- */

static const char *type_name(const PmJob *job, PmType type) {
    const char *name = type ? job->types->name(job->types->user, type) : NULL;
    return name ? name : "_";
}

static bool same_type(const PmJob *job, PmType a, PmType b) {
    return a && b && (a == b || job->types->same(job->types->user, a, b));
}

static PmType written_type(const PmJob *job, const AstType *type) {
    return type ? job->types->written(job->types->user, type) : NULL;
}

/* Optional gets its two cases, so that it can be treated like any enum. */
static bool describe_optional(PmJob *job, PmTypeInfo *info) {
    PmCase *cases = ARENA_ALLOC_N(job->arena, PmCase, 2);
    PmElem *payload = ARENA_ALLOC(job->arena, PmElem);
    if (!cases || !payload) return pm_refuse(job, "out of memory");
    if (!info->wrapped) return pm_refuse(job, "the type inside an Optional is not known");
    payload->type = info->wrapped;
    cases[0].name = sv_from_cstr("none");
    cases[1].name = sv_from_cstr("some");
    cases[1].payload = payload;
    cases[1].payload_count = 1;
    info->cases = cases;
    info->case_count = 2;
    return true;
}

/* An unknown type looks like PM_SHAPE_OTHER. */
static bool describe(PmJob *job, PmType type, PmTypeInfo *info) {
    memset(info, 0, sizeof(*info));
    if (!type) return true;
    if (!job->types->info(job->types->user, type, info)) {
        return pm_refuse(job, "the type '%s' is not known well enough to match it", type_name(job, type));
    }
    return info->shape != PM_SHAPE_OPTIONAL || describe_optional(job, info);
}

/* The type below all Optionals. */
static bool describe_innermost(PmJob *job, PmType type, PmTypeInfo *info, PmType *inner, uint32_t *levels) {
    for (*levels = 0; describe(job, type, info); type = info->wrapped, ++*levels) {
        *inner = type;
        if (info->shape != PM_SHAPE_OPTIONAL) return true;
        if (*levels >= PM_MAX_DEPTH) return pm_refuse(job, "a type is nested too deeply");
    }
    return false;
}

static bool has_cases(const PmTypeInfo *info) {
    return info->shape == PM_SHAPE_ENUM || info->shape == PM_SHAPE_OPTIONAL;
}

static uint32_t find_case(PmJob *job, const PmTypeInfo *info, StrView name) {
    uint32_t found = NO_CASE;
    if (!has_cases(info)) return NO_CASE;
    for (uint32_t i = 0; i < info->case_count; i++) {
        if (!sv_eq(info->cases[i].name, name)) continue;
        if (found != NO_CASE) {
            pm_refuse(job, "the enum has several cases named '%.*s'", SV(name));
            return NO_CASE;
        }
        found = i;
    }
    return found;
}

/* `(x: Int, y: String)`, for messages */
static const char *payload_text(PmJob *job, const PmCase *c) {
    size_t cap = 3;
    for (uint32_t i = 0; i < c->payload_count; i++) {
        cap += c->payload[i].label.len + strlen(type_name(job, c->payload[i].type)) + 4;
    }
    char *text = (char *)arena_alloc_zero(job->arena, cap, 1);
    if (!text) return "";
    size_t len = 0;
    for (uint32_t i = 0; i < c->payload_count; i++) {
        const PmElem *elem = &c->payload[i];
        len += (size_t)snprintf(text + len, cap - len, "%s%.*s%s%s", i ? ", " : "(", SV(elem->label),
                                elem->label.len ? ": " : "", type_name(job, elem->type));
    }
    snprintf(text + len, cap - len, ")");
    return text;
}

/* `Optional<Optional<E>>` */
static const char *optional_text(PmJob *job, PmType inner, uint32_t levels) {
    const char *name = type_name(job, inner);
    size_t cap = levels * strlen("Optional<>") + strlen(name) + 1, len = 0;
    char *text = (char *)arena_alloc_zero(job->arena, cap, 1);
    if (!text) return "";
    for (uint32_t i = 0; i < levels; i++) len += (size_t)snprintf(text + len, cap - len, "Optional<");
    len += (size_t)snprintf(text + len, cap - len, "%s", name);
    for (uint32_t i = 0; i < levels; i++) len += (size_t)snprintf(text + len, cap - len, ">");
    return text;
}

/* ---- From expressions to types: the `Outer.E<Int>` of `Outer.E<Int>.a` ---- */

static AstType *new_type(Norm *n, AstTypeKind kind, SrcLoc loc) {
    AstType *type = ARENA_ALLOC(n->job->arena, AstType);
    if (!type) {
        refuse(n, "out of memory");
        return NULL;
    }
    type->kind = kind;
    type->loc = loc;
    return type;
}

/* NULL if `e` cannot name a type. Works from the last component to the first. */
static const AstType *type_from_expr(Norm *n, const AstExpr *e) {
    const AstType *result = NULL;
    AstType *outer = NULL; /* waits for its base or operand */
    const AstExpr *args = NULL;
    for (uint32_t steps = 0; e && steps < PM_MAX_DEPTH; steps++) {
        AstType *type;
        const AstExpr *next = NULL;
        if (e->kind == EXPR_SPECIALIZE && !args) {
            args = e;
            e = e->as.specialize.base;
            continue;
        } else if (e->kind == EXPR_IDENT || e->kind == EXPR_MEMBER) {
            bool is_first = e->kind == EXPR_IDENT;
            bool is_self = is_first && !args && sv_eq_cstr(e->as.ident.name, "Self");
            type = new_type(n, is_self ? TYPE_SELF : TYPE_NAMED, e->loc);
            if (!type) return NULL;
            if (!is_self) type->as.named.name = is_first ? e->as.ident : e->as.member.member;
            if (args) {
                type->as.named.generic_args = args->as.specialize.type_args;
                type->as.named.generic_arg_count = args->as.specialize.type_arg_count;
                args = NULL;
            }
            next = is_first ? NULL : e->as.member.base;
            if (!is_first && !next) return NULL;
        } else if (e->kind == EXPR_OPTIONAL_CHAIN && !args) {
            type = new_type(n, TYPE_OPTIONAL, e->loc);
            if (!type) return NULL;
            next = e->as.unary.inner;
        } else if (e->kind == EXPR_TYPE && !args) {
            type = e->as.type_expr.type;
        } else {
            return NULL;
        }
        if (!outer) result = type;
        else if (outer->kind == TYPE_OPTIONAL) outer->as.unary.inner = type;
        else outer->as.named.base = type;
        outer = type;
        e = next;
        if (!e) return result;
    }
    return NULL;
}

/* ---- Views ---- */

static Item *new_items(Norm *n, uint32_t count) {
    Item *items = ARENA_ALLOC_N(n->job->arena, Item, count ? count : 1);
    if (!items) refuse(n, "out of memory");
    return items;
}

static bool items_from_args(Norm *n, View *v, SrcLoc loc, const AstCallArg *args, uint32_t count) {
    Item *items = new_items(n, count);
    if (!items) return false;
    for (uint32_t i = 0; i < count; i++) {
        if (!args[i].value) return pm_refuse(n->job, "a name with argument labels is not supported in a pattern");
        items[i] = (Item){args[i].label, args[i].loc, from_expr(args[i].value)};
    }
    v->items = items;
    v->item_count = count;
    v->items_loc = loc;
    v->has_items = true;
    return true;
}

static bool items_from_tuple(Norm *n, View *v, const AstPattern *tuple) {
    if (tuple->kind != PAT_TUPLE) return pm_refuse(n->job, "the payload of a case pattern is not in parentheses");
    uint32_t count = tuple->as.tuple.elem_count;
    Item *items = new_items(n, count);
    if (!items) return false;
    for (uint32_t i = 0; i < count; i++) {
        const AstTuplePatElem *elem = &tuple->as.tuple.elems[i];
        if (!elem->pat) return pm_refuse(n->job, "a tuple pattern lacks an element");
        items[i] = (Item){elem->label, elem->pat->loc, from_pat(elem->pat)};
    }
    v->items = items;
    v->item_count = count;
    v->items_loc = tuple->loc;
    v->has_items = true;
    return true;
}

/* `.a`, `.a(...)`, `E.a`, `E.a(...)`. Everything else stays an expression. */
static bool view_member(Norm *n, const AstExpr *e, View *v) {
    const AstExpr *callee = e;
    if (e->kind == EXPR_CALL) {
        if (e->as.call.trailer_count) return true;
        callee = e->as.call.callee;
    }
    if (callee->kind == EXPR_IMPLICIT_MEMBER) {
        v->name = callee->as.ident;
    } else if (callee->kind == EXPR_MEMBER) {
        v->type = type_from_expr(n, callee->as.member.base);
        v->name = callee->as.member.member;
        if (!v->type) return !n->job->error;
    } else {
        return true;
    }
    v->kind = VIEW_CASE;
    return callee == e || items_from_args(n, v, e->loc, e->as.call.args, e->as.call.arg_count);
}

/* `x as T` is a pattern only if `x` is a single operand: `1 + 2 as Int` compares. */
static bool is_cast_pattern(const AstExpr *e) {
    if (e->kind != EXPR_CAST || !sv_eq_cstr(e->as.cast.op, "as") || !e->as.cast.expr) return false;
    AstExprKind operand = e->as.cast.expr->kind;
    return operand != EXPR_BINARY && operand != EXPR_ASSIGN && operand != EXPR_TERNARY && operand != EXPR_CAST;
}

static bool view_expr(Norm *n, const AstExpr *e, View *v) {
    v->kind = VIEW_EXPR;
    v->loc = e->loc;
    if (e->fold_error) return pm_refuse(n->job, "%s", e->fold_error);
    switch (e->kind) {
        case EXPR_ERROR: return pm_refuse(n->job, "a pattern could not be parsed");
        case EXPR_WILDCARD: v->kind = VIEW_ANY; return true;
        case EXPR_IDENT:
        case EXPR_SELF:
            if (!n->names.bind) return true;
            v->kind = VIEW_NAME;
            v->name = e->kind == EXPR_IDENT ? e->as.ident : (AstIdent){.name = sv_from_cstr("self"), .loc = e->loc};
            return true;
        case EXPR_TUPLE:
            v->kind = VIEW_TUPLE;
            return items_from_args(n, v, e->loc, e->as.tuple.elems, e->as.tuple.elem_count);
        case EXPR_OPTIONAL_CHAIN:
            v->kind = VIEW_OPTIONAL;
            v->inner = from_expr(e->as.unary.inner);
            return true;
        case EXPR_CAST:
            if (!is_cast_pattern(e)) return true;
            v->kind = VIEW_CAST;
            v->type = e->as.cast.type;
            v->inner = from_expr(e->as.cast.expr);
            return true;
        case EXPR_IMPLICIT_MEMBER:
        case EXPR_MEMBER:
        case EXPR_CALL: return view_member(n, e, v);
        default: return true;
    }
}

static uint32_t type_start(const AstType *type) {
    for (uint32_t i = 0; i < PM_MAX_DEPTH && type->kind == TYPE_NAMED && type->as.named.base; i++) {
        type = type->as.named.base;
    }
    return type->loc.offset;
}

/* The parser drops the first names of `.a.b(let x)` and the module of `M::E.a(let x)`. */
static bool lost_names(const AstPattern *pat) {
    const AstType *type = pat->as.enum_case.type;
    if (type) return type_start(type) != pat->loc.offset;
    return pat->as.enum_case.case_name.loc.offset != pat->loc.offset + 1;
}

static bool view_case_pattern(Norm *n, const AstPattern *pat, View *v) {
    v->kind = VIEW_CASE;
    v->name = pat->as.enum_case.case_name;
    v->type = pat->as.enum_case.type;
    bool is_function = !v->type && v->name.loc.offset == pat->loc.offset; /* `f(let x)` */
    if (is_function) v->kind = VIEW_EXPR;
    else if (lost_names(pat)) return pm_refuse(n->job, "a case pattern with a longer path is not supported");
    return !pat->as.enum_case.sub_pat || items_from_tuple(n, v, pat->as.enum_case.sub_pat);
}

/* Not for PAT_VALUE_BINDING, which only changes how names are read. */
static bool view_pattern(Norm *n, const AstPattern *pat, View *v) {
    v->loc = pat->loc;
    switch (pat->kind) {
        case PAT_WILDCARD: v->kind = VIEW_ANY; return true;
        case PAT_IDENT:
            v->kind = VIEW_NAME;
            v->name = pat->as.ident;
            return true;
        case PAT_TUPLE: v->kind = VIEW_TUPLE; return items_from_tuple(n, v, pat);
        case PAT_ENUM_CASE: return view_case_pattern(n, pat, v);
        case PAT_OPTIONAL:
            v->kind = VIEW_OPTIONAL;
            v->inner = from_pat(pat->as.optional.inner);
            return true;
        case PAT_IS:
            v->kind = VIEW_CAST;
            if (pat->as.is_pat.sub) v->inner = from_pat(pat->as.is_pat.sub);
            v->type = pat->as.is_pat.type;
            return true;
        case PAT_EXPR:
            if (pat->as.expr_pat.expr) return view_expr(n, pat->as.expr_pat.expr, v);
            break;
        case PAT_VALUE_BINDING:
        case PAT_ERROR: break;
    }
    return pm_refuse(n->job, "a pattern could not be parsed");
}

static bool view(Norm *n, Source src, View *v) {
    memset(v, 0, sizeof(*v));
    if (src.pat && src.pat->kind == PAT_EXPR) src = from_expr(src.pat->as.expr_pat.expr);
    v->whole = src;
    if (src.expr) return view_expr(n, src.expr, v);
    return src.pat ? view_pattern(n, src.pat, v) : pm_refuse(n->job, "a pattern is missing");
}

/* ---- Patterns that turn out to be expressions ---- */

typedef struct Problem {
    SrcLoc loc;
    const char *text; /* NULL: none */
} Problem;

static bool found(Problem *problem, SrcLoc loc, const char *text) {
    if (!problem->text) *problem = (Problem){loc, text};
    return true;
}

static bool binds_name(Norm *n, const AstExpr *e, Problem *problem);

static bool args_bind_name(Norm *n, const AstCallArg *args, uint32_t count, Problem *problem) {
    for (uint32_t i = 0; i < count; i++) {
        if (binds_name(n, args[i].value, problem)) return true;
    }
    return false;
}

/* A name directly before `.`, `(`, `[` or `<` is an ordinary name even after `let`. */
static bool base_binds_name(Norm *n, const AstExpr *base, Problem *problem) {
    return base && base->kind != EXPR_IDENT && binds_name(n, base, problem);
}

static bool part_binds_name(Norm *n, const AstExpr *e, Problem *problem) {
    switch (e->kind) {
        case EXPR_IDENT:
            if (e->as.ident.name.len && e->as.ident.name.ptr[0] == '$') return false;
            return found(problem, e->loc, "pattern variable binding cannot appear in an expression");
        case EXPR_MEMBER: return base_binds_name(n, e->as.member.base, problem);
        case EXPR_SPECIALIZE: return base_binds_name(n, e->as.specialize.base, problem);
        case EXPR_CALL:
        case EXPR_SUBSCRIPT:
            return base_binds_name(n, e->as.call.callee, problem) ||
                   args_bind_name(n, e->as.call.args, e->as.call.arg_count, problem);
        case EXPR_OPTIONAL_CHAIN:
        case EXPR_FORCE_UNWRAP:
        case EXPR_AWAIT:
        case EXPR_UNSAFE:
        case EXPR_CONSUME:
        case EXPR_COPY:
        case EXPR_EACH:
        case EXPR_REPEAT:
        case EXPR_INOUT: return binds_name(n, e->as.unary.inner, problem);
        case EXPR_TRY: return binds_name(n, e->as.try_expr.expr, problem);
        case EXPR_CAST: return binds_name(n, e->as.cast.expr, problem);
        case EXPR_PREFIX:
        case EXPR_POSTFIX:
        case EXPR_BINARY:
        case EXPR_ASSIGN:
            return binds_name(n, e->as.op_expr.lhs, problem) || binds_name(n, e->as.op_expr.rhs, problem);
        case EXPR_TERNARY:
            return binds_name(n, e->as.ternary.cond, problem) || binds_name(n, e->as.ternary.then_expr, problem) ||
                   binds_name(n, e->as.ternary.else_expr, problem);
        case EXPR_TUPLE: return args_bind_name(n, e->as.tuple.elems, e->as.tuple.elem_count, problem);
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) {
                if (binds_name(n, e->as.interp.parts[i], problem)) return true;
            }
            return false;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) {
                if (binds_name(n, e->as.array.elems[i], problem)) return true;
            }
            return false;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                if (binds_name(n, e->as.dict.elems[i].key, problem)) return true;
                if (binds_name(n, e->as.dict.elems[i].value, problem)) return true;
            }
            return false;
        default: return false;
    }
}

/* `let x + 1`: after `let`, a bare name inside an expression is a binding in the wrong place. */
static bool binds_name(Norm *n, const AstExpr *e, Problem *problem) {
    if (!e || !enter(n)) return false;
    bool yes = part_binds_name(n, e, problem);
    leave(n);
    return yes;
}

static AstExpr *new_expr(Norm *n, AstExprKind kind, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(n->job->arena, AstExpr);
    if (!e) {
        refuse(n, "out of memory");
        return NULL;
    }
    e->kind = kind;
    e->loc = loc;
    return e;
}

static const AstExpr *to_expr(Norm *n, Source src, Problem *problem);

static AstCallArg *args_from_items(Norm *n, const View *v, Problem *problem) {
    AstCallArg *args = ARENA_ALLOC_N(n->job->arena, AstCallArg, v->item_count ? v->item_count : 1);
    if (!args) {
        refuse(n, "out of memory");
        return NULL;
    }
    for (uint32_t i = 0; i < v->item_count; i++) {
        const AstExpr *value = to_expr(n, v->items[i].src, problem);
        if (!value) return NULL;
        args[i].label = v->items[i].label;
        args[i].loc = v->items[i].loc;
        args[i].value = (AstExpr *)(uintptr_t)value; /* the tree has no const members; nobody writes to it */
    }
    return args;
}

static const AstExpr *member_expr(Norm *n, const View *v, Problem *problem) {
    AstCallArg *args = v->has_items ? args_from_items(n, v, problem) : NULL;
    if (v->has_items && !args) return NULL;
    if (v->type || v->kind != VIEW_CASE) {
        refuse(n, "a pattern inside the arguments of a call is not supported");
        return NULL;
    }
    AstExpr *member = new_expr(n, EXPR_IMPLICIT_MEMBER, v->loc);
    if (!member) return NULL;
    member->as.ident = v->name;
    if (!v->has_items) return member;
    AstExpr *call = new_expr(n, EXPR_CALL, v->items_loc);
    if (!call) return NULL;
    call->as.call.callee = member;
    call->as.call.args = args;
    call->as.call.arg_count = v->item_count;
    return call;
}

static const AstExpr *expr_from_view(Norm *n, const View *v, Problem *problem) {
    AstExpr *e;
    const AstExpr *inner;
    switch (v->kind) {
        case VIEW_ANY:
            found(problem, v->loc, "'_' can only appear in a pattern or on the left side of an assignment");
            return NULL;
        case VIEW_TUPLE: {
            AstCallArg *args = args_from_items(n, v, problem);
            e = args ? new_expr(n, EXPR_TUPLE, v->loc) : NULL;
            if (!e) return NULL;
            e->as.tuple.elems = args;
            e->as.tuple.elem_count = v->item_count;
            return e;
        }
        case VIEW_OPTIONAL:
            inner = to_expr(n, v->inner, problem);
            e = inner ? new_expr(n, EXPR_OPTIONAL_CHAIN, v->loc) : NULL;
            if (e) e->as.unary.inner = (AstExpr *)(uintptr_t)inner;
            return e;
        case VIEW_CASE:
        case VIEW_EXPR: return member_expr(n, v, problem);
        case VIEW_NAME:
        case VIEW_CAST: break;
    }
    refuse(n, "a pattern inside the arguments of a call is not supported");
    return NULL;
}

/* The expression that was written, put together again if the parser took it for a pattern. NULL: refused, or
   `problem` says why it is not an expression. */
static const AstExpr *to_expr(Norm *n, Source src, Problem *problem) {
    if (src.pat && src.pat->kind == PAT_VALUE_BINDING) {
        bool is_var = src.pat->as.binding.is_var;
        found(problem, src.pat->loc, is_var ? "'var' binding pattern cannot appear in an expression"
                                            : "'let' binding pattern cannot appear in an expression");
        return NULL;
    }
    View v;
    if (!enter(n)) return NULL;
    const AstExpr *e = NULL;
    if (view(n, src, &v)) {
        if (!v.whole.expr) e = expr_from_view(n, &v, problem);
        else if (v.kind == VIEW_ANY) (void)expr_from_view(n, &v, problem);
        else if (!n->names.bind || !binds_name(n, v.whole.expr, problem)) e = v.whole.expr;
    }
    leave(n);
    return n->job->error ? NULL : e;
}

/* ---- Building patterns ---- */

static PmPat *new_pat(Norm *n, PmPatKind kind, const PmPlace *place, uint32_t sub_count) {
    if (!place) return NULL;
    PmPat *pat = ARENA_ALLOC(n->job->arena, PmPat);
    PmPat **subs = sub_count ? ARENA_ALLOC_N(n->job->arena, PmPat *, sub_count) : NULL;
    if (!pat || (sub_count && !subs)) return refuse(n, "out of memory");
    pat->kind = kind;
    pat->ast = n->ast;
    pat->place = place;
    pat->type = place->type;
    pat->subs = subs;
    pat->sub_count = sub_count;
    return pat;
}

static const PmPlace *part_place(Norm *n, const PmPat *pat, uint32_t index, PmType type) {
    if (pat->kind == PM_PAT_TUPLE) return pm_place_elem(n->job, pat->place, index, type);
    return pm_place_payload(n->job, pat->place, pat->case_index, index, type);
}

static PmPat *wrap_in_some(Norm *n, PmPat *pat, const PmPlace *outer) {
    while (pat && pat->place != outer) {
        PmPat *some = new_pat(n, PM_PAT_CASE, pat->place->base, 1);
        if (!some) return NULL;
        some->case_index = 1;
        some->subs[0] = pat;
        pat = some;
    }
    return pat;
}

/* The place `levels` Optionals further in. */
static const PmPlace *inside_optionals(Norm *n, const PmPlace *place, uint32_t levels) {
    PmTypeInfo info;
    for (uint32_t i = 0; place && i < levels; i++) {
        if (!describe(n->job, place->type, &info)) return NULL;
        place = pm_place_payload(n->job, place, 1, 0, info.wrapped);
    }
    return place;
}

static bool add_bind(Norm *n, AstIdent name, const PmPlace *place) {
    for (uint32_t i = 0; i < n->bind_count; i++) {
        const PmBind *old = &n->binds[i];
        if (!sv_eq(old->name.name, name.name)) continue;
        pm_diag(n->job, name.loc, true, "invalid redeclaration of '%.*s'", SV(name.name));
        if (old->is_var != n->names.is_var) {
            pm_diag(n->job, name.loc, true, "'%s' pattern binding must match previous '%s' pattern binding",
                    n->names.is_var ? "var" : "let", old->is_var ? "var" : "let");
        }
        return false;
    }
    if (n->bind_count == n->bind_cap) {
        if (n->bind_cap > UINT32_MAX / 2) return pm_refuse(n->job, "too many names in a pattern");
        uint32_t cap = n->bind_cap ? n->bind_cap * 2 : 4;
        PmBind *binds = ARENA_ALLOC_N(n->job->arena, PmBind, cap);
        if (!binds) return pm_refuse(n->job, "out of memory");
        if (n->bind_count) memcpy(binds, n->binds, n->bind_count * sizeof(PmBind));
        n->binds = binds;
        n->bind_cap = cap;
    }
    n->binds[n->bind_count++] = (PmBind){name, n->names.is_var, n->names.is_inout, place, place->type, NULL};
    return true;
}

static bool is_no_label(StrView label) {
    return label.len == 0 || sv_eq_cstr(label, "_");
}

static bool label_fits(Norm *n, const Item *item, StrView expected) {
    if (is_no_label(item->label) || sv_eq(item->label, expected)) return true;
    if (is_no_label(expected)) expected = sv_from_cstr("_");
    pm_diag(n->job, item->loc, true, "tuple pattern element label '%.*s' must be '%.*s'", SV(item->label),
            SV(expected));
    return false;
}

/* One sub-pattern per element. Goes on after an error in one of them to report the others. */
static PmPat *fill_subs(Norm *n, PmPat *pat, const Item *items, const PmElem *elems) {
    bool ok = pat != NULL;
    for (uint32_t i = 0; pat && i < pat->sub_count && !n->job->error; i++) {
        if (!label_fits(n, &items[i], elems[i].label)) return NULL;
        pat->subs[i] = normalize(n, items[i].src, part_place(n, pat, i, elems[i].type));
        ok = ok && pat->subs[i];
    }
    return ok ? pat : NULL;
}

static PmPat *tuple(Norm *n, const Item *items, uint32_t count, SrcLoc loc, const PmPlace *place) {
    PmTypeInfo info;
    if (!place->type) return refuse(n, "a tuple pattern needs the type of the matched value");
    if (!describe(n->job, place->type, &info)) return NULL;
    if (info.shape != PM_SHAPE_TUPLE) {
        pm_diag(n->job, loc, true, "tuple pattern cannot match values of the non-tuple type '%s'",
                type_name(n->job, place->type));
        return NULL;
    }
    if (count != info.elem_count) {
        pm_diag(n->job, loc, true, "tuple pattern has the wrong length for tuple type '%s'",
                type_name(n->job, place->type));
        return NULL;
    }
    return fill_subs(n, new_pat(n, PM_PAT_TUPLE, place, count), items, info.elems);
}

static PmPat *optional(Norm *n, const View *v, const PmPlace *place) {
    PmTypeInfo info;
    if (!place->type) return refuse(n, "an optional pattern needs the type of the matched value");
    if (!describe(n->job, place->type, &info)) return NULL;
    if (info.shape != PM_SHAPE_OPTIONAL) {
        pm_diag(n->job, v->loc, true, "optional pattern '?' cannot match value of non-optional type '%s'",
                type_name(n->job, place->type));
        return NULL;
    }
    PmPat *pat = new_pat(n, PM_PAT_CASE, place, 1);
    if (!pat) return NULL;
    pat->case_index = 1;
    pat->subs[0] = normalize(n, v->inner, part_place(n, pat, 0, info.wrapped));
    return pat->subs[0] ? pat : NULL;
}

/* A cast without its sub-pattern. */
static PmPat *new_cast(Norm *n, const PmPlace *place, PmType type) {
    PmPat *pat = new_pat(n, PM_PAT_IS, place, 1);
    if (!pat) return NULL;
    pat->cast_type = type;
    pat->test_id = n->job->next_test++;
    return pat;
}

static PmPat *cast(Norm *n, const View *v, const PmPlace *place) {
    bool has_inner = v->inner.pat || v->inner.expr;
    PmType type = written_type(n->job, v->type);
    if (!type) return refuse(n, "the type after 'is' or 'as' is not known");
    if (same_type(n->job, type, place->type)) {
        pm_diag(n->job, v->loc, false, "'%s' test is always true", has_inner ? "as" : "is");
        return has_inner ? normalize(n, v->inner, place) : new_pat(n, PM_PAT_ANY, place, 0);
    }
    const PmTypes *types = n->job->types;
    if (place->type && types->always_casts && types->always_casts(types->user, place->type, type)) {
        pm_diag(n->job, v->loc, false, "'%s' test is always true", has_inner ? "as" : "is");
    }
    PmPat *pat = new_cast(n, place, type);
    const PmPlace *value = pat ? pm_place_cast(n->job, place, pat->test_id, type) : NULL;
    if (!value) return NULL;
    pat->subs[0] = has_inner ? normalize(n, v->inner, value) : new_pat(n, PM_PAT_ANY, value, 0);
    return pat->subs[0] ? pat : NULL;
}

/* ---- Names after let, var and inout ---- */

static const char *binding_word(Names names) {
    return names.is_inout ? "inout" : names.is_var ? "var" : "let";
}

static Names start_binding(Norm *n, const AstPattern *pat) {
    Names old = n->names;
    n->names = (Names){true, pat->as.binding.is_var, pat->as.binding.is_inout};
    return old;
}

static void end_binding(Norm *n, const AstPattern *pat, Names old, uint32_t binds_before, bool ok) {
    if (ok && n->bind_count == binds_before) {
        pm_diag(n->job, pat->loc, false, "'%s' pattern has no effect; sub-pattern didn't bind any variables",
                binding_word(n->names));
    }
    n->names = old;
}

static PmPat *binding(Norm *n, const AstPattern *pat, const PmPlace *place) {
    uint32_t before = n->bind_count;
    Names old = start_binding(n, pat);
    PmPat *inner = normalize(n, from_pat(pat->as.binding.inner), place);
    end_binding(n, pat, old, before, inner != NULL);
    return inner;
}

/* ---- Associated values ---- */

static bool any_payload(Norm *n, PmPat *pat, const PmCase *c) {
    for (uint32_t i = 0; i < c->payload_count; i++) {
        pat->subs[i] = new_pat(n, PM_PAT_ANY, part_place(n, pat, i, c->payload[i].type), 0);
        if (!pat->subs[i]) return false;
    }
    return true;
}

/* `.a(let all)` for a case with several values: the name gets them as one tuple. */
static PmPat *bind_payload(Norm *n, PmPat *pat, const PmCase *c, AstIdent name) {
    const PmTypes *types = n->job->types;
    PmType type = types->payload_tuple ? types->payload_tuple(types->user, pat->type, pat->case_index) : NULL;
    if (!type) return refuse(n, "one name for several associated values is not supported here");
    const PmPlace *all = pm_place_payload(n->job, pat->place, pat->case_index, PM_ALL_PAYLOAD, type);
    return all && add_bind(n, name, all) && any_payload(n, pat, c) ? pat : NULL;
}

static PmPat *wrong_payload_length(Norm *n, const PmCase *c, SrcLoc loc) {
    pm_diag(n->job, loc, true, "tuple pattern has the wrong length for tuple type '%s'", payload_text(n->job, c));
    return NULL;
}

/* A single pattern for several values. `let_loc`: the `let` it is in, if any; `warn`: off if it has a label. */
static PmPat *whole_payload(Norm *n, Source src, PmPat *pat, const PmCase *c, const SrcLoc *let_loc, bool warn);

static PmPat *whole_payload_view(Norm *n, const View *v, PmPat *pat, const PmCase *c, const SrcLoc *let_loc,
                                 bool warn) {
    if (v->kind == VIEW_TUPLE && v->item_count == 1) return whole_payload(n, v->items[0].src, pat, c, NULL, warn);
    if (v->kind == VIEW_TUPLE) {
        if (warn && v->item_count > 1) {
            pm_diag(n->job, v->loc, false, "enum case '%.*s' has %" PRIu32 " associated values", SV(c->name),
                    c->payload_count);
        }
        if (v->item_count != c->payload_count) return wrong_payload_length(n, c, v->loc);
        return fill_subs(n, pat, v->items, c->payload);
    }
    if (warn) {
        pm_diag(n->job, let_loc ? *let_loc : v->loc, false,
                "enum case '%.*s' has %" PRIu32 " associated values; matching them as a tuple is deprecated",
                SV(c->name), c->payload_count);
    }
    if (v->kind == VIEW_ANY) return any_payload(n, pat, c) ? pat : NULL;
    if (v->kind == VIEW_NAME) return bind_payload(n, pat, c, v->name);
    if (v->kind == VIEW_OPTIONAL) {
        pm_diag(n->job, v->loc, true, "optional pattern '?' cannot match value of non-optional type '%s'",
                payload_text(n->job, c));
        return NULL;
    }
    return refuse(n, "a test of several associated values at once is not supported");
}

static PmPat *whole_payload(Norm *n, Source src, PmPat *pat, const PmCase *c, const SrcLoc *let_loc, bool warn) {
    if (!enter(n)) return NULL;
    PmPat *result = NULL;
    View v;
    if (src.pat && src.pat->kind == PAT_VALUE_BINDING) {
        uint32_t before = n->bind_count;
        Names old = start_binding(n, src.pat);
        result = whole_payload(n, from_pat(src.pat->as.binding.inner), pat, c, &src.pat->loc, warn);
        end_binding(n, src.pat, old, before, result != NULL);
    } else if (view(n, src, &v)) {
        result = whole_payload_view(n, &v, pat, c, let_loc, warn);
    }
    leave(n);
    return result;
}

/* A tuple pattern of other than one element behind parentheses and `let`? */
static bool is_tuple_source(Norm *n, Source src, SrcLoc *loc) {
    for (uint32_t i = 0; i < PM_MAX_DEPTH; i++) {
        View v;
        if (src.pat && src.pat->kind == PAT_VALUE_BINDING) {
            src = from_pat(src.pat->as.binding.inner);
            continue;
        }
        if (!view(n, src, &v) || v.kind != VIEW_TUPLE) return false;
        *loc = v.loc;
        if (v.item_count != 1) return true;
        src = v.items[0].src;
    }
    return false;
}

/* One value without a label. `.a(x, y)` also matches it if it is a pair. */
static PmPat *single_payload(Norm *n, const View *v, PmPat *pat, const PmCase *c) {
    PmTypeInfo info;
    const PmPlace *value = part_place(n, pat, 0, c->payload[0].type);
    if (!value || !describe(n->job, value->type, &info)) return NULL;
    bool is_plain = v->item_count == 1 && !v->items[0].label.len;
    if (!is_plain && info.shape == PM_SHAPE_TUPLE && info.elem_count > 1) {
        pm_diag(n->job, v->items_loc, false,
                "enum case '%.*s' has one associated value that is a tuple of %" PRIu32 " elements", SV(c->name),
                info.elem_count);
    }
    pat->subs[0] = v->item_count == 1 ? normalize(n, v->items[0].src, value)
                                      : tuple(n, v->items, v->item_count, v->items_loc, value);
    return pat->subs[0] ? pat : NULL;
}

static PmPat *payload(Norm *n, const View *v, PmPat *pat, const PmCase *c) {
    uint32_t count = c->payload_count;
    if (!count) {
        if (!v->has_items) return pat;
        pm_diag(n->job, v->name.loc, true, "pattern with associated values does not match enum case '%.*s'",
                SV(c->name));
        return NULL;
    }
    if (!v->has_items) return any_payload(n, pat, c) ? pat : NULL;
    if (count == 1 && !c->payload[0].label.len) return single_payload(n, v, pat, c);
    if (v->item_count != 1 && v->item_count != count) return wrong_payload_length(n, c, v->items_loc);
    const Item *first = v->items;
    if (count > 1 && v->item_count == 1) return whole_payload(n, first->src, pat, c, NULL, first->label.len == 0);
    SrcLoc loc;
    if (count == 1 && !first->label.len && is_tuple_source(n, first->src, &loc)) return wrong_payload_length(n, c, loc);
    return n->job->error ? NULL : fill_subs(n, pat, v->items, c->payload);
}

static PmPat *case_of(Norm *n, const View *v, const PmPlace *place, const PmTypeInfo *info, uint32_t index) {
    const PmCase *c = &info->cases[index];
    PmPat *pat = new_pat(n, PM_PAT_CASE, place, c->payload_count);
    if (!pat) return NULL;
    pat->case_index = index;
    return payload(n, v, pat, c);
}

/* ---- Members: enum cases or static members ---- */

static PmPat *compare(Norm *n, const AstExpr *expr, const PmPlace *place) {
    PmPat *pat = new_pat(n, PM_PAT_EXPR, place, 0);
    if (!pat) return NULL;
    pat->expr = expr;
    pat->test_id = n->job->next_test++;
    return pat;
}

static PmPat *no_member(Norm *n, const View *v, PmType owner) {
    pm_diag(n->job, v->name.loc, true, "type '%s' has no member '%.*s'", type_name(n->job, owner), SV(v->name.name));
    return NULL;
}

/* `.foo` that is no case: compared with `~=`. `owner` (may be NULL) is the type that was searched for the case. */
static PmPat *static_member(Norm *n, const View *v, const PmPlace *place, PmType owner) {
    PmTypeInfo info;
    Problem problem = {0};
    if (n->job->error || !describe(n->job, owner, &info)) return NULL;
    const AstExpr *expr = to_expr(n, v->whole, &problem);
    if (expr) return compare(n, expr, place);
    if (n->job->error) return NULL;
    if (has_cases(&info)) return no_member(n, v, owner);
    pm_diag(n->job, problem.loc, true, "%s", problem.text ? problem.text : "this pattern is not an expression");
    return NULL;
}

static bool warn_about_none(Norm *n, const View *v, const PmPlace *place) {
    PmTypeInfo info;
    PmType inner = NULL;
    uint32_t levels = 0;
    if (!describe_innermost(n->job, place->type, &info, &inner, &levels)) return false;
    if (find_case(n->job, &info, v->name.name) == NO_CASE) return !n->job->error;
    pm_diag(n->job, v->name.loc, false, "assuming you mean '%s.none'; did you mean '%s.none' instead?",
            optional_text(n->job, inner, levels), type_name(n->job, inner));
    return true;
}

/* `.a`: a case of the matched type, else of the type inside its Optionals, else a static member. */
static PmPat *implicit_case(Norm *n, const View *v, const PmPlace *place) {
    PmTypeInfo info;
    PmType inner = NULL;
    uint32_t levels = 0;
    if (!place->type) return refuse(n, "a member pattern needs the type of the matched value");
    if (!describe(n->job, place->type, &info)) return NULL;
    uint32_t index = find_case(n->job, &info, v->name.name);
    if (index != NO_CASE) {
        bool is_none = info.shape == PM_SHAPE_OPTIONAL && index == 0;
        return !is_none || warn_about_none(n, v, place) ? case_of(n, v, place, &info, index) : NULL;
    }
    if (n->job->error || !describe_innermost(n->job, place->type, &info, &inner, &levels)) return NULL;
    index = find_case(n->job, &info, v->name.name);
    if (index == NO_CASE) return static_member(n, v, place, place->type);
    const PmPlace *value = inside_optionals(n, place, levels);
    return value ? wrap_in_some(n, case_of(n, v, value, &info, index), place) : NULL;
}

/* The `E` of `Outer.E<Int>` */
static StrView nominal_name(const char *text) {
    size_t end = strlen(text);
    if (end && text[end - 1] == '>') {
        uint32_t open = 0;
        do {
            end--;
            if (text[end] == '>' && !(end && text[end - 1] == '-')) open++;
            else if (text[end] == '<') open--;
        } while (end && open);
    }
    size_t start = end;
    while (start && text[start - 1] != '.') start--;
    return sv_make(text + start, (uint32_t)(end - start));
}

/* `G.a` and `Optional.some`: the generic arguments come from the matched type. */
static bool names_generic_type(const PmJob *job, const AstType *written, const PmPlace *place) {
    PmTypeInfo info = {0};
    if (!place->type || written->kind != TYPE_NAMED || written->as.named.generic_arg_count) return false;
    if (!job->types->info(job->types->user, place->type, &info)) return false;
    StrView name = written->as.named.name.name;
    if (info.shape == PM_SHAPE_OPTIONAL) return sv_eq_cstr(name, "Optional");
    const char *text = type_name(job, place->type);
    size_t len = strlen(text);
    return info.shape == PM_SHAPE_ENUM && len && text[len - 1] == '>' && sv_eq(nominal_name(text), name);
}

/* `X.a` where the caller knows no type X. X is then a variable, or a type that may well be an enum. */
static PmPat *unknown_base(Norm *n, const View *v, const PmPlace *place) {
    PmTypeInfo info;
    if (!describe(n->job, place->type, &info)) return NULL;
    const AstType *base = v->type;
    while (base->kind == TYPE_OPTIONAL) base = base->as.unary.inner; /* `x?.a` */
    StrView name = base->kind == TYPE_NAMED ? base->as.named.name.name : sv_empty();
    bool is_variable = name.len && ((name.ptr[0] >= 'a' && name.ptr[0] <= 'z') || name.ptr[0] == '_');
    bool may_be_case = info.shape == PM_SHAPE_OTHER || find_case(n->job, &info, v->name.name) != NO_CASE;
    if (!v->whole.expr || (!is_variable && may_be_case)) {
        pm_refuse(n->job, "the type '%.*s' in a pattern is not known", SV(name));
        return NULL;
    }
    return static_member(n, v, place, NULL);
}

/* `E.a` against an existential: a cast to E, then the case. */
static PmPat *case_after_cast(Norm *n, const View *v, const PmPlace *place, PmType type, const PmTypeInfo *info,
                              uint32_t index) {
    PmPat *pat = new_cast(n, place, type);
    const PmPlace *value = pat ? pm_place_cast(n->job, place, pat->test_id, type) : NULL;
    if (!value) return NULL;
    pat->subs[0] = case_of(n, v, value, info, index);
    return pat->subs[0] ? pat : NULL;
}

static PmPat *qualified_case(Norm *n, const View *v, const PmPlace *place) {
    PmTypeInfo info, subject;
    PmType type = written_type(n->job, v->type);
    if (!same_type(n->job, type, place->type) && names_generic_type(n->job, v->type, place)) type = place->type;
    if (!type) return unknown_base(n, v, place);
    if (!describe(n->job, type, &info)) return NULL;
    uint32_t index = find_case(n->job, &info, v->name.name);
    if (index == NO_CASE) return static_member(n, v, place, type);
    if (same_type(n->job, type, place->type)) return case_of(n, v, place, &info, index);
    if (!describe(n->job, place->type, &subject)) return NULL;
    if (subject.shape == PM_SHAPE_OTHER) return case_after_cast(n, v, place, type, &info, index);
    pm_diag(n->job, v->name.loc, true, "pattern of type '%s' cannot match '%s'", type_name(n->job, type),
            type_name(n->job, place->type));
    return NULL;
}

/* ---- Expressions ---- */

static PmPat *nil_literal(Norm *n, const AstExpr *e, const PmPlace *place) {
    PmTypeInfo info;
    if (!place->type) return refuse(n, "'nil' needs the type of the matched value");
    if (!describe(n->job, place->type, &info)) return NULL;
    return info.shape == PM_SHAPE_OPTIONAL ? new_pat(n, PM_PAT_CASE, place, 0) : compare(n, e, place);
}

/* `true` also matches a Bool inside Optionals. */
static PmPat *bool_literal(Norm *n, const AstExpr *e, const PmPlace *place) {
    PmTypeInfo info;
    PmType inner = NULL;
    uint32_t levels = 0;
    if (!place->type) return refuse(n, "'true' or 'false' needs the type of the matched value");
    if (!describe_innermost(n->job, place->type, &info, &inner, &levels)) return NULL;
    if (info.shape != PM_SHAPE_BOOL) return compare(n, e, place);
    PmPat *pat = new_pat(n, PM_PAT_BOOL, inside_optionals(n, place, levels), 0);
    if (pat) pat->case_index = e->as.bool_val;
    return wrap_in_some(n, pat, place);
}

/* `a` or `a(1)` in a static method of the enum is its case, elsewhere a variable or function. */
static bool may_be_unqualified_case(Norm *n, const AstExpr *e, const PmPlace *place) {
    PmTypeInfo info;
    PmType inner = NULL;
    uint32_t levels = 0;
    if (e->kind == EXPR_CALL) e = e->as.call.callee;
    if (!e || e->kind != EXPR_IDENT || !place->type) return false;
    if (!describe_innermost(n->job, place->type, &info, &inner, &levels)) return true;
    return find_case(n->job, &info, e->as.ident.name) != NO_CASE || n->job->error;
}

static PmPat *expression(Norm *n, const View *v, const PmPlace *place) {
    Problem problem = {0};
    const AstExpr *e = v->whole.expr;
    if (e && e->kind == EXPR_NIL) return nil_literal(n, e, place);
    if (e && e->kind == EXPR_BOOL) return bool_literal(n, e, place);
    if (e && may_be_unqualified_case(n, e, place)) {
        return refuse(n, "cannot tell whether a name in a pattern is a case of the enum or a variable");
    }
    if (e && n->names.bind && e->kind == EXPR_CAST && sv_eq_cstr(e->as.cast.op, "as?")) {
        pm_diag(n->job, e->loc, true, "cannot conditionally downcast in a type-casting pattern");
        return NULL;
    }
    e = to_expr(n, v->whole, &problem);
    if (e) return compare(n, e, place);
    if (problem.text && !n->job->error) pm_diag(n->job, problem.loc, true, "%s", problem.text);
    return NULL;
}

static PmPat *normalize_view(Norm *n, const View *v, const PmPlace *place) {
    switch (v->kind) {
        case VIEW_ANY: return new_pat(n, PM_PAT_ANY, place, 0);
        case VIEW_NAME: return add_bind(n, v->name, place) ? new_pat(n, PM_PAT_ANY, place, 0) : NULL;
        case VIEW_TUPLE:
            if (v->item_count == 1) return normalize(n, v->items[0].src, place); /* only parentheses */
            return tuple(n, v->items, v->item_count, v->loc, place);
        case VIEW_CASE: return v->type ? qualified_case(n, v, place) : implicit_case(n, v, place);
        case VIEW_OPTIONAL: return optional(n, v, place);
        case VIEW_CAST: return cast(n, v, place);
        case VIEW_EXPR: return expression(n, v, place);
    }
    return refuse(n, "unknown pattern");
}

/* NULL: refused, or an error was reported. */
static PmPat *normalize(Norm *n, Source src, const PmPlace *place) {
    if (!place || n->job->error || !enter(n)) return NULL;
    const AstPattern *outer = n->ast;
    if (src.pat) n->ast = src.pat;
    PmPat *pat = NULL;
    View v;
    if (src.pat && src.pat->kind == PAT_VALUE_BINDING) pat = binding(n, src.pat, place);
    else if (view(n, src, &v)) pat = normalize_view(n, &v, place);
    n->ast = outer;
    leave(n);
    return n->job->error ? NULL : pat;
}

/* ---- Clauses ---- */

static const PmBind *find_bind(const PmBind *binds, uint32_t count, StrView name) {
    for (uint32_t i = 0; i < count; i++) {
        if (sv_eq(binds[i].name.name, name)) return &binds[i];
    }
    return NULL;
}

static bool bound_in_every_pattern(PmJob *job, const PmBind *bind, const PmBind *other) {
    if (other) return true;
    pm_diag(job, bind->name.loc, true, "'%.*s' must be bound in every pattern", SV(bind->name.name));
    return false;
}

static bool same_bind(PmJob *job, const PmBind *bind, const PmBind *first) {
    if (bind->is_var != first->is_var || bind->is_inout != first->is_inout) {
        pm_diag(job, bind->name.loc, true, "'%s' pattern binding must match previous '%s' pattern binding",
                binding_word((Names){true, bind->is_var, bind->is_inout}),
                binding_word((Names){true, first->is_var, first->is_inout}));
        return false;
    }
    if (bind->type == first->type || same_type(job, bind->type, first->type)) return true;
    if (!bind->type || !first->type) return pm_refuse(job, "the type of a name is known in one pattern only");
    pm_diag(job, bind->name.loc, true, "pattern variable bound to type '%s', expected type '%s'",
            type_name(job, bind->type), type_name(job, first->type));
    return false;
}

/* `case a, b:` must bind the same names in both. */
static bool same_names(PmJob *job, const PmClause *first, const Norm *n) {
    bool ok = true;
    for (uint32_t i = 0; i < n->bind_count; i++) {
        const PmBind *other = find_bind(first->binds, first->bind_count, n->binds[i].name.name);
        ok = bound_in_every_pattern(job, &n->binds[i], other) && same_bind(job, &n->binds[i], other) && ok;
    }
    for (uint32_t i = 0; i < first->bind_count; i++) {
        const PmBind *other = find_bind(n->binds, n->bind_count, first->binds[i].name.name);
        ok = bound_in_every_pattern(job, &first->binds[i], other) && ok;
    }
    return ok;
}

static const PmClause *first_pattern_of(const PmJob *job, uint32_t body) {
    for (size_t i = job->clause_count; i > 0 && job->clauses[i - 1].body == body; i--) {
        if (job->clauses[i - 1].pattern == 0) return &job->clauses[i - 1];
    }
    return NULL;
}

/* A clause for the finished pattern of `n`; NULL if it was refused. */
static PmClause *finish_clause(Norm *n, PmPat *pat, SrcLoc loc, const AstExpr *where, uint32_t body, uint32_t pattern) {
    PmJob *job = n->job;
    if (!pat || job->error) return NULL;
    const PmClause *first = pattern ? first_pattern_of(job, body) : NULL;
    if (first && !same_names(job, first, n)) return NULL;
    PmClause *clause = pm_add_clause(job);
    if (!clause) return NULL;
    clause->pat = pat;
    clause->where = where;
    clause->binds = n->binds;
    clause->bind_count = n->bind_count;
    clause->body = body;
    clause->pattern = pattern;
    clause->loc = loc;
    return clause;
}

static bool can_start(PmJob *job) {
    if (job->error) return false;
    const PmTypes *types = job->types;
    if (types && types->info && types->written && types->same && types->name) return true;
    return pm_refuse(job, "the types of the matched value cannot be asked for");
}

static PmClause *add_clause(PmJob *job, SrcLoc loc, const AstPattern *pat, Names names, const AstExpr *where,
                            uint32_t body, uint32_t pattern) {
    Norm n = {.job = job, .names = names};
    if (!can_start(job)) return NULL;
    PmPat *result = normalize(&n, from_pat(pat), job->subject);
    return finish_clause(&n, result, loc, where, body, pattern);
}

bool pm_add_pattern(PmJob *job, const AstPattern *pat, const AstExpr *where, uint32_t body, uint32_t pattern) {
    return add_clause(job, pat ? pat->loc : (SrcLoc){0}, pat, (Names){0}, where, body, pattern) != NULL;
}

/* default, or a catch without a pattern: matches everything. */
static PmClause *add_catch_all(PmJob *job, SrcLoc loc, const AstExpr *where, uint32_t body, uint32_t pattern,
                               const char *name) {
    Norm n = {.job = job};
    if (!can_start(job)) return NULL;
    if (name && !add_bind(&n, (AstIdent){.name = sv_from_cstr(name), .loc = loc}, job->subject)) return NULL;
    PmClause *clause = finish_clause(&n, new_pat(&n, PM_PAT_ANY, job->subject, 0), loc, where, body, pattern);
    if (clause) clause->is_default = !where;
    return clause;
}

/* The statement behind its labels; the job takes its location unless the caller gave one. */
static const AstStmt *open_statement(PmJob *job, const AstStmt *stmt, AstStmtKind kind) {
    while (stmt && stmt->kind == STMT_LABELED) stmt = stmt->as.labeled.stmt;
    if (!stmt || stmt->kind != kind) {
        pm_refuse(job, "this is not the statement that was expected");
        return NULL;
    }
    if (!job->loc.line) job->loc = stmt->loc;
    return can_start(job) ? stmt : NULL;
}

/* `@unknown default` and `@unknown case _` */
static bool add_unknown_case(PmJob *job, const AstSwitchCase *sc, uint32_t body) {
    PmClause *clause;
    SrcLoc loc = sc->loc; /* of `@unknown`; the word after it is not in the tree */
    loc.offset += loc.len + 1;
    loc.col += loc.len + 1;
    loc.len = sc->is_default ? 7 : 4;
    if (sc->is_default) {
        clause = add_catch_all(job, loc, NULL, body, 0, NULL);
    } else if (sc->pattern_count != 1) {
        pm_diag(job, loc, true, "'@unknown' cannot be applied to multiple patterns");
        return false;
    } else if (sc->where_clauses && sc->where_clauses[0]) {
        pm_diag(job, sc->patterns[0]->loc, true, "'where' cannot be used with '@unknown'");
        return false;
    } else {
        clause = add_clause(job, loc, sc->patterns[0], (Names){0}, NULL, body, 0);
    }
    if (!clause) return false;
    if (clause->pat->kind != PM_PAT_ANY || clause->bind_count) {
        pm_diag(job, sc->patterns[0]->loc, true, "'@unknown' is only supported for catch-all cases (\"case _\")");
        return false;
    }
    clause->is_default = true;
    clause->is_unknown = true;
    return true;
}

static bool add_switch_case(PmJob *job, const AstSwitchCase *sc, uint32_t body) {
    if (sc->if_config_count) return pm_refuse(job, "'#if' around the cases of a switch has to be resolved first");
    if (sc->directive) {
        const AstExpr *e = sc->directive;
        bool is_warning = e->kind == EXPR_POUND_EXPR && sv_eq_cstr(e->as.pound.name, "#warning");
        return is_warning || pm_refuse(job, "a directive between the cases of a switch has to be resolved first");
    }
    if (sc->is_unknown) return add_unknown_case(job, sc, body);
    if (sc->is_default) return add_catch_all(job, sc->loc, NULL, body, 0, NULL) != NULL;
    bool ok = sc->pattern_count > 0 || pm_refuse(job, "a case has no pattern");
    for (uint32_t i = 0; i < sc->pattern_count && !job->error; i++) {
        const AstExpr *where = sc->where_clauses ? sc->where_clauses[i] : NULL;
        ok = add_clause(job, sc->loc, sc->patterns[i], (Names){0}, where, body, i) && ok;
    }
    return ok;
}

bool pm_add_switch(PmJob *job, const AstStmt *switch_stmt) {
    const AstStmt *stmt = open_statement(job, switch_stmt, STMT_SWITCH);
    if (!stmt) return false;
    bool ok = true;
    for (uint32_t i = 0; i < stmt->as.switch_stmt.case_count && !job->error; i++) {
        ok = add_switch_case(job, &stmt->as.switch_stmt.cases[i], i) && ok;
    }
    return ok && !job->error;
}

/* `case let x: T = ...`: the value is converted to T before it is matched, so T has to be the matched type. */
static bool annotation_fits(PmJob *job, const AstType *written, PmType type) {
    if (!written || same_type(job, written_type(job, written), type)) return true;
    return pm_refuse(job, "the type written after a pattern is not the type of the matched value");
}

/* `if let x = value`: the pattern matches what is inside the Optional. */
static bool add_optional_binding(PmJob *job, const AstCondition *cond) {
    Norm n = {.job = job, .ast = cond->pattern, .names = {.bind = true, .is_var = cond->is_var}};
    PmTypeInfo info;
    if (!cond->pattern) return pm_refuse(job, "a condition has no pattern");
    if (!job->subject_type) return pm_refuse(job, "a name in a condition needs the type of the value");
    if (cond->pattern->kind == PAT_OPTIONAL) {
        pm_diag(job, cond->pattern->loc, true, "pattern matching in a condition implicitly unwraps optionals");
        return false;
    }
    if (!describe(job, job->subject_type, &info)) return false;
    if (info.shape != PM_SHAPE_OPTIONAL) {
        pm_diag(job, cond->loc, true, "initializer for conditional binding must have Optional type, not '%s'",
                type_name(job, job->subject_type));
        return false;
    }
    if (!annotation_fits(job, cond->type, info.wrapped)) return false;
    PmPat *some = new_pat(&n, PM_PAT_CASE, job->subject, 1);
    if (!some) return false;
    some->case_index = 1;
    some->subs[0] = normalize(&n, from_pat(cond->pattern), part_place(&n, some, 0, info.wrapped));
    return some->subs[0] && finish_clause(&n, some, cond->loc, NULL, 0, 0);
}

bool pm_add_condition(PmJob *job, const AstCondition *cond) {
    if (!can_start(job)) return false;
    if (!cond || (cond->kind != COND_BINDING && cond->kind != COND_CASE)) {
        return pm_refuse(job, "a condition without a pattern");
    }
    if (!job->loc.line) job->loc = cond->loc;
    if (cond->kind == COND_BINDING) return add_optional_binding(job, cond);
    return annotation_fits(job, cond->type, job->subject_type) &&
           add_clause(job, cond->loc, cond->pattern, (Names){0}, NULL, 0, 0) != NULL;
}

bool pm_add_for_in(PmJob *job, const AstStmt *for_in) {
    const AstStmt *stmt = open_statement(job, for_in, STMT_FOR_IN);
    if (!stmt) return false;
    Names names = {.bind = !stmt->as.for_in.is_case};
    return annotation_fits(job, stmt->as.for_in.type, job->subject_type) &&
           add_clause(job, stmt->loc, stmt->as.for_in.pattern, names, stmt->as.for_in.where_expr, 0, 0) != NULL;
}

static bool add_catch(PmJob *job, const AstCatchClause *cc, uint32_t body) {
    if (!cc->pattern_count) return add_catch_all(job, cc->loc, NULL, body, 0, "error") != NULL;
    bool ok = true;
    for (uint32_t i = 0; i < cc->pattern_count && !job->error; i++) {
        const AstExpr *where = cc->where_clauses ? cc->where_clauses[i] : NULL;
        const AstPattern *pat = cc->patterns[i];
        const PmClause *clause = pat ? add_clause(job, cc->loc, pat, (Names){0}, where, body, i)
                                     : add_catch_all(job, cc->loc, where, body, i, "error");
        ok = clause && ok;
    }
    return ok;
}

bool pm_add_catches(PmJob *job, const AstStmt *do_stmt) {
    const AstStmt *stmt = open_statement(job, do_stmt, STMT_DO);
    if (!stmt) return false;
    bool ok = true;
    for (uint32_t i = 0; i < stmt->as.do_stmt.catch_count && !job->error; i++) {
        ok = add_catch(job, &stmt->as.do_stmt.catches[i], i) && ok;
    }
    return ok && !job->error;
}
