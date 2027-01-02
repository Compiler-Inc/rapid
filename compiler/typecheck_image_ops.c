#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Operators over the declarations of the program and of the SDK image.
 *
 * A tree of operators is solved as a whole, since a literal in it takes its type from the other
 * end of the tree. From the leaves up, each node keeps for every type that it can have the best
 * way to get there: the overload and what the operands are then. The context picks one at the
 * root. The work grows with the length of the tree, not with the number of combinations. */

#define NOWHERE UINT32_MAX

/* What a solution needs, the worst first: overloads that the system may not have, disfavored ones, a T! that is unwrapped
 * (it is a T? wherever that is enough, measured for == and !=), `.member` found only inside of the Optional that is wanted, conversions between CGFloat and Double, literals of another than their default
 * type, then the other conversions. */
typedef uint64_t Score;
#define MISSING (1ull << 58)
#define DISFAVORED (1ull << 54)
#define FORCED (1ull << 50)
#define THROUGH_OPTIONAL (1ull << 48)
#define FLOAT_CONVERSION (1ull << 32)
#define OTHER_LITERAL (1ull << 16)
#define BOXED_BY_CONTEXT (64u * OTHER_LITERAL)
#define OPTIONAL_WRAP (1ull << 8)
#define CONVERSION 1ull

static unsigned unwraps(Score s) { return (unsigned)(s / FORCED % (DISFAVORED / FORCED)); }

typedef struct Op {
    TcSpecCand cand;
    uint32_t protocol;             /* declaring protocol, index + 1 */
    bool in_extension;             /* of that protocol, so not one of its requirements */
    bool generic;
    uint32_t system;               /* the first that has it */
} Op;

typedef struct Choice {
    TcType *type;
    Score score;
    const Op *op;
    TcType *self;                  /* for an operator of a protocol */
    TcType **bound;                /* the generic parameters: of the owner, then its own */
    TcType *want[2];               /* what the operands are converted to */
    uint32_t pick[2];              /* the choice of an operand that is an operator */
    bool unknown, ambiguous;
    bool member_unknown;           /* a missing implicit member or an unresolved contextual operand */
    bool held_back;                /* tried after the generic ones: disfavored by its author, or not on every system */
} Choice;

typedef enum NodeKind {
    NODE_VALUE,
    NODE_LITERAL,                  /* a number, true, false or nil */
    NODE_CONTEXT,                  /* depends on the type it is used as; `type` is what it is without one, if anything */
    NODE_PLACE,                    /* `&x`, which a pointer takes; `type` is that of x */
    NODE_OPEN,                     /* a value whose type is still to be found, such as a parameter of a closure */
    NODE_OPERATOR,
} NodeKind;

/* What an operand that depends on its context gave for a type. */
typedef struct Tried { TcType *want; bool fits, unknown, member_unknown; Score score; struct Tried *next; } Tried;

typedef struct Node {
    NodeKind kind;
    const AstExpr *expr;
    const AstExpr *written;        /* with the parentheses around it */
    struct Node *side[2];
    uint32_t arity, depth;
    TcLitKind literal;             /* TC_LIT_NONE for true and false */
    TcType *type;                  /* of a value */
    TcType *held;                  /* what the value has in it that is declared as T!, or NULL */
    Tried *tried;
    Choice *choices;
    uint32_t count, cap;
    bool target;                   /* the left side of `+=` */
    bool failed;                   /* has an error of its own */
    bool untyped;                  /* has no type alone, though it is no literal or shorthand */
    bool named;                    /* a literal through a name: $0 in reduce(0) { $0 + $1.size } */
    bool waits;                    /* its operands fit no overload alone, but may once its type is known */
    TcType *solved, *asked;        /* CGFloat or Double: what it is, and what the operator above wants */
    struct Node *above;
    uint32_t place;
    bool late;
} Node;

typedef struct Solver {
    TcContext *ctx;
    TcType *expected;
    const AstExpr *member;         /* that is taken from the result, or NULL */
    bool optional_base;            /* the base sits directly under optional chaining (`?.`, `?[`, `?(`) */
    bool unknown;
    bool member_unknown;           /* true while s->unknown came only from absent implicit members */
    bool boxing;                   /* the type that is tried is a box and comes from the context */
    bool retried;                  /* guarded single retry after committing a known operand binds a closure param */
} Solver;

/* ---- The operators of the image ---- */

typedef struct OpEntry {
    SdkDeclId id;
    SdkDeclId param[2];            /* SDK_NONE unless both the type and its declaration are fixed */
    const Op *op;                  /* read on first use */
} OpEntry;

typedef struct OpKey { SdkDeclId type; uint32_t entry; } OpKey;

/* An operator that a type, a protocol or an extension of the program declares. */
typedef struct OwnOp {
    const TcMemberDef *member;
    const Op *op;                  /* read on first use */
} OwnOp;

enum { OP_GROUPS = 32, OP_VIEWS = 16 };
typedef struct OpDecl { SdkDeclId id; bool member; } OpDecl;

typedef struct OpGroup {
    StrView name;
    uint32_t arity, count;
    uint64_t fixity;
    OpDecl *decls;
    struct OpTable *views[OP_VIEWS];
    struct OpGroup *next;
} OpGroup;

typedef struct OpTables {
    OpGroup *groups[OP_GROUPS];
    OwnOp *own;                    /* all of the program, whatever their names are */
    uint32_t own_count, own_cap;
    uint32_t scanned, kept;        /* types that get no more members, and the operators of these */
} OpTables;

typedef struct OpTable {
    uint32_t imports, file;
    OpEntry *entries;
    uint32_t count, generic_count, key_count[2];
    uint32_t *generic;             /* entries without a fixed operand type */
    OpKey *keys[2];                /* by operand type, sorted */
    uint32_t taking[3][3];         /* overloads that take nothing, a Double or a CGFloat on each side, plus 1 */
    uint8_t floats;                /* 2 if one makes a Double of Doubles, 1 if none does */
    struct OpTable *next;
} OpTable;

static int by_type(const void *a, const void *b) {
    const OpKey *x = a, *y = b;
    if (x->type != y->type) return x->type < y->type ? -1 : 1;
    return x->entry < y->entry ? -1 : x->entry > y->entry;
}

static bool fits_place(const SdkDecl *d, uint32_t arity, uint64_t fixity) {
    if (arity == 2) return true;
    uint64_t have = d->mods & (MOD_PREFIX | MOD_POSTFIX);
    return !have || have == fixity;
}

static void add_entry(TcContext *ctx, OpTable *t, SdkDeclId id, uint32_t arity) {
    SdkSignature sig;
    if (!sdk_signature(tc_image(ctx), id, &sig) || sig.param_count != arity) return;
    OpEntry e = {.id = id};
    for (uint32_t i = 0; i < arity; ++i)
        if (!(sig.params[i].flags & (SDK_PARAM_GENERIC | SDK_PARAM_SELF | SDK_PARAM_EXISTENTIAL | SDK_PARAM_TUPLE |
                                     SDK_PARAM_FUNCTION | SDK_PARAM_METATYPE | SDK_PARAM_PACK)))
            e.param[i] = sig.params[i].nominal;
    uint32_t n = t->count++;
    t->entries[n] = e;
    if (e.param[0] == SDK_NONE && e.param[1] == SDK_NONE) t->generic[t->generic_count++] = n;
    for (uint32_t i = 0; i < 2; ++i)
        if (e.param[i] != SDK_NONE) t->keys[i][t->key_count[i]++] = (OpKey){e.param[i], n};
}

static OpTables *operator_tables(TcContext *ctx) {
    OpTables **slot = (OpTables **)tc_image_operator_tables(ctx);
    if (!*slot) {
        *slot = ARENA_ALLOC(&ctx->arena, OpTables);
        **slot = (OpTables){0};
    }
    return *slot;
}

/* The declaration order and fixity of an operator belong to the image.
 * Visibility, the opened overloads and their ranking belong to a view. */
static OpGroup *operator_group(TcContext *ctx, StrView name, uint32_t arity, uint64_t fixity) {
    OpGroup **slot = &operator_tables(ctx)->groups[sv_hash(name) % OP_GROUPS];
    for (OpGroup *group = *slot; group; group = group->next)
        if (group->arity == arity && group->fixity == fixity && sv_eq(group->name, name)) return group;
    SdkImage *sdk = tc_image(ctx);
    SdkIds ids = sdk_operator_functions(sdk, name);
    OpGroup *group = ARENA_ALLOC(&ctx->arena, OpGroup);
    group->name = arena_copy_sv(&ctx->arena, name);
    group->arity = arity;
    group->fixity = fixity;
    group->decls = ids.count ? ARENA_ALLOC_N(&ctx->arena, OpDecl, ids.count) : NULL;
    for (uint32_t i = 0; i < ids.count; ++i) {
        SdkDecl d;
        if (sdk_decl(sdk, ids.ids[i], &d) && fits_place(&d, arity, fixity))
            group->decls[group->count++] = (OpDecl){ids.ids[i], d.nominal != SDK_NONE};
    }
    group->next = *slot;
    return *slot = group;
}

static OpTable *image_operators(TcContext *ctx, StrView name, uint32_t arity, uint64_t fixity) {
    const uint32_t file = ctx->opts.members_need_import && ctx->cur_file < ctx->own_file_count ? ctx->cur_file : UINT32_MAX;
    const uint32_t imports = tc_import_key(ctx);
    OpGroup *group = operator_group(ctx, name, arity, fixity);
    OpTable **slot = &group->views[(file ^ imports) % OP_VIEWS];
    for (OpTable *t = *slot; t; t = t->next)
        if (t->imports == imports && t->file == file) return t;
    /* Nobody has the type at hand here: that its own module declares the operator says nothing. */
    TcScratchMark mark = tc_scratch_mark(ctx);
    SdkDeclId *visible = group->count ? TC_SCRATCH_N(ctx, SdkDeclId, group->count) : NULL;
    uint32_t count = 0;
    for (uint32_t i = 0; i < group->count; ++i) {
        const OpDecl *d = &group->decls[i];
        if (d->member ? tc_image_sees_member(ctx, SDK_NONE, d->id) : tc_image_sees(ctx, d->id))
            visible[count++] = d->id;
    }
    OpTable *t = ARENA_ALLOC(&ctx->arena, OpTable);
    t->file = file;
    t->imports = imports;
    t->entries = ARENA_ALLOC_N(&ctx->arena, OpEntry, count + 1u);
    t->generic = ARENA_ALLOC_N(&ctx->arena, uint32_t, count + 1u);
    for (uint32_t i = 0; i < 2; ++i) t->keys[i] = ARENA_ALLOC_N(&ctx->arena, OpKey, count + 1u);
    for (uint32_t i = 0; i < count; ++i) add_entry(ctx, t, visible[i], arity);
    tc_scratch_release(ctx, mark);
    for (uint32_t i = 0; i < 2; ++i) qsort(t->keys[i], t->key_count[i], sizeof(OpKey), by_type);
    t->next = *slot;
    return *slot = t;
}

/* ---- Overloads ---- */

/* The operands of an operator have no labels, whatever its declaration says. */
static void drop_labels(TcContext *ctx, TcSpecCand *cand) {
    if (!cand->param_count || !cand->params) return;
    TcFuncParamInfo *params = tc_alloc_params(ctx, cand->param_count);
    memcpy(params, cand->params, sizeof(*params) * cand->param_count);
    for (uint32_t i = 0; i < cand->param_count; ++i) params[i].label = sv_from_cstr("_");
    cand->params = params;
}

static const Op *member_op(TcContext *ctx, const TcMemberDef *m) {
    Op *op = ARENA_ALLOC(&ctx->arena, Op);
    memset(op, 0, sizeof(*op));
    op->cand = tc_member_to_cand(ctx, m, NULL, m->owner_type_idx, tc_sv_to_cstr(&ctx->arena, m->name));
    if (m->owner_type_idx < ctx->typedef_count && ctx->typedefs[m->owner_type_idx].kind == TC_NOM_PROTOCOL)
        op->protocol = m->owner_type_idx + 1u;
    op->in_extension = m->is_protocol_default;
    drop_labels(ctx, &op->cand);
    op->generic = op->protocol || op->cand.gen_param_count || op->cand.owner_gen_param_count;
    op->system = tc_system_of(ctx, &op->cand);
    return op;
}

static const Op *function_op(TcContext *ctx, const TcSymbol *sym) {
    Op *op = ARENA_ALLOC(&ctx->arena, Op);
    memset(op, 0, sizeof(*op));
    op->cand = tc_sym_to_cand(sym, tc_sv_to_cstr(&ctx->arena, sym->name));
    drop_labels(ctx, &op->cand);
    op->generic = op->cand.gen_param_count != 0;
    op->system = tc_system_of(ctx, &op->cand);
    return op;
}

static const Op *entry_op(TcContext *ctx, OpEntry *e) {
    if (e->op) return e->op;
    const TcMemberDef *m = tc_image_member(ctx, e->id);
    if (m) return e->op = member_op(ctx, m);
    const TcSymbol *sym = tc_image_symbol(ctx, e->id);
    return sym ? e->op = function_op(ctx, sym) : NULL;
}

/* ---- Types ---- */

static TcType *plain(TcContext *ctx, TcType *type) {
    return tc_apply_body_eqs(ctx, tc_underlying_type(ctx, type));
}

static bool same(TcContext *ctx, TcType *a, TcType *b) { return a == b || tc_type_same(ctx, a, b); }

static bool is_text(const Node *n) { return n->kind == NODE_CONTEXT && n->expr->kind == EXPR_STRING; }

/* Overload retries need the protocol from the same image as the operator. */
static uint32_t protocol_index(TcContext *ctx, const char *name) {
    return tc_image_typedef(ctx, sdk_find_nominal(tc_image(ctx), sv_from_cstr("Swift"), sv_from_cstr(name)));
}

static SdkDeclId literal_protocol(TcContext *ctx, const Node *n) {
    /* Named by the language: a literal of each kind has one. That of text of one scalar is the
     * least that a type can take; whether it takes this text is asked for later. */
    const char *name = is_text(n) ? "ExpressibleByUnicodeScalarLiteral"
                     : n->literal == TC_LIT_STRING ? "ExpressibleByStringLiteral"
                     : n->literal == TC_LIT_INT ? "ExpressibleByIntegerLiteral"
                     : n->literal == TC_LIT_NIL ? "ExpressibleByNilLiteral"
                     : n->literal == TC_LIT_FLOAT ? "ExpressibleByFloatLiteral" : "ExpressibleByBooleanLiteral";
    return sdk_find_nominal(tc_image(ctx), sv_from_cstr("Swift"), sv_from_cstr(name));
}

static TcType *literal_type(TcContext *ctx, const Node *n) {
    if (n->literal == TC_LIT_NIL) return NULL;
    if (n->literal == TC_LIT_STRING) return tc_mk_string(ctx);
    return n->literal == TC_LIT_INT ? tc_mk_int(ctx) : n->literal == TC_LIT_FLOAT ? tc_mk_double(ctx) : tc_mk_bool(ctx);
}

static bool is_float_pair(const TcType *a, const TcType *b) {
    return a->kind == TC_TY_PRIM && b->kind == TC_TY_PRIM &&
           ((a->as.prim == TC_PRIM_DOUBLE && b->as.prim == TC_PRIM_CGFLOAT) ||
            (a->as.prim == TC_PRIM_CGFLOAT && b->as.prim == TC_PRIM_DOUBLE));
}

/* A CGFloat becomes a Double rather than the other way round, and then as far out as possible. */
static Score float_conversion(const TcType *from, uint32_t depth) {
    return from->as.prim == TC_PRIM_CGFLOAT ? FLOAT_CONVERSION : FLOAT_CONVERSION * 10u * (depth + 1u);
}

static bool converts(TcContext *ctx, TcType *from, TcType *to, uint32_t depth, Score *score) {
    if (same(ctx, from, to)) return true;
    while (from->kind == TC_TY_OPTIONAL && to->kind == TC_TY_OPTIONAL) {
        from = plain(ctx, from->as.inner);
        to = plain(ctx, to->as.inner);
        if (same(ctx, from, to)) return true;
    }
    if (is_float_pair(from, to)) {
        *score += float_conversion(from, depth);
        return true;
    }
    if (to->kind == TC_TY_OPTIONAL && from->kind != TC_TY_OPTIONAL) {
        *score += OPTIONAL_WRAP;
        return converts(ctx, from, plain(ctx, to->as.inner), depth, score);
    }
    if (from->kind == TC_TY_PRIM && to->kind == TC_TY_PRIM) return false;
    if (tc_is_builtin_type(ctx, to, NULL)) return false;
    /* A concrete type cannot implicitly convert to an opaque generic parameter or protocol Self. */
    if ((to->kind == TC_TY_GEN_PARAM || tc_is_protocol_self(ctx, to)) &&
        !(from->kind == TC_TY_PRIM && from->as.prim == TC_PRIM_NEVER)) return false;
    uint32_t mark = tc_trail_mark(ctx);
    int32_t cost = 0;
    bool fits = tc_assignable(ctx, from, to, &cost);
    tc_trail_rollback(ctx, mark);
    if (fits) *score += CONVERSION;
    return fits;
}

/* `Any`, `any P` or `any P & Q`: a type that takes values of others as they are. */
static bool is_box(TcContext *ctx, const TcType *t) {
    if (t->kind == TC_TY_ANY) return true;
    return t->kind == TC_TY_NOMINAL && !t->opaque && !tc_is_protocol_self(ctx, t) && t->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[t->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL;
}

/* ---- Operands ---- */

/* Literals inside of the type become what they are without a context: [0.5] is a [Double]. */
static void default_inside(TcContext *ctx, TcType *t, unsigned depth) {
    t = tc_resolve(ctx, t);
    if (depth > 24u || t->closed) return;
    for (uint32_t i = 0; t->opaque && i < t->opaque->arg_count; ++i) default_inside(ctx, t->opaque->args[i], depth + 1u);
    switch (t->kind) {
        case TC_TY_VAR: {
            TcType *usual = tc_literal_default(ctx, t);
            if (usual == t) return;
            tc_trail_push(ctx, t->as.var.id);
            ctx->tvars[t->as.var.id].bound = usual;
            return;
        }
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            default_inside(ctx, t->as.inner, depth + 1u);
            return;
        case TC_TY_DICT:
            default_inside(ctx, t->as.dict.key, depth + 1u);
            default_inside(ctx, t->as.dict.val, depth + 1u);
            return;
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i) default_inside(ctx, t->as.tuple.elems[i].type, depth + 1u);
            return;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.type_arg_count; ++i) default_inside(ctx, t->as.nominal.type_args[i], depth + 1u);
            return;
        default: return;
    }
}

/* The type without the variables in it that are solved: a rollback would forget what they are. */
TcType *tc_image_written_out(TcContext *ctx, TcType *t) {
    TcSubst nothing = {0};
    tc_subst_add(&nothing, UINT32_MAX, t);
    return tc_subst(ctx, t, &nothing, 0);
}

static TcType *written_out(TcContext *ctx, TcType *t) {
    default_inside(ctx, t, 0);
    return tc_image_written_out(ctx, t);
}

static TcType *try_expr(TcContext *ctx, const AstExpr *e, TcType *want, bool *failed, bool *flexible, TcLitKind *literal,
                        TcType **held) {
    uint32_t mark = tc_trail_mark(ctx), dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    bool silent = ctx->silent, had = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    ctx->silent = true;
    ctx->spec_had_error = false;
    TcType *found = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_check_expr(ctx, e, want, false)));
    TcType *t = plain(ctx, tc_force_implicit(ctx, found));
    const bool implicit = found->kind == TC_TY_OPTIONAL && found->implicit_unwrap && !tc_type_has_variable(ctx, t, 0);
    if (held) *held = implicit ? written_out(ctx, t) : NULL;
    if (flexible) *flexible = tc_type_has_variable(ctx, t, 0);
    if (literal) *literal = t->kind == TC_TY_VAR ? ctx->tvars[t->as.var.id].lit_kind : TC_LIT_NONE;
    if (t->kind == TC_TY_VAR) t = tc_literal_default(ctx, t);
    if (t->kind != TC_TY_VAR) t = written_out(ctx, t);
    *failed = ctx->spec_had_error;
    if (held && *held) t = tc_mk_opt(ctx, *held);
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = had;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    return t;
}

/* `.member`, `.member(x)` and `.member.other`: not a case of Optional itself. */
static bool starts_with_shorthand(const AstExpr *e) {
    for (e = tc_unwrap_parens(e);; e = tc_unwrap_parens(e)) {
        if (e->kind == EXPR_MEMBER && e->as.member.base) e = e->as.member.base;
        else if (e->kind == EXPR_CALL && e->as.call.callee) e = e->as.call.callee;
        else break;
    }
    return e->kind == EXPR_IMPLICIT_MEMBER && !sv_eq_cstr(e->as.ident.name, "none") && !sv_eq_cstr(e->as.ident.name, "some");
}

/* A literal already has its requested collection type after checking. Keep
 * the cost of looking up an element's shorthand through an optional. */
static bool through_optional(TcContext *ctx, const AstExpr *expr, TcType *want) {
    if (want->kind == TC_TY_OPTIONAL) return starts_with_shorthand(expr);
    const AstExpr *e = tc_unwrap_parens(expr);
    if (e->kind == EXPR_ARRAY && (want->kind == TC_TY_ARRAY || want->kind == TC_TY_SET)) {
        TcType *element = plain(ctx, want->as.inner);
        for (uint32_t i = 0; i < e->as.array.elem_count; ++i)
            if (through_optional(ctx, e->as.array.elems[i], element)) return true;
    } else if (e->kind == EXPR_DICT && want->kind == TC_TY_DICT) {
        TcType *key = plain(ctx, want->as.dict.key), *value = plain(ctx, want->as.dict.val);
        for (uint32_t i = 0; i < e->as.dict.elem_count; ++i)
            if (through_optional(ctx, e->as.dict.elems[i].key, key) ||
                through_optional(ctx, e->as.dict.elems[i].value, value)) return true;
    }
    return false;
}

/* Whether the text or list that a name stands for can be of a type. */
static bool fits_by_name(TcContext *ctx, const Node *n, TcType *want, Score *score) {
    while (want->kind == TC_TY_OPTIONAL) want = plain(ctx, want->as.inner), *score += OPTIONAL_WRAP;
    if (same(ctx, n->type, want)) return true;
    if (is_box(ctx, want)) return converts(ctx, n->type, want, n->depth, score);
    *score += OTHER_LITERAL;
    const uint32_t mark = tc_trail_mark(ctx);
    const bool silent = ctx->silent;
    ctx->silent = true;
    const bool fits = tc_unify(ctx, tc_check_expr(ctx, n->expr, NULL, false), want, NULL);
    ctx->silent = silent;
    tc_trail_rollback(ctx, mark);
    return fits;
}

/* True when an implicit-member lookup returned unknown solely because unread imports kept the
 * lookup open, while the concrete target type itself declares no such static member. */
static bool is_missing_implicit_member(TcContext *ctx, const AstExpr *expr, TcType *want) {
    if (!ctx->opts.image || !tc_unread_import(ctx)) return false;
    const AstExpr *lead = tc_leading_implicit_member(expr);
    if (!lead) return false;
    StrView name = lead->as.ident.name;
    if (sv_eq_cstr(name, "init")) return false;
    TcType *search = plain(ctx, want);
    bool is_opt_case = sv_eq_cstr(name, "none") || sv_eq_cstr(name, "some");
    while (search->kind == TC_TY_OPTIONAL && !is_opt_case) search = plain(ctx, search->as.inner);
    if (search->exist || search->kind == TC_TY_VAR || search->kind == TC_TY_GEN_PARAM ||
        search->kind == TC_TY_ERROR || tc_type_has_unknown(ctx, search, 0)) return false;
    uint32_t tid = tc_get_type_def_for_type(ctx, search);
    if (tid == TC_NO_INDEX || tid >= ctx->typedef_count) return false;
    if (ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) return false;
    for (uint32_t cur = tid, steps = 0; cur < ctx->typedef_count && steps < ctx->typedef_count; ++steps) {
        if (ctx->typedefs[cur].kind != TC_NOM_CLASS || !ctx->typedefs[cur].ast_decl) break;
        if (tc_is_imported(ctx->typedefs[cur].file) && tc_unread_superclass(ctx, cur)) return false;
        TcType *super = tc_superclass(ctx, cur);
        cur = super ? tc_get_type_def_for_type(ctx, super) : TC_NO_INDEX;
    }
    uint32_t nm = 0;
    (void)tc_all_members(ctx, tid, name, true, false, &nm);
    TcNameRef nested;
    return nm == 0 && !tc_lookup_nested_type(ctx, tid, name, &nested);
}

/* An expression that depends on its context, as a value of this type. */
static bool fits_context(Solver *s, Node *n, TcType *want, Score *score) {
    TcContext *ctx = s->ctx;
    if (n->type && same(ctx, n->type, want)) return true;
    Tried *t = n->tried;
    while (t && !same(ctx, t->want, want)) t = t->next;
    if (!t) {
        t = TC_SCRATCH_N(ctx, Tried, 1);
        *t = (Tried){.want = want, .next = n->tried};
        n->tried = t;
        if (n->named) {
            t->fits = fits_by_name(ctx, n, want, &t->score);
            *score += t->score;
            return t->fits;
        }
        bool failed;
        TcType *found = try_expr(ctx, n->expr, want, &failed, NULL, NULL, NULL);
        t->unknown = !failed && tc_type_has_unknown(ctx, found, 0);
        t->member_unknown = t->unknown && is_missing_implicit_member(ctx, n->expr, want);
        t->fits = !failed && !t->unknown && converts(ctx, found, want, n->depth, &t->score);
        /* It has a type of its own and takes another one here. */
        if (t->fits && n->type && !converts(ctx, n->type, want, n->depth, &(Score){0})) t->score += OTHER_LITERAL;
        /* A collection literal can change both the element and the container.
         * The score stores literal costs in units of a scalar literal. */
        if (t->fits && (n->expr->kind == EXPR_ARRAY || n->expr->kind == EXPR_DICT) &&
            (found->kind == TC_TY_SET || found->kind == TC_TY_NOMINAL || found->kind == TC_TY_GEN_PARAM))
            t->score += OTHER_LITERAL * tc_literal_cost(ctx, true, 1) / tc_literal_cost(ctx, false, 1);
        if (t->fits && through_optional(ctx, n->expr, want)) t->score += THROUGH_OPTIONAL;
    }
    *score += t->score;
    if (t->unknown) {
        if (!t->member_unknown) s->member_unknown = false;
        else if (!s->unknown) s->member_unknown = true;
        s->unknown = true;
    }
    return t->fits;
}

/* In `same(kind, { $0 == $1 }, .one)` the type of $1 has a member `one`. */
static bool takes_awaited(TcContext *ctx, const Node *n, TcType *want) {
    const TcType *open = tc_resolve(ctx, n->type);
    const AstExpr *arg = open->kind == TC_TY_VAR ? ctx->tvars[open->as.var.id].awaited : NULL;
    if (!arg || tc_type_has_variable(ctx, want, 0)) return true;
    bool failed;
    (void)try_expr(ctx, arg, want, &failed, NULL, NULL, NULL);
    return !failed;
}

static bool is_nil_of_comparison(TcContext *ctx, const TcType *want);

static bool fits_open(TcContext *ctx, const Node *n, TcType *want) {
    if (is_nil_of_comparison(ctx, want)) return false;
    if (!takes_awaited(ctx, n, want)) return false;
    uint32_t mark = tc_trail_mark(ctx);
    int32_t cost = 0;
    bool fits = tc_unify(ctx, n->type, want, &cost);
    tc_trail_rollback(ctx, mark);
    return fits;
}

static bool fits_pointer(TcContext *ctx, const Node *n, TcType *want, Score *score) {
    uint32_t mark = tc_trail_mark(ctx);
    bool fits = tc_pointer_argument(ctx, n->type, want, true, false, false, NULL);
    tc_trail_rollback(ctx, mark);
    if (fits) *score += CONVERSION;
    return fits;
}

/* Measured: a nil that comes in through a name, as in `same(x, { $0 == $1 }, nil)`, is the type that the library has for a
 * comparison with nil before it is an Optional. Written beside the operator nobody sees its type. */
static bool is_nil_of_comparison(TcContext *ctx, const TcType *want) {
    return want->kind == TC_TY_NOMINAL && want->as.nominal.type_def_idx != TC_NO_INDEX &&
           ctx->typedefs[want->as.nominal.type_def_idx].image_id ==
               sdk_find_nominal(tc_image(ctx), sv_from_cstr("Swift"), sv_from_cstr("_OptionalNilComparisonType"));
}

static bool fits_nil(Solver *s, const Node *n, TcType *want, Score *score) {
    if (n->named && is_nil_of_comparison(s->ctx, want)) return true;
    if (n->named) *score += OTHER_LITERAL;
    if (want->kind == TC_TY_OPTIONAL) return true;
    *score += OTHER_LITERAL;
    TcImageAnswer yes = tc_image_conforms(s->ctx, want, literal_protocol(s->ctx, n));
    if (yes == TC_IMAGE_UNKNOWN) s->unknown = true, s->member_unknown = false;
    return yes == TC_IMAGE_YES;
}

static void ask_for(Solver *s, Node *n, TcType *want);
static bool takes_any_type(const Node *n);

/* A call or subscript may have picked the default overload without a context.
 * A force only unwraps the result, so the choice still belongs to the operator. */
static bool can_reselect(const Node *n) {
    if (n->target) return false;
    const AstExpr *e = n->expr;
    while (e && e->kind == EXPR_FORCE_UNWRAP) e = tc_unwrap_parens(e->as.unary.inner);
    return e && (e->kind == EXPR_CALL || e->kind == EXPR_SUBSCRIPT);
}

/* Whether an operand can have a type, what that takes, and which choice of it that is. */
static bool reaches(Solver *s, Node *n, TcType *want, Score *score, uint32_t *pick) {
    TcContext *ctx = s->ctx;
    *pick = NOWHERE;
    if (n->target && !n->named) return n->type && same(ctx, n->type, want);
    if (n->kind == NODE_VALUE) {
        Score whole = *score;
        if (!n->type) return false;
        if (converts(ctx, n->type, want, n->depth, &whole)) return *score = whole, true;
        *score += FORCED;
        if (n->held && converts(ctx, n->held, want, n->depth, score)) return true;
        if (can_reselect(n) && fits_context(s, n, want, score)) {
            n->kind = NODE_CONTEXT;
            return true;
        }
        return false;
    }
    if (n->kind == NODE_CONTEXT) return fits_context(s, n, want, score);
    if (n->kind == NODE_OPEN) return fits_open(ctx, n, want);
    if (n->kind == NODE_PLACE) return fits_pointer(ctx, n, want, score);
    if (n->kind == NODE_LITERAL && n->literal == TC_LIT_NIL) return fits_nil(s, n, want, score);
    if (n->kind == NODE_LITERAL) {
        TcType *inner = want;
        while (inner->kind == TC_TY_OPTIONAL) inner = plain(ctx, inner->as.inner), *score += OPTIONAL_WRAP;
        if (same(ctx, literal_type(ctx, n), inner)) return true;
        if (is_box(ctx, inner)) return converts(ctx, literal_type(ctx, n), inner, n->depth, score);
        *score += OTHER_LITERAL;
        TcImageAnswer yes = tc_image_conforms(ctx, inner, literal_protocol(ctx, n));
        if (yes == TC_IMAGE_UNKNOWN) s->unknown = true, s->member_unknown = false;
        return yes == TC_IMAGE_YES;
    }
    ask_for(s, n, want);
    Score best = 0;
    for (uint32_t i = 0; i < n->count; ++i) {
        Score sum = n->choices[i].score;
        if (!converts(ctx, n->choices[i].type, want, n->depth, &sum) || (*pick != NOWHERE && sum >= best)) continue;
        best = sum;
        *pick = i;
    }
    *score += best;
    return *pick != NOWHERE;
}

/* ---- Generic overloads ---- */

static bool own_parameter(const Op *op, uint32_t id) {
    for (uint32_t i = 0; i < op->cand.owner_gen_param_count; ++i)
        if (op->cand.owner_gen_params[i].id == id) return true;
    for (uint32_t i = 0; i < op->cand.gen_param_count; ++i)
        if (op->cand.gen_params[i].id == id) return true;
    return false;
}

static bool is_self(const Op *op, const TcType *t) {
    return op->protocol && t->kind == TC_TY_NOMINAL && sv_eq_cstr(t->as.nominal.name, "Self");
}

/* The next type that a class value has too: `any C & P` is a C, a protocol with `where Self: C` is a C,
 * and then come the superclasses. */
static TcType *wider_class(TcContext *ctx, TcType *type) {
    if (type->kind == TC_TY_OPTIONAL) {
        TcType *inner = wider_class(ctx, plain(ctx, type->as.inner));
        return inner ? plain(ctx, tc_mk_opt(ctx, inner)) : NULL;
    }
    uint32_t tid = type->kind == TC_TY_NOMINAL ? tc_get_type_def_for_type(ctx, type) : TC_NO_INDEX;
    if (tid == TC_NO_INDEX) return NULL;
    if (ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) {
        TcType *super = tc_image_class_bound(ctx, type);
        return super && super->kind != TC_TY_ERROR ? plain(ctx, super) : NULL;
    }
    if (ctx->typedefs[tid].kind != TC_NOM_CLASS) return NULL;
    if (type->exist) {
        TcType *bare = ARENA_ALLOC(&ctx->arena, TcType);
        *bare = *type;
        bare->exist = 0;
        return bare;
    }
    TcType *super = tc_image_superclass(ctx, type, tid);
    return super && super->kind != TC_TY_ERROR ? plain(ctx, super) : NULL;
}

/* A Box<T> takes no value of another struct, and a class only one of a class below it. */
static bool takes_no_other(const TcTypeDef *td) {
    return (td->ast_decl || td->is_from_rmod) &&
           (td->kind == TC_NOM_STRUCT || td->kind == TC_NOM_ENUM || td->kind == TC_NOM_CLASS || td->kind == TC_NOM_ACTOR);
}

/* The nearest class that both are or have above them. */
static TcType *common_class(TcContext *ctx, TcType *a, TcType *b) {
    for (; a; a = wider_class(ctx, a))
        for (TcType *t = b; t; t = wider_class(ctx, t))
            if (same(ctx, a, t)) return a;
    return NULL;
}

static TcType *common_type(TcContext *ctx, TcType *a, TcType *b);

/* Array elements promote across optionals: `[String?]` and `[String]` meet in `[String?]`. */
static TcType *common_array_elem(TcContext *ctx, TcType *a, TcType *b) {
    a = plain(ctx, a), b = plain(ctx, b);
    if (a->kind == TC_TY_OPTIONAL || b->kind == TC_TY_OPTIONAL) {
        TcType *inner = common_array_elem(ctx, a->kind == TC_TY_OPTIONAL ? a->as.inner : a,
                                               b->kind == TC_TY_OPTIONAL ? b->as.inner : b);
        return inner ? tc_mk_opt(ctx, inner) : NULL;
    }
    return common_type(ctx, a, b);
}

/* The type that values of both can have: objects meet in a class above both. A value beside an optional
 * is one more overload to compare, see try_op, and is not decided here. */
static TcType *common_type(TcContext *ctx, TcType *a, TcType *b) {
    a = plain(ctx, a), b = plain(ctx, b);
    if (same(ctx, a, b)) return a;
    if (a->kind == TC_TY_OPTIONAL && b->kind == TC_TY_OPTIONAL) {
        TcType *inner = common_type(ctx, a->as.inner, b->as.inner);
        return inner ? tc_mk_opt(ctx, inner) : NULL;
    }
    if (a->kind == TC_TY_ARRAY && b->kind == TC_TY_ARRAY) {
        TcType *inner = common_array_elem(ctx, a->as.inner, b->as.inner);
        return inner ? tc_mk_array(ctx, inner) : NULL;
    }
    return common_class(ctx, a, b);
}

/* A second value for a parameter that has a type. */
static bool meet(TcContext *ctx, TcType **had, TcType *t, bool whole) {
    if (same(ctx, *had, t)) {
        if (whole) *had = tc_join_marks(ctx, *had, *had, t);
        return true;
    }
    TcType *both = whole ? common_type(ctx, *had, t) : NULL;
    if (both) *had = both;
    return both != NULL;
}

/* Finds the parameters of an overload in the type of an operand. `whole`: not between < and >,
 * where a type has to be the same. */
static bool bind_part(TcContext *ctx, const Op *op, TcSubst *sub, TcType *p, TcType *t, bool whole) {
    p = tc_unwrap_alias(ctx, tc_resolve(ctx, p));
    t = plain(ctx, t);
    if (is_self(op, p)) {
        if (sub->self_type) return meet(ctx, &sub->self_type, t, whole);
        sub->self_type = t;
        return true;
    }
    if (p->kind == TC_TY_GEN_PARAM) {
        if (!own_parameter(op, p->as.gen_param.id)) return true; /* a member of one: compared after */
        for (uint32_t i = 0; i < sub->count; ++i)
            if (sub->pairs[i].gen_id == p->as.gen_param.id) return meet(ctx, &sub->pairs[i].replacement, t, whole);
        tc_subst_add(sub, p->as.gen_param.id, t);
        return true;
    }
    if (p->kind != t->kind) return p->kind == TC_TY_OPTIONAL && bind_part(ctx, op, sub, p->as.inner, t, whole);
    switch (p->kind) {
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return bind_part(ctx, op, sub, p->as.inner, t->as.inner, whole);
        case TC_TY_DICT:
            return bind_part(ctx, op, sub, p->as.dict.key, t->as.dict.key, whole) &&
                   bind_part(ctx, op, sub, p->as.dict.val, t->as.dict.val, whole);
        case TC_TY_FUNC:
            if (p->as.func.param_count != t->as.func.param_count) return false;
            for (uint32_t i = 0; i < p->as.func.param_count; ++i)
                if (!bind_part(ctx, op, sub, p->as.func.params[i].type, t->as.func.params[i].type, false)) return false;
            return bind_part(ctx, op, sub, p->as.func.ret, t->as.func.ret, whole);
        case TC_TY_TUPLE:
            if (p->as.tuple.count != t->as.tuple.count) return false;
            for (uint32_t i = 0; i < p->as.tuple.count; ++i)
                if (!bind_part(ctx, op, sub, p->as.tuple.elems[i].type, t->as.tuple.elems[i].type, whole)) return false;
            return true;
        case TC_TY_NOMINAL:
            if (p->as.nominal.type_def_idx < ctx->typedef_count && takes_no_other(&ctx->typedefs[p->as.nominal.type_def_idx]))
                while (p->as.nominal.type_def_idx != t->as.nominal.type_def_idx) {
                    t = wider_class(ctx, t);
                    if (!t || t->kind != TC_TY_NOMINAL) return false;
                }
            if (p->as.nominal.type_def_idx != t->as.nominal.type_def_idx ||
                p->as.nominal.type_arg_count != t->as.nominal.type_arg_count) return true; /* may convert */
            for (uint32_t i = 0; i < p->as.nominal.type_arg_count; ++i)
                if (!bind_part(ctx, op, sub, p->as.nominal.type_args[i], t->as.nominal.type_args[i], false)) return false;
            return true;
        default: return true;
    }
}

static bool bind(TcContext *ctx, const Op *op, TcSubst *sub, TcType *p, TcType *t) {
    return bind_part(ctx, op, sub, p, t, true);
}

static TcImageAnswer protocol_refines(TcContext *ctx, uint32_t proto, uint32_t other);

/* Whether a parameter of the overload, or a member type of one, is still to be found. What it is
 * bound to can have the same name: inside of a protocol, Self is bound to the Self of the body. */
static bool open_parameter(TcContext *ctx, const Op *op, const TcSubst *sub, const TcType *t) {
    bool member = false;
    for (;;) {
        uint32_t id = t->as.gen_param.id;
        const TcGenSlot *slot = id < ctx->gen_slot_cap ? &ctx->gen_slots[id] : NULL;
        TcType *bound = NULL;
        if (slot && slot->projection) {
            t = slot->projection->base;
            member = true;
            if (t->kind == TC_TY_GEN_PARAM) continue;
            if (!is_self(op, t) || t->as.nominal.type_def_idx >= ctx->typedef_count ||
                protocol_refines(ctx, op->protocol - 1u, t->as.nominal.type_def_idx) != TC_IMAGE_YES) return false;
        } else if (!(slot && slot->associated && op->protocol && slot->associated->owner < ctx->typedef_count &&
                     protocol_refines(ctx, op->protocol - 1u, slot->associated->owner) == TC_IMAGE_YES)) {
            if (!own_parameter(op, id)) return false;
            bound = sub ? tc_subst_lookup(sub, id) : NULL;
            return !bound || (member && bound->kind != TC_TY_GEN_PARAM);
        }
        bound = sub ? sub->self_type : NULL;
        return !bound || (bound->kind != TC_TY_GEN_PARAM && !is_self(op, bound));
    }
}

static bool is_open(TcContext *ctx, const Op *op, const TcSubst *sub, TcType *t, unsigned depth) {
    t = tc_resolve(ctx, t);
    if (depth > 24u) return true;
    if (is_self(op, t)) return !sub || !sub->self_type;
    switch (t->kind) {
        case TC_TY_GEN_PARAM: return open_parameter(ctx, op, sub, t);
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return is_open(ctx, op, sub, t->as.inner, depth + 1u);
        case TC_TY_DICT:
            return is_open(ctx, op, sub, t->as.dict.key, depth + 1u) || is_open(ctx, op, sub, t->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                if (is_open(ctx, op, sub, t->as.tuple.elems[i].type, depth + 1u)) return true;
            return false;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (is_open(ctx, op, sub, t->as.func.params[i].type, depth + 1u)) return true;
            return is_open(ctx, op, sub, t->as.func.ret, depth + 1u);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.type_arg_count; ++i)
                if (is_open(ctx, op, sub, t->as.nominal.type_args[i], depth + 1u)) return true;
            return false;
        default: return false;
    }
}

/* The type that an operand is checked with: of `@autoclosure () -> T` that is T. */
static TcType *parameter(TcContext *ctx, const Op *op, uint32_t i) {
    TcType *t = tc_unwrap_alias(ctx, tc_resolve(ctx, op->cand.params[i].type));
    return op->cand.params[i].facts.autoclosure && t->kind == TC_TY_FUNC ? tc_resolve(ctx, t->as.func.ret) : t;
}

static TcType *result_type(TcContext *ctx, const Op *op) {
    return op->cand.ret_type ? op->cand.ret_type : tc_mk_void(ctx);
}

/* ---- Choosing ---- */

static TcImageAnswer protocol_refines(TcContext *ctx, uint32_t proto, uint32_t other) {
    if (proto == TC_NO_INDEX || other == TC_NO_INDEX) return TC_IMAGE_UNKNOWN;
    if (proto == other) return TC_IMAGE_YES;
    const uint32_t *all = NULL;
    bool unknown = false;
    uint32_t count = tc_image_protocols(ctx, proto, &all, &unknown);
    for (uint32_t i = 0; i < count; ++i)
        if (all[i] == other) return TC_IMAGE_YES;
    return unknown ? TC_IMAGE_UNKNOWN : TC_IMAGE_NO;
}

static TcImageAnswer type_conforms_def(TcContext *ctx, TcType *t, uint32_t def) {
    SdkDeclId id = tc_image_id(ctx, def);
    if (id != SDK_NONE) return tc_image_conforms(ctx, t, id);
    TcImageRule rule = {.kind = SDK_REQ_CONFORMS, .subject = t, .def = def};
    TcImageRules one = {.items = &rule, .count = 1};
    TcSubst empty = {0};
    return tc_image_requirements(ctx, &one, &empty, true);
}

static const TcImageRules *op_rules(TcContext *ctx, const Op *op) {
    return op->cand.rules ? op->cand.rules : tc_candidate_rules(ctx, &op->cand);
}

static bool same_subject(TcContext *ctx, const Op *a, TcType *subject, TcType *type) {
    if (same(ctx, subject, type)) return true;
    return a->protocol && is_self(a, subject) && (is_self(a, type) || same(ctx, type, a->cand.self_type));
}

/* Whether what `a` asks of `type`, one of its parameters, includes the protocol. */
static TcImageAnswer asks_for(TcContext *ctx, const Op *a, TcType *type, uint32_t def) {
    bool unknown = false;
    if (a->protocol && (is_self(a, type) || same(ctx, type, a->cand.self_type))) {
        TcImageAnswer own = protocol_refines(ctx, a->protocol - 1u, def);
        if (own == TC_IMAGE_YES) return TC_IMAGE_YES;
        if (own == TC_IMAGE_UNKNOWN) unknown = true;
    }
    const TcImageRules *rules = op_rules(ctx, a);
    for (uint32_t i = 0; rules && i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        if (r->kind != SDK_REQ_CONFORMS || !r->subject || !same_subject(ctx, a, r->subject, type)) continue;
        if (r->def == TC_NO_INDEX) { unknown = true; continue; }
        TcImageAnswer one = protocol_refines(ctx, r->def, def);
        if (one == TC_IMAGE_YES) return TC_IMAGE_YES;
        if (one == TC_IMAGE_UNKNOWN) unknown = true;
    }
    return unknown || (rules && rules->unknown) ? TC_IMAGE_UNKNOWN : TC_IMAGE_NO;
}

/* Whether two types are the same for every use of `a`. */
static TcImageAnswer states_equal(TcContext *ctx, const Op *a, TcType *x, TcType *y) {
    if (same(ctx, x, y)) return TC_IMAGE_YES;
    const TcImageRules *rules = op_rules(ctx, a);
    for (uint32_t i = 0; rules && i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        if (r->kind == SDK_REQ_SAME_TYPE && ((same_subject(ctx, a, r->subject, x) && same_subject(ctx, a, r->other, y)) ||
                                             (same_subject(ctx, a, r->subject, y) && same_subject(ctx, a, r->other, x))))
            return TC_IMAGE_YES;
    }
    return rules && rules->unknown ? TC_IMAGE_UNKNOWN : TC_IMAGE_NO;
}

/* Whether the parameters of `a` satisfy the rules of `b`. */
static TcImageAnswer keeps_rules(TcContext *ctx, const Op *a, const Op *b, const TcSubst *sub) {
    const TcImageRules *rules = op_rules(ctx, b);
    if (!rules && b->cand.ref.origin != TC_ORIGIN_IMAGE) {
        if (b->cand.gen_param_count) {
            const AstDecl *bd = b->cand.declaration;
            bool constrained = !bd || bd->kind != DECL_FUNC || bd->as.func_decl.where_clause.req_count > 0;
            for (uint32_t i = 0; !constrained && i < bd->as.func_decl.generics.param_count; ++i)
                constrained = bd->as.func_decl.generics.params[i].constraint != NULL;
            if (!constrained && !b->protocol) return TC_IMAGE_YES;
            return TC_IMAGE_UNKNOWN;
        }
        if (!b->protocol) return TC_IMAGE_YES;
        TcType *self = sub->self_type ? tc_resolve(ctx, sub->self_type) : NULL;
        if (!self) return TC_IMAGE_UNKNOWN;
        return is_open(ctx, a, NULL, self, 0) ? asks_for(ctx, a, self, b->protocol - 1u)
                                              : type_conforms_def(ctx, self, b->protocol - 1u);
    }
    TcImageAnswer all = rules && rules->unknown ? TC_IMAGE_UNKNOWN : TC_IMAGE_YES;
    for (uint32_t i = 0; rules && i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        /* `T: ~Copyable` allows more types and asks for nothing. */
        if (r->kind == SDK_REQ_NOT_COPYABLE || r->kind == SDK_REQ_NOT_ESCAPABLE) continue;
        TcType *t = tc_resolve(ctx, tc_subst(ctx, r->subject, sub, 0));
        TcImageAnswer one = TC_IMAGE_UNKNOWN;
        if (r->kind == SDK_REQ_CONFORMS)
            one = is_open(ctx, a, NULL, t, 0) ? asks_for(ctx, a, t, r->def) : type_conforms_def(ctx, t, r->def);
        else if (r->kind == SDK_REQ_SAME_TYPE) one = states_equal(ctx, a, t, tc_resolve(ctx, tc_subst(ctx, r->other, sub, 0)));
        if (one == TC_IMAGE_NO) return one;
        if (one == TC_IMAGE_UNKNOWN) all = one;
    }
    return all;
}

/* Both operands have one type, as in `==` of a protocol but not in the one for two widths. */
static bool is_uniform(TcContext *ctx, const Op *op) {
    return op->cand.param_count == 2 && same(ctx, parameter(ctx, op, 0), parameter(ctx, op, 1));
}

/* The parameters that the declaration equates with a type, such as Storage == SIMD2<Int8>. */
static void own_equalities(TcContext *ctx, const Op *op, TcSubst *out) {
    const TcImageRules *rules = op_rules(ctx, op);
    for (uint32_t i = 0; rules && i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        if (r->kind == SDK_REQ_SAME_TYPE && r->subject->kind == TC_TY_GEN_PARAM &&
            own_parameter(op, r->subject->as.gen_param.id) && !is_open(ctx, op, NULL, r->other, 0))
            tc_subst_add(out, r->subject->as.gen_param.id, r->other);
    }
}

/* Whether `a`, with its own parameters fixed, is accepted wherever `b` is asked for. */
static TcImageAnswer covers(TcContext *ctx, const Op *a, const Op *b, Score *wrap_out) {
    if (a->protocol && !b->protocol && b->cand.is_member) return TC_IMAGE_NO;
    TcSubst sub = {0}, fixed = {0};
    own_equalities(ctx, a, &fixed);
    for (uint32_t i = 0; i < a->cand.param_count; ++i) {
        TcType *p = parameter(ctx, b, i), *t = tc_subst(ctx, parameter(ctx, a, i), &fixed, 0);
        if (!bind(ctx, b, &sub, p, t)) return TC_IMAGE_NO;
    }
    for (uint32_t i = 0; i < a->cand.param_count; ++i) {
        TcType *p = parameter(ctx, b, i), *t = tc_subst(ctx, parameter(ctx, a, i), &fixed, 0);
        TcType *want = tc_subst(ctx, p, &sub, 0);
        Score score = 0;
        /* `want` is in `a`'s namespace, so `a.Self` can look like `b.Self` when both belong to protocols. */
        if (!same(ctx, t, want) && is_open(ctx, b, &sub, want, 0) && is_open(ctx, b, &sub, p, 0)) return TC_IMAGE_UNKNOWN;
        if (!converts(ctx, t, want, 0, &score)) return TC_IMAGE_NO;
        if (wrap_out) *wrap_out += (score / OPTIONAL_WRAP) % 256;
    }
    return b->generic ? keeps_rules(ctx, a, b, &sub) : TC_IMAGE_YES;
}

/* Whether every type that has the operator `a` of a protocol has `b` of another one too. */
static TcImageAnswer refines(TcContext *ctx, const Op *a, const Op *b) {
    TcType *self = tc_image_self(ctx, a->protocol - 1u);
    TcSubst sub = {.self_type = self};
    TcImageAnswer known = asks_for(ctx, a, self, b->protocol - 1u);
    return known == TC_IMAGE_YES ? keeps_rules(ctx, a, b, &sub) : known;
}

/* Negative when `a` is the better overload by where it is declared. */
static int compare_places(TcContext *ctx, const Op *a, const Op *b, bool *unknown) {
    bool x = a->cand.gen_param_count != 0, y = b->cand.gen_param_count != 0;
    if (x != y) return x ? 1 : -1;
    if (a->in_extension != b->in_extension) return a->in_extension ? 1 : -1;
    if (!a->protocol != !b->protocol && a->cand.is_member && b->cand.is_member) return a->protocol ? 1 : -1;
    if (!a->protocol || !b->protocol || (a->protocol == b->protocol && !a->in_extension)) return 0;
    TcImageAnswer up = refines(ctx, a, b), down = refines(ctx, b, a);
    if (up == TC_IMAGE_UNKNOWN || down == TC_IMAGE_UNKNOWN) *unknown = true;
    return up == down ? 0 : up == TC_IMAGE_YES ? -1 : down == TC_IMAGE_YES ? 1 : 0;
}

static int compare_declarations(TcContext *ctx, const Op *a, const Op *b, bool *unknown) {
    bool open = false;
    int place = compare_places(ctx, a, b, &open);
    if (place) return place;
    Score wx = 0, wy = 0;
    TcImageAnswer x = covers(ctx, a, b, &wx), y = covers(ctx, b, a, &wy);
    if (x == TC_IMAGE_YES && y == TC_IMAGE_YES && wx != wy) return wx < wy ? -1 : 1;
    if (x == TC_IMAGE_NO && y == TC_IMAGE_NO && a->protocol && b->protocol && is_uniform(ctx, a) != is_uniform(ctx, b))
        return is_uniform(ctx, a) ? -1 : 1;
    if (open || x == TC_IMAGE_UNKNOWN || y == TC_IMAGE_UNKNOWN) *unknown = true;
    return x == y ? 0 : x == TC_IMAGE_YES ? -1 : y == TC_IMAGE_YES ? 1 : 0;
}

/* Negative when a is the better overload, zero when neither is. What the code around the use
 * knows about its own parameters says nothing about the two declarations. */
static int compare_ops(TcContext *ctx, const Op *a, const Op *b, bool *unknown) {
    if (a == b) return 0;
    uint32_t equal = ctx->body_eq_count;
    const TcImageRules *rules = ctx->body_rules;
    ctx->body_eq_count = 0;
    ctx->body_rules = NULL;
    int result = compare_declarations(ctx, a, b, unknown);
    ctx->body_eq_count = equal;
    ctx->body_rules = rules;
    return result;
}

/* `twice`: the outermost operators that differ do the same, one on Double and one on CGFloat. Negative when that of the
 * first solution is the one on Double. */
typedef struct Verdict { bool better, worse, unknown, tied; int twice; } Verdict;

/* Two overloads that say the same of Double and of CGFloat: neither is more special, and stock never calls it ambiguous.
 * Measured: `func f(_ x: CGFloat) -> Double { x * 2 }` converts x, not the product. Negative when `a` is that of Double. */
static int compare_floats(TcContext *ctx, const Op *a, const Op *b) {
    if (a->generic || b->generic || a->cand.param_count != b->cand.param_count) return 0;
    int found = 0;
    for (uint32_t i = 0; i < a->cand.param_count; ++i) {
        const TcType *x = plain(ctx, parameter(ctx, a, i)), *y = plain(ctx, parameter(ctx, b, i));
        if (!is_float_pair(x, y)) return 0;
        const int now = x->as.prim == TC_PRIM_DOUBLE ? -1 : 1;
        if (found && found != now) return 0;
        found = now;
    }
    return found;
}

static uint32_t op_distance(const Op *op) {
    return op->cand.ref.origin == TC_ORIGIN_IMAGE ? 2u : op->cand.ref.origin == TC_ORIGIN_MODULE ? 1u : 0u;
}

/* Two requirements of different protocols are identical when neither refines the other (as in CSRanking.cpp). */
static bool same_protocol_requirements(const Op *a, const Op *b) {
    return a->protocol && b->protocol && !a->in_extension && !b->in_extension &&
           a->protocol != b->protocol && !a->cand.gen_param_count && !b->cand.gen_param_count;
}

/* Every operator of the tree where the two solutions differ has a say. */
static void compare_choices(TcContext *ctx, const Node *n, const Choice *a, const Choice *b, Verdict *v) {
    if (a == b) return;
    int c = compare_ops(ctx, a->op, b->op, &v->unknown);
    v->better |= c < 0;
    v->worse |= c > 0;
    const int floats = !c && a->op != b->op ? compare_floats(ctx, a->op, b->op) : 0;
    if (!v->twice) v->twice = floats;
    if (!c && a->op != b->op && !floats) {
        if (!v->unknown && same_protocol_requirements(a->op, b->op)) {
            const uint32_t da = op_distance(a->op), db = op_distance(b->op);
            v->better |= da < db;
            v->worse |= da > db;
        } else {
            v->tied = true;
        }
    }
    for (uint32_t i = 0; i < n->arity; ++i)
        if (a->pick[i] == NOWHERE || b->pick[i] == NOWHERE) v->unknown |= a->pick[i] != b->pick[i];
        else if (n->side[i]->kind == NODE_OPERATOR && a->pick[i] != b->pick[i])
            compare_choices(ctx, n->side[i], &n->side[i]->choices[a->pick[i]], &n->side[i]->choices[b->pick[i]], v);
}

/* As compare_choices, where nothing but Double or CGFloat tells the two apart that is settled too. */
static Verdict judge_choices(TcContext *ctx, const Node *n, const Choice *a, const Choice *b) {
    Verdict v = {0};
    compare_choices(ctx, n, a, b, &v);
    if (v.tied && (v.unknown || (!v.better && !v.worse))) {
        v.better = v.worse = true;
    } else if (!v.better && !v.worse) {
        v.better = v.twice < 0;
        v.worse = v.twice > 0;
    }
    return v;
}

static bool only_literals(const Node *n) {
    if (n->kind == NODE_LITERAL) return n->literal != TC_LIT_NONE && !n->named;
    if (n->kind == NODE_CONTEXT) return n->expr->kind == EXPR_STRING;
    if (n->kind != NODE_OPERATOR) return false;
    for (uint32_t i = 0; i < n->arity; ++i) if (!only_literals(n->side[i])) return false;
    return true;
}

/* In `0.1 + 0.2 == 0.3` the sum is a Double before `==` is looked at, whose generic overload then costs
 * less than one for another type that takes such literals. Without the sum both are ambiguous. */
static bool starts_with_usual_types(const Node *n) {
    bool inner = false;
    for (uint32_t i = 0; i < n->arity; ++i) inner |= n->side[i]->kind == NODE_OPERATOR;
    return inner && only_literals(n);
}

static void add_choice(Solver *s, Node *n, const Choice *c) {
    for (uint32_t i = 0; i < n->count; ++i) {
        Choice *old = &n->choices[i];
        if (!same(s->ctx, old->type, c->type)) continue;
        /* Both operands can lead to it. */
        if (c->op->cand.declaration && c->op->cand.declaration == old->op->cand.declaration && c->score == old->score) return;
        /* A candidate that only survived because an implicit member was absent under unread imports
         * must not displace or poison a candidate whose operands and constraints actually matched. */
        if (old->member_unknown && !c->unknown && !c->held_back) { *old = *c; return; }
        if (c->member_unknown && !old->unknown && !old->held_back) return;
        if (c->op->generic != old->op->generic && !(c->op->generic ? old : c)->held_back && !c->unknown && !old->unknown && !starts_with_usual_types(n) &&
            unwraps(c->score) == unwraps(old->score)) {
            if (old->op->generic) *old = *c;
            return;
        }
        if (c->score != old->score) {
            if (c->score < old->score) *old = *c;
            return;
        }
        const Verdict v = judge_choices(s->ctx, n, c, old);
        if (v.unknown) old->unknown = true, old->member_unknown = false;
        else if (v.better && !v.worse) *old = *c;
        else if (v.better && v.worse) old->ambiguous = true;
        return;
    }
    if (n->count == n->cap) {
        Choice *more = TC_SCRATCH_N(s->ctx, Choice, n->cap ? n->cap * 2u : 4u);
        if (n->count) memcpy(more, n->choices, sizeof(*more) * n->count);
        n->choices = more;
        n->cap = n->cap ? n->cap * 2u : 4u;
    }
    n->choices[n->count++] = *c;
}

static void score_operator(Solver *s, const Node *n, Choice *c) {
    const bool missing = tc_is_missing(s->ctx, c->op->system, n->expr->loc);
    if (missing) c->score += MISSING;
    if (c->op->cand.is_disfavored) c->score += DISFAVORED;
    c->held_back = missing || c->op->cand.is_disfavored;
}

static bool operands_reach(Solver *s, Node *n, Choice *c) {
    bool outer = s->unknown, outer_mem = s->member_unknown;
    s->unknown = false;
    s->member_unknown = false;
    bool fits = true;
    /* What a value is says more than what an expression could be, and costs less to find out. */
    bool turned = n->arity == 2 && n->side[0]->kind == NODE_CONTEXT && n->side[1]->kind != NODE_CONTEXT;
    for (uint32_t k = 0; k < n->arity && fits; ++k) {
        uint32_t i = turned ? 1u - k : k;
        fits = reaches(s, n->side[i], c->want[i], &c->score, &c->pick[i]);
    }
    /* An operand that is not known only matters when the rest fits. */
    if (s->unknown) {
        c->unknown = fits = true;
        c->member_unknown = s->member_unknown && !c->op->cand.not_known;
    }
    s->unknown = outer;
    s->member_unknown = outer_mem;
    for (uint32_t i = 0; i < n->arity && fits; ++i) {
        if (n->side[i]->kind != NODE_OPERATOR || c->pick[i] == NOWHERE) continue;
        const Choice *sub = &n->side[i]->choices[c->pick[i]];
        if (sub->unknown) {
            if (!c->unknown) c->member_unknown = sub->member_unknown;
            else c->member_unknown &= sub->member_unknown;
            c->unknown = true;
        }
        c->ambiguous |= sub->ambiguous;
    }
    return fits;
}

static void try_plain(Solver *s, Node *n, const Op *op) {
    TcContext *ctx = s->ctx;
    Choice c = {.op = op, .type = plain(ctx, result_type(ctx, op)),
                .unknown = op->cand.not_known, .pick = {NOWHERE, NOWHERE}};
    score_operator(s, n, &c);
    for (uint32_t i = 0; i < n->arity; ++i) c.want[i] = plain(ctx, parameter(ctx, op, i));
    if (operands_reach(s, n, &c)) add_choice(s, n, &c);
}

/* See leaves_out_generic. One that has to unwrap more than a generic one does not stand for it. */
static bool has_plain(TcContext *ctx, const Node *n, TcType *type, Score score) {
    for (uint32_t i = 0; i < n->count; ++i) {
        const Choice *c = &n->choices[i];
        if (!c->op->generic && !c->unknown && unwraps(c->score) <= unwraps(score) && same(ctx, c->type, type)) return true;
    }
    return false;
}

static TcImageAnswer requirements_hold(TcContext *ctx, const Node *n, const Op *op, TcSubst *sub, const Choice *c) {
    if (op->cand.ref.origin == TC_ORIGIN_IMAGE) return tc_image_requirements(ctx, op->cand.rules, sub, true);
    /* That of a protocol is found by its name alone, so the type need not conform. */
    if (op->protocol && tc_image_requirements(ctx, tc_extension_rules(ctx, &op->cand), sub, true) == TC_IMAGE_NO) return TC_IMAGE_NO;
    /* An operator of the program: its bounds are checked as for any call. */
    AstCallArg args[2] = {{0}, {0}};
    TcSettled settled = {{NULL, NULL}, {NULL, NULL}};
    const TcSettled *outer = ctx->settled;
    ctx->settled = &settled;
    TcSpecCand probe = op->cand;
    if (sub->self_type) probe.self_type = sub->self_type;
    else if (probe.self_type) probe.self_type = tc_subst(ctx, probe.self_type, sub, 0);
    TcType *owner[sizeof(sub->pairs) / sizeof(sub->pairs[0])];
    uint32_t outer_count = probe.owner_type_arg_count || probe.owner_gen_param_count > sizeof(owner) / sizeof(owner[0]) ? 0 : probe.owner_gen_param_count;
    for (uint32_t i = 0; i < outer_count; ++i) {
        owner[i] = tc_subst_lookup(sub, probe.owner_gen_params[i].id);
        if (!owner[i]) outer_count = 0;
    }
    if (outer_count) {
        probe.owner_type_args = owner;
        probe.owner_type_arg_count = outer_count;
    }
    for (uint32_t i = 0; i < probe.param_count; ++i) {
        const AstExpr *arg = n->side[i]->written;
        args[i] = (AstCallArg){.value = (AstExpr *)(uintptr_t)arg, .loc = arg->loc};
        settled.expr[i] = arg;
        settled.type[i] = c->want[i];
    }
    bool fits = tc_match_and_check_candidate(ctx, &probe, args, probe.param_count, NULL, 0, NULL);
    ctx->settled = outer;
    return fits ? TC_IMAGE_YES : TC_IMAGE_NO;
}

static void keep_bindings(TcContext *ctx, const Op *op, const TcSubst *sub, Choice *c) {
    uint32_t outer = op->cand.owner_gen_param_count, own = op->cand.gen_param_count;
    c->self = sub->self_type;
    if (outer + own) c->bound = TC_SCRATCH_N(ctx, TcType *, outer + own);
    for (uint32_t i = 0; i < outer; ++i) c->bound[i] = tc_subst_lookup(sub, op->cand.owner_gen_params[i].id);
    for (uint32_t i = 0; i < own; ++i) c->bound[outer + i] = tc_subst_lookup(sub, op->cand.gen_params[i].id);
}

/* The same chain with `!` for each `?`: its type is that of the last part, before the Optional of the chain. */
static AstExpr *forced(TcContext *ctx, const AstExpr *e, bool *chain) {
    if (e->kind != EXPR_MEMBER && e->kind != EXPR_CALL && e->kind != EXPR_SUBSCRIPT && e->kind != EXPR_FORCE_UNWRAP &&
        e->kind != EXPR_OPTIONAL_CHAIN) return (AstExpr *)(uintptr_t)e;
    AstExpr *copy = ARENA_ALLOC(&ctx->arena, AstExpr);
    *copy = *e;
    if (e->kind == EXPR_MEMBER) {
        if (!e->as.member.base) return copy;
        copy->as.member.base = forced(ctx, e->as.member.base, chain);
    } else if (e->kind == EXPR_CALL || e->kind == EXPR_SUBSCRIPT) {
        copy->as.call.callee = forced(ctx, e->as.call.callee, chain);
    } else {
        *chain |= e->kind == EXPR_OPTIONAL_CHAIN;
        copy->kind = EXPR_FORCE_UNWRAP;
        copy->as.unary.inner = forced(ctx, e->as.unary.inner, chain);
    }
    return copy;
}

/* `a?.b` with a `b` that is an Optional itself has that type before the operator is looked at, like any other value. The
 * Optional of another `b` is put around it by the chain. */
static bool is_open_chain(TcContext *ctx, const Node *n) {
    bool chain = false, failed;
    const AstExpr *open = forced(ctx, n->expr, &chain);
    if (!chain) return false;
    const TcType *t = try_expr(ctx, open, NULL, &failed, NULL, NULL, NULL);
    return failed || t->kind != TC_TY_OPTIONAL;
}

/* `.low` for the Self of a protocol, which nothing else says: only a static member of the protocol can be meant,
 * as in `extension P where Self == S { static var low: S }`. */
static bool lacks_shorthand(TcContext *ctx, const Op *op, const TcSubst *sub, const Node *side, uint32_t i) {
    const AstExpr *member = tc_leading_implicit_member(side->expr);
    if (!member || sub->self_type || !is_self(op, parameter(ctx, op, i))) return false;
    uint32_t count = 0;
    (void)tc_all_members(ctx, op->protocol - 1u, member->as.ident.name, true, false, &count);
    return !count;
}

static void try_bound(Solver *s, Node *n, const Op *op, TcSubst *sub) {
    TcContext *ctx = s->ctx;
    Choice c = {.op = op, .unknown = op->cand.not_known, .pick = {NOWHERE, NOWHERE}};
    score_operator(s, n, &c);
    bool open = false;
    /* The value of `a?.b` becomes what is wanted inside of the chain: in `a?.b ?? 1` for an Any the
     * literal stays an Int then. Any other value keeps its type if that leads to a solution. */
    if (s->boxing && !is_open_chain(ctx, n->side[0])) c.score += BOXED_BY_CONTEXT;
    for (uint32_t i = 0; i < n->arity; ++i) {
        c.want[i] = plain(ctx, tc_subst(ctx, parameter(ctx, op, i), sub, 0));
        open |= is_open(ctx, op, sub, c.want[i], 0) || tc_type_has_unknown(ctx, c.want[i], 0);
    }
    for (uint32_t i = 0; open && i < n->arity; ++i)
        if (lacks_shorthand(ctx, op, sub, n->side[i], i)) return;
    if (!open && !operands_reach(s, n, &c)) return;
    c.type = plain(ctx, tc_subst(ctx, result_type(ctx, op), sub, 0));
    open |= is_open(ctx, op, sub, c.type, 0) || tc_type_has_unknown(ctx, c.type, 0);
    if (!open && has_plain(ctx, n, c.type, c.score) && !starts_with_usual_types(n)) return;
    TcImageAnswer holds = requirements_hold(ctx, n, op, sub, &c);
    if (holds == TC_IMAGE_NO) return;
    if (holds == TC_IMAGE_UNKNOWN || open) {
        /* Neither nil nor a shorthand member supplies a concrete type. An
         * overload still waiting for one cannot outrank a complete match. */
        bool unresolved = false;
        for (uint32_t i = 0; open && i < n->arity; ++i) {
            if (!is_open(ctx, op, sub, c.want[i], 0)) continue;
            unresolved |= n->side[i]->literal == TC_LIT_NIL ||
                          (holds == TC_IMAGE_YES && tc_leading_implicit_member(n->side[i]->expr));
        }
        c.unknown = true;
        c.member_unknown = unresolved;
    }
    keep_bindings(ctx, op, sub, &c);
    add_choice(s, n, &c);
}

/* The types that an operand gives a parameter it is bound to. */
static uint32_t offered(const Node *n) {
    if (n->kind == NODE_OPERATOR) return n->count;
    return n->kind == NODE_OPEN || n->kind == NODE_PLACE || !n->type ? 0 : n->held ? 2 : 1;
}

static TcType *offer(const Node *n, uint32_t i) {
    return n->kind == NODE_OPERATOR ? n->choices[i].type : i ? n->held : n->type;
}

/* One type of the operand that leads, then the other one follows. */
static bool is_known(TcContext *ctx, TcType *t) {
    return t->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, t, 0) && !tc_type_has_variable(ctx, t, 0);
}

/* What `[.joker]` or `(1...3).map { .plain($0) }` makes next to a list of cards: the operator wants a
 * sequence of the same elements, the operand says of which kind. NULL when that does not settle it. */
static TcType *made_beside(Solver *s, const Op *op, const TcSubst *sub, TcType *param, const Node *side) {
    TcContext *ctx = s->ctx;
    param = tc_resolve(ctx, param);
    /* The other operand can supply a closure's input or a key path's root before its result is known. */
    if (side->kind == NODE_CONTEXT && (param->kind == TC_TY_FUNC ||
        (!side->type && side->expr->kind == EXPR_KEYPATH && tc_keypath_rank(ctx, param) >= 1))) {
        TcSubst here = *sub;
        for (uint32_t i = 0; i < op->cand.gen_param_count; ++i)
            if (!tc_subst_lookup(&here, op->cand.gen_params[i].id))
                tc_subst_add(&here, op->cand.gen_params[i].id, tc_mk_tvar(ctx, TC_LIT_NONE, false));
        TcType *want = tc_subst(ctx, param, &here, 0);
        if (want->kind == TC_TY_FUNC || (want->kind == TC_TY_NOMINAL && want->as.nominal.type_arg_count >= 1 &&
            !tc_type_has_variable(ctx, want->as.nominal.type_args[0], 0))) {
            bool failed = false;
            TcType *made = try_expr(ctx, side->expr, want, &failed, NULL, NULL, NULL);
            if (!failed && is_known(ctx, made)) return made;
        }
        return NULL;
    }
    /* A call may then have to pick a different result to supply Self for the protocol's operator. */
    if (side->kind == NODE_CONTEXT && side->expr->kind == EXPR_CALL && is_self(op, param) && !sub->self_type) {
        uint32_t tid = op->protocol - 1u;
        const TcTypeDef *td = &ctx->typedefs[tid];
        TcType *want = tc_mk_nominal(ctx, td->module, td->name, NULL, 0, tid);
        bool failed = false;
        TcType *made = try_expr(ctx, side->expr, want, &failed, NULL, NULL, NULL);
        return !failed && is_known(ctx, made) ? made : NULL;
    }
    const bool inferred = side->expr && (side->expr->kind == EXPR_ARRAY || side->expr->kind == EXPR_CALL);
    if (side->kind != NODE_CONTEXT || (side->type && !inferred) || param->kind != TC_TY_GEN_PARAM ||
        is_self(op, param) || !own_parameter(op, param->as.gen_param.id)) return NULL;
    const TcImageRules *rules = op_rules(ctx, op);
    if (!rules) return NULL;
    TcSubst here = *sub;
    TcType *open = tc_mk_tvar(ctx, TC_LIT_NONE, false);
    tc_subst_add(&here, param->as.gen_param.id, open);
    TcOuterCall outer = {.rules = rules, .sub = &here, .next = ctx->outer_call};
    ctx->outer_call = &outer;
    bool failed;
    TcType *made = try_expr(ctx, side->expr, open, &failed, NULL, NULL, NULL);
    ctx->outer_call = outer.next;
    return failed || !is_known(ctx, made) || tc_type_has_variable(ctx, made, 0) ? NULL : made;
}

/* One operand has settled a parameter as a function, and the other one is a function that differs in its marks only. */
static void meet_marks(TcContext *ctx, const Op *op, TcSubst *sub, TcType *rest, const Node *other) {
    for (uint32_t k = 0; k < offered(other); ++k) {
        TcSubst both = *sub;
        bool marks = bind(ctx, op, &both, rest, offer(other, k)) && both.count == sub->count;
        for (uint32_t i = 0; marks && i < sub->count; ++i)
            marks = both.pairs[i].gen_id == sub->pairs[i].gen_id && same(ctx, both.pairs[i].replacement, sub->pairs[i].replacement);
        if (marks) *sub = both;
    }
}

static void try_led_by_type(Solver *s, Node *n, const Op *op, uint32_t lead, TcType *type) {
    TcContext *ctx = s->ctx;
    Node *other = n->arity == 2 ? n->side[1u - lead] : NULL;
    TcSubst sub = {0};
    if (!bind(ctx, op, &sub, parameter(ctx, op, lead), type)) return;
    TcType *rest = other ? parameter(ctx, op, 1u - lead) : NULL;
    if (!rest || !is_open(ctx, op, &sub, tc_subst(ctx, rest, &sub, 0), 0)) {
        const uint32_t before = n->count;
        if (other) meet_marks(ctx, op, &sub, rest, other);
        try_bound(s, n, op, &sub);
        /* The other one is no value of this class: both are of one above. */
        for (uint32_t k = 0; other && n->count == before && !other->target && !n->side[lead]->target && k < offered(other); ++k) {
            TcSubst both = sub;
            if (bind(ctx, op, &both, rest, offer(other, k))) try_bound(s, n, op, &both);
        }
        return;
    }
    TcType *made = made_beside(s, op, &sub, rest, other);
    if (made) {
        TcSubst both = sub;
        if (bind(ctx, op, &both, rest, made)) try_bound(s, n, op, &both);
        if (!offered(other) || (offered(other) == 1 && same(ctx, made, offer(other, 0)))) return;
    }
    if (!offered(other)) {
        if (!sub.self_type && !sub.count && other && other->expr && other->expr->kind == EXPR_TUPLE &&
            rest && rest->kind == TC_TY_TUPLE && rest->as.tuple.count == other->expr->as.tuple.elem_count) {
            TcSubst solved = sub;
            bool ok = false;
            for (uint32_t k = 0; k < rest->as.tuple.count; ++k) {
                TcType *pe = plain(ctx, rest->as.tuple.elems[k].type);
                const AstExpr *ae = tc_unwrap_parens(other->expr->as.tuple.elems[k].value);
                if (pe->kind != TC_TY_GEN_PARAM || !own_parameter(op, pe->as.gen_param.id) ||
                    !ae || ae->kind != EXPR_CALL) continue;
                const AstExpr *cal = tc_unwrap_parens(ae->as.call.callee);
                if (!cal || cal->kind != EXPR_IDENT) continue;
                TcNameRef nr = {0};
                if (!tc_lookup_type(ctx, cal->as.ident.name, &nr) || nr.tid >= ctx->typedef_count) continue;
                TcTypeDef *td = &ctx->typedefs[nr.tid];
                if (!td->gen_param_count || (td->kind != TC_NOM_CLASS && td->kind != TC_NOM_STRUCT && td->kind != TC_NOM_ENUM)) continue;
                TcType **targs = TC_SCRATCH_N(ctx, TcType *, td->gen_param_count);
                for (uint32_t gi = 0; gi < td->gen_param_count; ++gi) targs[gi] = tc_mk_tvar(ctx, TC_LIT_NONE, false);
                TcType *inst = tc_mk_nominal(ctx, td->module, td->name, targs, td->gen_param_count, nr.tid);
                TcSubst probe = solved;
                tc_subst_add(&probe, pe->as.gen_param.id, inst);
                TcType *lead_want = plain(ctx, tc_subst(ctx, parameter(ctx, op, lead), &probe, 0));
                if (!tc_type_has_variable(ctx, lead_want, 0)) continue;
                uint32_t mark = tc_trail_mark(ctx);
                int32_t cost = 0;
                bool matched = tc_unify(ctx, lead_want, type, &cost);
                for (uint32_t gi = 0; matched && gi < td->gen_param_count; ++gi) {
                    targs[gi] = plain(ctx, targs[gi]);
                    matched = targs[gi]->kind != TC_TY_VAR && !tc_type_has_variable(ctx, targs[gi], 0);
                }
                tc_trail_rollback(ctx, mark);
                if (matched) {
                    TcType *resolved = tc_mk_nominal(ctx, td->module, td->name, targs, td->gen_param_count, nr.tid);
                    tc_subst_add(&solved, pe->as.gen_param.id, resolved);
                    ok = true;
                }
            }
            if (ok) {
                try_bound(s, n, op, &solved);
                if (n->count) return;
            }
        }
        if (!sub.self_type && !sub.count && is_open(ctx, op, &sub, parameter(ctx, op, lead), 0)) return;
        try_bound(s, n, op, &sub);
    }
    for (uint32_t k = 0; k < offered(other); ++k) {
        TcSubst both = sub;
        if (bind(ctx, op, &both, rest, offer(other, k))) try_bound(s, n, op, &both);
    }
    if (!n->count && other && other->expr && other->expr->kind == EXPR_ARRAY && other->expr->as.array.elem_count &&
        !other->target &&
        !tc_check_type_conforms(ctx, type, sv_from_cstr("RangeReplaceableCollection"), 0)) {
        TcType *elem = tc_iteration_element(ctx, type);
        if (elem && is_known(ctx, elem)) {
            TcType *arr = tc_mk_array(ctx, elem);
            TcSubst both = sub;
            if (bind(ctx, op, &both, rest, arr)) try_bound(s, n, op, &both);
        }
    }
}

/* `[nil] + xs` or `[nil] == xs` for `xs: [Int]`, or `xs + ys` for `ys: [Int?]`: try `[Int?]`
 * when `[Int]` fails and the other side is an array literal containing `nil` or has type `[Int?]`. */
static TcType *wider_array_nil(TcContext *ctx, TcType *type, const Node *first, const Node *other) {
    if (!other || !type || type->kind != TC_TY_ARRAY || first->target) return NULL;
    TcType *inner = plain(ctx, type->as.inner);
    if (inner->kind == TC_TY_OPTIONAL) return NULL;
    if (other->expr && other->expr->kind == EXPR_ARRAY) {
        const AstExpr *arr = other->expr;
        for (uint32_t i = 0; i < arr->as.array.elem_count; ++i) {
            const AstExpr *el = tc_unwrap_parens(arr->as.array.elems[i]);
            if (el && el->kind == EXPR_NIL) return tc_mk_array(ctx, tc_mk_opt(ctx, inner));
        }
    }
    for (uint32_t i = 0; i < offered(other); ++i) {
        TcType *ot = plain(ctx, offer(other, i));
        if (ot->kind == TC_TY_ARRAY && plain(ctx, ot->as.inner)->kind == TC_TY_OPTIONAL &&
            same(ctx, inner, plain(ctx, plain(ctx, ot->as.inner)->as.inner)))
            return tc_mk_array(ctx, tc_mk_opt(ctx, inner));
    }
    return NULL;
}

/* Two different classes meet in the closest one that both are. */
static void try_led_by(Solver *s, Node *n, const Op *op, uint32_t lead) {
    TcContext *ctx = s->ctx;
    const Node *first = n->side[lead], *other = n->arity == 2 ? n->side[1u - lead] : NULL;
    bool meet = op->protocol && other && other->type && other->type->kind == TC_TY_NOMINAL && !first->target &&
                is_self(op, parameter(ctx, op, 0)) && is_self(op, parameter(ctx, op, 1));
    /* So do those of `cat ?? dog`. */
    meet |= !op->protocol && other && other->type && first->type && first->type->kind == TC_TY_OPTIONAL && !first->target;
    for (uint32_t i = 0; i < offered(first); ++i) {
        uint32_t count = n->count, depth = 0;
        for (TcType *t = offer(first, i); t && n->count == count && depth < 64u; ++depth) {
            /* A class-constrained protocol existential widens to its class bound for (Self, Self) protocol operators. */
            if (meet && op->protocol && t->kind == TC_TY_NOMINAL) {
                uint32_t tid = tc_get_type_def_for_type(ctx, t);
                TcType *super = tid != TC_NO_INDEX && ctx->typedefs[tid].kind == TC_NOM_PROTOCOL ? wider_class(ctx, t) : NULL;
                if (super) { t = super; continue; }
            }
            try_led_by_type(s, n, op, lead, t);
            TcType *next = meet ? wider_class(ctx, t) : NULL;
            t = next ? next : wider_array_nil(ctx, t, first, other);
        }
    }
}

static OpTable *table_for(TcContext *ctx, const Node *n);

/* `"a"..."z" ~= c` or `.init(...) ... .init(...) ~= x`: the pattern is Self
 * and the value is Self.Bound. A range whose operands wait on context becomes the one whose Bound
 * is the type of the value. */
static void ask_through_member_with(Solver *s, Node *first, Node *other, const Op *made, TcType *rest) {
    TcContext *ctx = s->ctx;
    if (!made || !made->generic || made->cand.param_count != first->arity) return;
    TcSubst self = {.self_type = result_type(ctx, made)};
    TcType *member = tc_resolve(ctx, tc_subst(ctx, rest, &self, 0));
    for (uint32_t k = 0; member != rest && k < offered(other); ++k) {
        TcSubst found = {0};
        if (bind(ctx, made, &found, member, offer(other, k)))
            ask_for(s, first, plain(ctx, tc_subst(ctx, self.self_type, &found, 0)));
    }
}

static void ask_through_member(Solver *s, Node *n, const Op *op, uint32_t lead) {
    TcContext *ctx = s->ctx;
    Node *first = n->side[lead], *other = n->side[1u - lead];
    if (!op->protocol || first->kind != NODE_OPERATOR || !takes_any_type(first)) return;
    TcType *rest = parameter(ctx, op, 1u - lead);
    if (!is_self(op, parameter(ctx, op, lead)) || rest->kind != TC_TY_GEN_PARAM) return;
    if (first->count) {
        for (uint32_t i = 0, count = first->count; i < count; ++i)
            ask_through_member_with(s, first, other, first->choices[i].op, rest);
        return;
    }
    OpTable *inner = table_for(ctx, first);
    for (uint32_t i = 0; i < inner->generic_count; ++i)
        ask_through_member_with(s, first, other, entry_op(ctx, &inner->entries[inner->generic[i]]), rest);
}

static void try_applicable_op(Solver *s, Node *n, const Op *op) {
    TcContext *ctx = s->ctx;
    if (!op->generic) {
        try_plain(s, n, op);
        return;
    }
    if (n->arity == 2)
        for (uint32_t i = 0; i < 2; ++i) ask_through_member(s, n, op, i);
    /* A literal says least about a parameter that both operands share. */
    const uint32_t before = n->count;
    const Node *l = n->side[0], *r = n->arity == 2 ? n->side[1] : NULL;
    bool left = l->kind == NODE_VALUE || l->kind == NODE_OPERATOR, right = r && (r->kind == NODE_VALUE || r->kind == NODE_OPERATOR);
    if (left || !right) {
        if (r && !left && l->literal != TC_LIT_FLOAT && r->literal == TC_LIT_FLOAT && r->kind == NODE_LITERAL) try_led_by(s, n, op, 1);
        else if (r && !offered(l)) try_led_by(s, n, op, 1);
        else try_led_by(s, n, op, 0);
    }
    /* `cg == d`: the parameter can also be the type of the right one. */
    if (right && (!left || l->kind == NODE_OPERATOR || r->kind == NODE_OPERATOR ||
                  (l->type && r->type && is_float_pair(l->type, r->type)))) try_led_by(s, n, op, 1);
    /* The left operand can convert, or the right literal can choose an
     * overload of a call that has no usable result on its own. */
    else if (r && n->count == before && l->type && r->type && !same(ctx, l->type, r->type) &&
             ((l->kind == NODE_CONTEXT && r->kind == NODE_LITERAL && can_reselect(l)) ||
              l->type->kind == TC_TY_OPTIONAL || r->type->kind == TC_TY_OPTIONAL ||
              (l->type->kind != TC_TY_PRIM && l->type->kind == r->type->kind)))
        try_led_by(s, n, op, 1);
}

static void try_op(Solver *s, Node *n, const Op *op) {
    if (!op || op->cand.param_count != n->arity) return;
    /* A by-value operand can convert, for example from a subclass. Only
     * this candidate may use that conversion if another one takes inout. */
    if (n->arity == 2 && n->expr->kind == EXPR_ASSIGN && !op->cand.params[0].is_inout) {
        Node *left = n->side[0];
        const bool target = left->target;
        left->target = false;
        try_applicable_op(s, n, op);
        left->target = target;
    } else try_applicable_op(s, n, op);
}

/* ---- Collecting ---- */

typedef struct Types { TcType **items; uint32_t count, cap; } Types;

static void add_type(TcContext *ctx, Types *list, TcType *t) {
    for (uint32_t i = 0; i < list->count; ++i) if (same(ctx, list->items[i], t)) return;
    if (list->count == list->cap) {
        uint32_t cap = list->cap ? list->cap * 2u : 8u;
        TcType **more = TC_SCRATCH_N(ctx, TcType *, cap);
        if (list->count) memcpy(more, list->items, sizeof(*more) * list->count);
        list->items = more;
        list->cap = cap;
    }
    list->items[list->count++] = t;
}

static void offered_types(TcContext *ctx, const Node *n, Types *out) {
    if (n->kind == NODE_LITERAL) return;
    for (uint32_t i = 0; i < offered(n); ++i) {
        TcType *t = offer(n, i);
        add_type(ctx, out, t);
        if (t->kind != TC_TY_PRIM) continue;
        if (t->as.prim == TC_PRIM_DOUBLE) add_type(ctx, out, tc_mk_prim(ctx, TC_PRIM_CGFLOAT));
        if (t->as.prim == TC_PRIM_CGFLOAT) add_type(ctx, out, tc_mk_double(ctx));
    }
}

static void try_keyed(Solver *s, Node *n, OpTable *t, uint32_t side, SdkDeclId type) {
    uint32_t lo = 0, hi = t->key_count[side];
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (t->keys[side][mid].type < type) lo = mid + 1u;
        else hi = mid;
    }
    for (; lo < t->key_count[side] && t->keys[side][lo].type == type; ++lo)
        try_op(s, n, entry_op(s->ctx, &t->entries[t->keys[side][lo].entry]));
}

/* Overloads whose fixed type on one side a literal can have. `alone`: only those without one on the other side. */
static void try_for_literal(Solver *s, Node *n, OpTable *t, uint32_t side, bool alone) {
    TcContext *ctx = s->ctx;
    SdkDeclId protocol = literal_protocol(ctx, n->side[side]);
    for (uint32_t i = 0; i < t->key_count[side];) {
        SdkDeclId type = t->keys[side][i].type;
        SdkConformance found;
        bool fits = sdk_find_conformance(tc_image(ctx), type, protocol, &found);
        for (; i < t->key_count[side] && t->keys[side][i].type == type; ++i)
            if (fits && !(alone && t->entries[t->keys[side][i].entry].param[1u - side] != SDK_NONE))
                try_op(s, n, entry_op(ctx, &t->entries[t->keys[side][i].entry]));
    }
}

/* Overloads with a fixed type on one side: that of the operand or one of its superclasses. */
static void try_for_type(Solver *s, Node *n, OpTable *t, uint32_t side, TcType *type) {
    TcContext *ctx = s->ctx;
    for (uint32_t depth = 0; type && type->kind != TC_TY_ERROR && depth < 64u; ++depth) {
        SdkDeclId id = tc_image_decl_of_type(ctx, type);
        if (id != SDK_NONE) try_keyed(s, n, t, side, id);
        if (type->kind != TC_TY_NOMINAL) break;
        uint32_t tid = tc_get_type_def_for_type(ctx, type);
        type = tid != TC_NO_INDEX && ctx->typedefs[tid].kind == TC_NOM_PROTOCOL
             ? tc_image_class_bound(ctx, type) : tc_image_superclass(ctx, type, tid);
        if (type) type = plain(ctx, type);
    }
}

static OpTable *table_for(TcContext *ctx, const Node *n) {
    uint64_t fixity = n->arity == 2 ? 0 : n->expr->kind == EXPR_PREFIX ? MOD_PREFIX : MOD_POSTFIX;
    return image_operators(ctx, n->expr->as.op_expr.op, n->arity, fixity);
}

/* The operands from `side` on give the parameters that the result has left open. */
static void bind_rest(Solver *s, Node *n, const Op *op, const TcSubst *sub, uint32_t side) {
    TcContext *ctx = s->ctx;
    if (side == n->arity) {
        TcSubst done = *sub;
        try_bound(s, n, op, &done);
        return;
    }
    TcType *p = parameter(ctx, op, side);
    if (!is_open(ctx, op, sub, tc_subst(ctx, p, sub, 0), 0)) bind_rest(s, n, op, sub, side + 1u);
    else for (uint32_t i = 0; i < offered(n->side[side]); ++i) {
        TcSubst more = *sub;
        if (bind(ctx, op, &more, p, offer(n->side[side], i))) bind_rest(s, n, op, &more, side + 1u);
    }
    TcSubst more = *sub;
    TcType *made = made_beside(s, op, sub, p, n->side[side]);
    if (made && bind(ctx, op, &more, p, made)) bind_rest(s, n, op, &more, side + 1u);
}

static void try_own_members(Solver *s, Node *n, TcType *want);

/* An overload whose result gives a parameter of it. */
static void try_for_result(Solver *s, Node *n, const Op *op, TcType *want) {
    TcContext *ctx = s->ctx;
    TcSubst sub = {0};
    if (op && op->cand.param_count == n->arity && is_open(ctx, op, NULL, result_type(ctx, op), 0) &&
        bind(ctx, op, &sub, result_type(ctx, op), want)) bind_rest(s, n, op, &sub, 0);
}

static bool takes_any_type(const Node *n) {
    if (n->waits) return true;
    for (uint32_t i = 0; i < n->arity; ++i)
        if (n->side[i]->kind == NODE_LITERAL || n->side[i]->kind == NODE_CONTEXT ||
            n->side[i]->kind == NODE_OPEN ||
            (n->side[i]->kind == NODE_OPERATOR && takes_any_type(n->side[i]))) return true;
    return false;
}

static bool is_wrapped_result_op(TcContext *ctx, const Op *op);
static bool is_array_result_op(TcContext *ctx, const Op *op);
static bool gives_wrapped_parameter(Solver *s, const Node *n, const TcType *want);

/* Alone, `~1` is an Int. Where a UInt is wanted the literal is one, though no operand says so. */
static void ask_for(Solver *s, Node *n, TcType *want) {
    TcContext *ctx = s->ctx;
    const bool any = takes_any_type(n), wrapped = !any && gives_wrapped_parameter(s, n, want);
    if (n->kind != NODE_OPERATOR || n->failed || (!any && !wrapped)) return;
    for (uint32_t i = 0; i < n->count; ++i) if (same(ctx, n->choices[i].type, want)) return;
    for (const Tried *t = n->tried; t; t = t->next) if (same(ctx, t->want, want)) return;
    Tried *tried = TC_SCRATCH_N(ctx, Tried, 1);
    *tried = (Tried){.want = want, .next = n->tried};
    n->tried = tried;
    if (any) {
        try_own_members(s, n, want);
        TcSymbol **fs = TC_SCRATCH_N(ctx, TcSymbol *, TC_MAX_OVERLOAD_CANDS);
        uint32_t fc = tc_lookup_funcs(ctx, n->expr->as.op_expr.op, fs, TC_MAX_OVERLOAD_CANDS);
        uint64_t other = n->arity == 2 ? MOD_PREFIX | MOD_POSTFIX : n->expr->kind == EXPR_PREFIX ? MOD_POSTFIX : MOD_PREFIX;
        for (uint32_t i = 0; i < fc; ++i)
            if (!fs[i]->image_id && !(fs[i]->ast_decl && (fs[i]->ast_decl->mods & other)))
                try_for_result(s, n, function_op(ctx, fs[i]), want);
    }
    OpTable *t = table_for(ctx, n);
    SdkDeclId id = any ? tc_image_decl_of_type(ctx, want) : SDK_NONE;
    if (id != SDK_NONE) try_keyed(s, n, t, 0, id);
    const bool boxing = s->boxing;
    s->boxing = is_box(ctx, want);
    if (wrapped && want->kind == TC_TY_ARRAY) {
        uint32_t prior = n->count;
        const Op **ops = TC_SCRATCH_N(ctx, const Op *, prior);
        for (uint32_t i = 0; i < prior; ++i) ops[i] = n->choices[i].op;
        for (uint32_t i = 0; i < prior; ++i)
            if (is_array_result_op(ctx, ops[i])) try_for_result(s, n, ops[i], want);
    }
    for (uint32_t i = 0; i < t->generic_count; ++i) {
        const Op *op = entry_op(ctx, &t->entries[t->generic[i]]);
        if (wrapped && !(want->kind == TC_TY_ARRAY ? is_array_result_op(ctx, op) : is_wrapped_result_op(ctx, op)))
            continue;
        try_for_result(s, n, op, want);
    }
    s->boxing = boxing;
}

/* `let x: Base? = subOpt ?? optSub` (or `?? nil`): when the best choice already uses a generic
 * overload whose result wraps its own parameter in Optional (`??<T>(T?, T?) -> T?`), an Optional
 * context `Base?` / `Any?` sets T = Base / Any instead of converting the Optional result. */
static bool is_wrapped_result_op(TcContext *ctx, const Op *op) {
    if (!op || !op->generic) return false;
    const TcType *made = tc_resolve(ctx, result_type(ctx, op));
    if (made->kind != TC_TY_OPTIONAL) return false;
    const TcType *in = tc_resolve(ctx, made->as.inner);
    return in->kind == TC_TY_GEN_PARAM && own_parameter(op, in->as.gen_param.id);
}

/* `let xs: [any P] = as + bs` where `as: [A]`, `bs: [B]` share a base class not conforming to `P`:
 * allow generic array/collection operators returning `Self`, `C`, or `[T]` to try the box element type. */
static bool is_array_result_op(TcContext *ctx, const Op *op) {
    if (!op || !op->generic) return false;
    const TcType *made = tc_resolve(ctx, result_type(ctx, op));
    if (is_self(op, made)) return true;
    if (made->kind == TC_TY_GEN_PARAM && own_parameter(op, made->as.gen_param.id)) return true;
    if (made->kind == TC_TY_ARRAY) {
        const TcType *in = tc_resolve(ctx, made->as.inner);
        return in->kind == TC_TY_GEN_PARAM && own_parameter(op, in->as.gen_param.id);
    }
    return false;
}

static bool gives_wrapped_parameter(Solver *s, const Node *n, const TcType *want) {
    if (!want || !n->count) return false;
    if (want->kind == TC_TY_ARRAY) {
        if (!is_box(s->ctx, plain(s->ctx, want->as.inner))) return false;
        for (uint32_t i = 0; i < n->count; ++i) {
            Score score = 0;
            if (converts(s->ctx, n->choices[i].type, (TcType *)want, 0, &score)) return false;
        }
        const Choice *best = NULL;
        for (uint32_t i = 0; i < n->count; ++i)
            if (!best || n->choices[i].score < best->score) best = &n->choices[i];
        return best && best->type->kind == TC_TY_ARRAY && is_array_result_op(s->ctx, best->op);
    }
    if (want->kind != TC_TY_OPTIONAL) return false;
    const Choice *best = NULL;
    for (uint32_t i = 0; i < n->count; ++i)
        if (!best || n->choices[i].score < best->score) best = &n->choices[i];
    return best && is_wrapped_result_op(s->ctx, best->op);
}

/* `??` gives the type that it is asked for: `cat ?? dog` is an Animal where one is wanted. */
static bool gives_own_parameter(Solver *s, const Node *n) {
    OpTable *t = table_for(s->ctx, n);
    for (uint32_t i = 0; i < t->generic_count; ++i) {
        const Op *op = entry_op(s->ctx, &t->entries[t->generic[i]]);
        if (!op || op->cand.param_count != n->arity) continue;
        const TcType *made = result_type(s->ctx, op);
        if (made->kind == TC_TY_GEN_PARAM && own_parameter(op, made->as.gen_param.id)) return true;
    }
    return false;
}

static void try_image_operators(Solver *s, Node *n) {
    TcContext *ctx = s->ctx;
    OpTable *t = table_for(ctx, n);
    Types left = {0}, right = {0};
    offered_types(ctx, n->side[0], &left);
    if (n->arity == 2) offered_types(ctx, n->side[1], &right);
    for (uint32_t i = 0; i < left.count; ++i) try_for_type(s, n, t, 0, left.items[i]);
    /* "a"..."f" has a type alone, and is also what an overload for characters makes of it. */
    if (is_text(n->side[0]) && (n->arity == 1 || is_text(n->side[1]))) try_for_literal(s, n, t, 0, false);
    if (!left.count) {
        /* `nil == c` for a C that is not Equatable: the overload fixes the type of nil only. */
        if (n->side[0]->kind == NODE_LITERAL) try_for_literal(s, n, t, 0, right.count != 0);
        else if (!right.count && n->arity == 2 && n->side[1]->kind == NODE_LITERAL) try_for_literal(s, n, t, 1, false);
        for (uint32_t i = 0; i < right.count; ++i) try_for_type(s, n, t, 1, right.items[i]);
    } else if (!n->count && n->arity == 2 && !right.count && n->side[1]->kind == NODE_LITERAL &&
               takes_any_type(n->side[0])) {
        try_for_literal(s, n, t, 1, false);
    }
    /* Those with a fixed type on the right only. */
    for (uint32_t i = 0; left.count && i < t->key_count[1]; ++i) {
        OpEntry *e = &t->entries[t->keys[1][i].entry];
        if (e->param[0] == SDK_NONE) try_op(s, n, entry_op(ctx, e));
    }
    /* A nil literal or an inferred parameter has no lookup key. Overloads with
     * an autoclosure on the right may be indexed only by their left type. */
    bool open_left = n->side[0]->literal == TC_LIT_NIL || n->side[0]->kind == NODE_OPEN;
    for (uint32_t i = 0; open_left && i < t->key_count[0]; ++i) {
        OpEntry *e = &t->entries[t->keys[0][i].entry];
        if (e->param[1] == SDK_NONE) try_op(s, n, entry_op(ctx, e));
    }
    for (uint32_t i = 0; i < t->generic_count; ++i) try_op(s, n, entry_op(ctx, &t->entries[t->generic[i]]));
}

static bool is_operator_member(const TcMemberDef *m) {
    return m->kind == TC_MEM_FUNC && m->is_static && !m->image_id && (m->ast_decl || m->origin == TC_ORIGIN_MODULE) &&
           m->name.len && !((m->name.ptr[0] | 32) >= 'a' && (m->name.ptr[0] | 32) <= 'z') && m->name.ptr[0] != '_' &&
           m->name.ptr[0] != '`';
}

/* An operator is found by its name wherever it is declared, also when that is in an extension of
 * a library type or in a type that is none of the operands. */
static const OpTables *own_operators(TcContext *ctx) {
    OpTables *all = operator_tables(ctx);
    if (all->scanned < ctx->typedef_count) all->own_count = all->kept;
    for (uint32_t tid = all->scanned; tid < ctx->typedef_count; ++tid)
        for (uint32_t i = 0; i < ctx->typedefs[tid].member_count; ++i) {
            if (!is_operator_member(&ctx->typedefs[tid].members[i])) continue;
            if (all->own_count == all->own_cap) {
                uint32_t cap = all->own_cap ? all->own_cap * 2u : 32u;
                OwnOp *more = ARENA_ALLOC_N(&ctx->arena, OwnOp, cap);
                if (all->own_count) memcpy(more, all->own, all->own_count * sizeof(*more));
                all->own = more;
                all->own_cap = cap;
            }
            TcMemberDef *kept = ARENA_ALLOC(&ctx->arena, TcMemberDef); /* the table can move */
            *kept = ctx->typedefs[tid].members[i];
            all->own[all->own_count++] = (OwnOp){.member = kept};
        }
    /* While members are being entered a type that was looked at can still get more of them. */
    if (ctx->members_entered) {
        all->scanned = ctx->typedef_count;
        all->kept = all->own_count;
    }
    return all;
}

/* Those that types and extensions of the program declare. With `want` only the ones that can give this type. */
static void try_own_members(Solver *s, Node *n, TcType *want) {
    TcContext *ctx = s->ctx;
    StrView name = n->expr->as.op_expr.op;
    uint64_t other = n->arity == 2 ? MOD_PREFIX | MOD_POSTFIX : n->expr->kind == EXPR_PREFIX ? MOD_POSTFIX : MOD_PREFIX;
    bool typed = want || offered(n->side[0]) || (n->arity == 2 && offered(n->side[1]));
    const OpTables *all = own_operators(ctx);
    for (uint32_t i = 0; i < all->own_count; ++i) {
        const TcMemberDef *m = all->own[i].member;
        if (!sv_eq(m->name, name) || m->param_count != n->arity || (m->ast_decl && (m->ast_decl->mods & other)) ||
            tc_hidden_member(ctx, m)) continue;
        if (!all->own[i].op) all->own[i].op = member_op(ctx, m);
        const Op *op = all->own[i].op;
        if (want && op->generic) try_for_result(s, n, op, want);
        else if (typed && (!want || same(ctx, plain(ctx, result_type(ctx, op)), want))) try_op(s, n, op);
    }
}

static void try_own_operators(Solver *s, Node *n) {
    TcContext *ctx = s->ctx;
    TcSymbol **fs = TC_SCRATCH_N(ctx, TcSymbol *, TC_MAX_OVERLOAD_CANDS);
    uint32_t count = tc_lookup_funcs(ctx, n->expr->as.op_expr.op, fs, TC_MAX_OVERLOAD_CANDS);
    uint64_t other = n->arity == 2 ? MOD_PREFIX | MOD_POSTFIX : n->expr->kind == EXPR_PREFIX ? MOD_POSTFIX : MOD_PREFIX;
    for (uint32_t i = 0; i < count; ++i)
        if (!fs[i]->image_id && !(fs[i]->ast_decl && (fs[i]->ast_decl->mods & other))) try_op(s, n, function_op(ctx, fs[i]));
    try_own_members(s, n, NULL);
}

/* ---- The tree ---- */

static bool is_signed_literal(const AstExpr *e) {
    return e->kind == EXPR_PREFIX && e->as.op_expr.rhs && sv_eq_cstr(e->as.op_expr.op, "-") &&
           (e->as.op_expr.rhs->kind == EXPR_INT || e->as.op_expr.rhs->kind == EXPR_FLOAT);
}

/* `&x` and an operator without an operand are something else. */
static bool is_operator(const AstExpr *e) {
    if (e->kind == EXPR_BINARY) return e->as.op_expr.lhs && e->as.op_expr.rhs;
    if (e->kind == EXPR_PREFIX) return e->as.op_expr.rhs && !sv_eq_cstr(e->as.op_expr.op, "&") && !is_signed_literal(e);
    return e->kind == EXPR_POSTFIX && e->as.op_expr.lhs;
}

static Node *new_node(Solver *s, const AstExpr *written, uint32_t depth) {
    Node *n = TC_SCRATCH_N(s->ctx, Node, 1);
    *n = (Node){.expr = tc_unwrap_parens(written), .written = written, .depth = depth};
    return n;
}

static void solve(Solver *s, Node *n);

static bool is_place(const AstExpr *e) {
    return e->kind == EXPR_INOUT || (e->kind == EXPR_PREFIX && e->as.op_expr.rhs && sv_eq_cstr(e->as.op_expr.op, "&"));
}

static void check_place(Solver *s, Node *n) {
    bool failed;
    n->type = try_expr(s->ctx, n->expr, NULL, &failed, NULL, NULL, NULL);
    n->kind = failed || !is_known(s->ctx, n->type) ? NODE_VALUE : NODE_PLACE;
}

/* `$1`, `b`, or `$1()` where that is a parameter that gives a value. */
static bool is_plain_name(const AstExpr *e) {
    if (e->kind == EXPR_CALL && !e->as.call.arg_count && !e->as.call.trailer_count) e = tc_unwrap_parens(e->as.call.callee);
    return e->kind == EXPR_IDENT;
}

static void check_value(Solver *s, Node *n) {
    bool failed, flexible;
    TcLitKind literal;
    TcType *held, *t = try_expr(s->ctx, n->expr, NULL, &failed, &flexible, &literal, &held);
    /* `reduce(0) { $0 + $1 }`: $0 is of the type that the 0 gets, which this operator can decide. */
    if (!failed && (literal == TC_LIT_INT || literal == TC_LIT_FLOAT || literal == TC_LIT_NIL)) {
        n->kind = NODE_LITERAL;
        n->literal = literal;
        n->named = true;
        n->type = literal == TC_LIT_NIL ? NULL : t;
        return;
    }
    n->kind = t->kind == TC_TY_VAR && !failed ? NODE_OPEN : NODE_VALUE;
    n->type = t;
    n->held = held;
    /* `test(letter, "a") { $0 == $1 }`: the operator decides what the text is, and so for a list of literals. */
    if (!failed && flexible && t->kind != TC_TY_VAR && is_plain_name(n->expr)) { n->kind = NODE_CONTEXT; n->named = true; return; }
    /* SIMD4(1, 2, 3, 4) takes its type from the other side, or else is of Int. */
    if (!failed && flexible && n->kind == NODE_VALUE && is_known(s->ctx, t)) n->kind = NODE_CONTEXT;
    /* Alone it has no type: the call of a generic function with nothing but its result to go by. */
    if (failed || (n->kind == NODE_VALUE && !is_known(s->ctx, t))) *n = (Node){.kind = NODE_CONTEXT, .expr = n->expr, .written = n->written, .depth = n->depth,
                                                                                 .untyped = true};
}

/* Literals and calls whose type the context can change have one without it too. */
static void check_context(Solver *s, Node *n) {
    TcContext *ctx = s->ctx;
    n->kind = NODE_CONTEXT;
    if (tc_expr_starts_with_implicit_member(n->expr) || n->expr->kind == EXPR_CLOSURE) return;
    bool failed;
    TcType *t = try_expr(ctx, n->expr, NULL, &failed, NULL, NULL, NULL);
    if (!failed && is_known(ctx, t)) n->type = t;
}

static bool set_literal(Solver *s, Node *n) {
    const AstExpr *e = is_signed_literal(n->expr) ? n->expr->as.op_expr.rhs : n->expr;
    if (e->kind == EXPR_INT) n->literal = TC_LIT_INT;
    else if (e->kind == EXPR_FLOAT) n->literal = TC_LIT_FLOAT;
    else if (e->kind == EXPR_NIL) n->literal = TC_LIT_NIL;
    else if (e->kind != EXPR_BOOL) return false;
    n->kind = NODE_LITERAL;
    n->type = literal_type(s->ctx, n);
    return true;
}

static bool depends_on_context(const AstExpr *e) {
    return e->kind == EXPR_CLOSURE || e->kind == EXPR_KEYPATH || e->kind == EXPR_ARRAY || e->kind == EXPR_DICT ||
           e->kind == EXPR_STRING || e->kind == EXPR_STRING_INTERP || e->kind == EXPR_TUPLE || e->kind == EXPR_TERNARY ||
           tc_expr_starts_with_implicit_member(e) || tc_awaits_context(e, 0);
}

static Node *operand(Solver *s, const AstExpr *written, uint32_t depth) {
    Node *n = new_node(s, written, depth);
    if (is_operator(n->expr)) solve(s, n);
    else if (is_place(n->expr)) check_place(s, n);
    else if (set_literal(s, n)) return n;
    else if (depends_on_context(n->expr)) check_context(s, n);
    else check_value(s, n);
    return n;
}

static void try_operators(Solver *s, Node *n) {
    try_own_operators(s, n);
    try_image_operators(s, n);
    /* list == list.reversed(): the other side can choose the overload of a call. */
    bool calls = false;
    for (uint32_t i = 0; !n->count && i < n->arity; ++i)
        if (n->side[i]->kind == NODE_VALUE && can_reselect(n->side[i]))
            n->side[i]->kind = NODE_CONTEXT, calls = true;
    if (calls) {
        try_own_operators(s, n);
        try_image_operators(s, n);
        /* Retry equality when overloaded call operands return a non-Equatable type
         * by default but have an Equatable alternative (e.g. Sequence.suffix vs Collection.suffix). */
        if (!n->count && n->arity == 2 &&
            (sv_eq_cstr(n->expr->as.op_expr.op, "==") || sv_eq_cstr(n->expr->as.op_expr.op, "!="))) {
            uint32_t eq_tid = protocol_index(s->ctx, "Equatable");
            if (eq_tid != TC_NO_INDEX) {
                TcType *eq = tc_mk_nominal(s->ctx, sv_from_cstr("Swift"), sv_from_cstr("Equatable"), NULL, 0, eq_tid);
                TcType *saved_ty[2] = {n->side[0]->type, n->side[1]->type};
                NodeKind saved_kind[2] = {n->side[0]->kind, n->side[1]->kind};
                bool found_alt = false;
                for (uint32_t i = 0; i < 2; ++i) {
                    Node *side = n->side[i];
                    if (side->expr->kind != EXPR_CALL || side->target || side->kind != NODE_CONTEXT) continue;
                    bool failed = false;
                    TcType *alt = try_expr(s->ctx, side->expr, eq, &failed, NULL, NULL, NULL);
                    if (!failed && alt && !tc_type_has_unknown(s->ctx, alt, 0) &&
                        tc_resolve(s->ctx, alt)->kind != TC_TY_ERROR &&
                        (!side->type || !same(s->ctx, alt, side->type))) {
                        side->type = alt;
                        side->kind = NODE_VALUE;
                        found_alt = true;
                    }
                }
                if (found_alt) {
                    try_own_operators(s, n);
                    try_image_operators(s, n);
                    for (uint32_t i = 0; i < 2; ++i) {
                        n->side[i]->kind = saved_kind[i];
                        if (!n->count) n->side[i]->type = saved_ty[i];
                    }
                }
            }
        }
    }
    /* Retry nil-coalescing when a member lookup (such as `@dynamicMemberLookup`)
     * is overloaded by return type and chose the wrong overload without context. */
    if (!n->count && n->arity == 2 && sv_eq_cstr(n->expr->as.op_expr.op, "??")) {
        TcType *exp = s->expected ? tc_unwrap_alias(s->ctx, tc_resolve(s->ctx, s->expected)) : NULL;
        TcType *want = NULL;
        if (exp && exp->kind != TC_TY_VAR && exp->kind != TC_TY_ERROR && !tc_type_has_unknown(s->ctx, exp, 0))
            want = exp->kind == TC_TY_OPTIONAL ? exp : tc_mk_opt(s->ctx, exp);
        for (uint32_t i = 0; !n->count && i < 2; ++i) {
            Node *side = n->side[i];
            if (side->kind != NODE_VALUE || side->expr->kind != EXPR_MEMBER || side->target) continue;
            TcType *target = want ? want : n->side[1 - i]->type;
            if (target) {
                TcType *tu = tc_unwrap_alias(s->ctx, tc_resolve(s->ctx, target));
                target = (tu->kind == TC_TY_VAR || tu->kind == TC_TY_ERROR || tc_type_has_unknown(s->ctx, tu, 0))
                             ? NULL : (tu->kind == TC_TY_OPTIONAL ? tu : tc_mk_opt(s->ctx, tu));
            }
            if (!target) continue;
            bool failed = false;
            TcType *alt = try_expr(s->ctx, side->expr, target, &failed, NULL, NULL, NULL);
            if (!failed && alt && !tc_type_has_unknown(s->ctx, alt, 0) &&
                tc_resolve(s->ctx, alt)->kind != TC_TY_ERROR &&
                (!side->type || !same(s->ctx, alt, side->type))) {
                TcType *saved_ty = side->type;
                side->type = alt;
                try_own_operators(s, n);
                try_image_operators(s, n);
                if (n->count) side->kind = NODE_CONTEXT;
                else side->type = saved_ty;
            }
        }
    }
    /* Retry nil-coalescing when an overloaded call LHS returns a type that does not
     * conform to ExpressibleByArrayLiteral beside an array literal fallback
     * (e.g. Collection.prefix(while:) Slice<T>? vs Sequence [Element]?). */
    if (!n->count && n->arity == 2 && sv_eq_cstr(n->expr->as.op_expr.op, "??")) {
        Node *lhs = n->side[0], *rhs = n->side[1];
        if (rhs->expr->kind == EXPR_ARRAY &&
            (lhs->expr->kind == EXPR_CALL || lhs->expr->kind == EXPR_OPTIONAL_CHAIN) &&
            !lhs->target && lhs->kind == NODE_CONTEXT) {
            TcType *exp = s->expected ? tc_unwrap_alias(s->ctx, tc_resolve(s->ctx, s->expected)) : NULL;
            TcType *want = NULL;
            if (exp && exp->kind != TC_TY_VAR && exp->kind != TC_TY_ERROR && !tc_type_has_unknown(s->ctx, exp, 0)) {
                want = (exp->kind == TC_TY_OPTIONAL || tc_expr_has_optional_chain(s->ctx, lhs->expr))
                     ? exp : tc_mk_opt(s->ctx, exp);
            } else {
                uint32_t ptid = protocol_index(s->ctx, "ExpressibleByArrayLiteral");
                if (ptid != TC_NO_INDEX) {
                    want = tc_mk_nominal(s->ctx, sv_from_cstr("Swift"), sv_from_cstr("ExpressibleByArrayLiteral"), NULL, 0, ptid);
                    if (!tc_expr_has_optional_chain(s->ctx, lhs->expr)) want = tc_mk_opt(s->ctx, want);
                }
            }
            if (want) {
                bool failed = false;
                TcType *alt = try_expr(s->ctx, lhs->expr, want, &failed, NULL, NULL, NULL);
                if (!failed && alt && !tc_type_has_unknown(s->ctx, alt, 0) &&
                    tc_resolve(s->ctx, alt)->kind != TC_TY_ERROR &&
                    (!lhs->type || !same(s->ctx, alt, lhs->type))) {
                    TcType *saved_ty = lhs->type;
                    lhs->type = alt;
                    lhs->kind = NODE_VALUE;
                    try_own_operators(s, n);
                    try_image_operators(s, n);
                    lhs->kind = NODE_CONTEXT;
                    if (!n->count) lhs->type = saved_ty;
                }
            }
        }
    }
    if (!n->count && n->arity == 2 && sv_eq_cstr(n->expr->as.op_expr.op, "??")) {
        Node *lhs = n->side[0], *rhs = n->side[1];
        TcType *lt = lhs->type ? tc_unwrap_alias(s->ctx, tc_resolve(s->ctx, lhs->type)) : NULL;
        const AstExpr *re = tc_unwrap_parens(rhs->expr);
        if (lt && lt->kind == TC_TY_OPTIONAL && re && re->kind == EXPR_TUPLE) {
            TcType *inner = tc_unwrap_alias(s->ctx, tc_resolve(s->ctx, lt->as.inner));
            if (inner->kind == TC_TY_TUPLE && inner->as.tuple.count == re->as.tuple.elem_count) {
                bool any_nil = false;
                TcTupleElem *es = ARENA_ALLOC_N(&s->ctx->arena, TcTupleElem, inner->as.tuple.count);
                for (uint32_t i = 0; i < inner->as.tuple.count; ++i) {
                    es[i] = inner->as.tuple.elems[i];
                    const AstExpr *elem = tc_unwrap_parens(re->as.tuple.elems[i].value);
                    if (elem && elem->kind == EXPR_NIL && es[i].type->kind != TC_TY_OPTIONAL) {
                        es[i].type = tc_mk_opt(s->ctx, es[i].type);
                        any_nil = true;
                    }
                }
                if (any_nil) {
                    TcType *wt = tc_mk_tuple(s->ctx, es, inner->as.tuple.count);
                    TcType *saved_lt = lhs->type, *saved_rt = rhs->type;
                    int saved_lk = lhs->kind, saved_rk = rhs->kind;
                    lhs->type = tc_mk_opt(s->ctx, wt);
                    rhs->type = wt;
                    rhs->kind = lhs->kind = NODE_VALUE;
                    try_image_operators(s, n);
                    lhs->kind = saved_lk;
                    rhs->kind = saved_rk;
                    if (!n->count) { lhs->type = saved_lt; rhs->type = saved_rt; }
                }
            }
        }
    }
}

static void solve(Solver *s, Node *n) {
    const AstExpr *l = n->expr->as.op_expr.lhs, *r = n->expr->as.op_expr.rhs;
    n->kind = NODE_OPERATOR;
    n->arity = l && r ? 2 : 1;
    n->side[0] = operand(s, l ? l : r, n->depth + 1u);
    if (n->arity == 2) n->side[1] = operand(s, r, n->depth + 1u);
    for (uint32_t i = 0; i < n->arity; ++i) n->failed |= n->side[i]->failed;
    if (n->failed) return;
    try_operators(s, n);
    n->waits = !n->count && gives_own_parameter(s, n);
    n->failed = !n->count && !takes_any_type(n);
}

/* ---- The answer ---- */

/* Whether the choice gives the type that is asked for. Adds the cost of the conversion. */
static bool gives(TcContext *ctx, const Choice *c, TcType *expected, Score *score) {
    *score = c->score;
    if (!expected) return true;
    if (!converts(ctx, c->type, expected, 0, score)) return false;
    /* A generic overload returning T? (like `??<T>(T?, T?) -> T?`) binds T to the contextual
     * Optional's element type rather than converting `Sub? -> Base?` or `Int? -> Any?` after. */
    if (expected->kind == TC_TY_OPTIONAL && c->type->kind == TC_TY_OPTIONAL && !same(ctx, c->type, expected) &&
        is_wrapped_result_op(ctx, c->op))
        *score += 4u * CONVERSION;
    return true;
}

/* A generic overload is not looked at once another one fits that is not held back, even if that one costs more: `byte == 5` compares two
 * UInt8, not a UInt8 with an Int. But no CGFloat becomes a Double for it: `-width` stays a CGFloat, though only the
 * generic overload takes one. */
static bool leaves_out_generic(TcContext *ctx, const Node *n, TcType *expected) {
    Score least[2] = {UINT64_MAX, UINT64_MAX};      /* the conversions between the two that a generic one needs, and another */
    if (starts_with_usual_types(n)) return false;
    for (uint32_t i = 0; i < n->count; ++i) {
        const bool plain = !n->choices[i].op->generic;
        Score score;
        if ((plain && (n->choices[i].held_back || n->choices[i].member_unknown)) || !gives(ctx, &n->choices[i], expected, &score)) continue;
        score = score / FLOAT_CONVERSION % (DISFAVORED / FLOAT_CONVERSION);
        if (score < least[plain]) least[plain] = score;
    }
    return least[1] != UINT64_MAX && least[1] <= least[0];
}

/* `("a"..."f").contains(c)`: a type without the member is not what is meant.
 * Under optional chaining (`(a ?? b)?.tag`), only an Optional base fits. */
static bool lacks_member(Solver *s, const Choice *c) {
    if (!s->member) return false;
    TcType *base = c->type;
    if (s->optional_base) {
        if (base->kind != TC_TY_OPTIONAL) return true;
        base = plain(s->ctx, base->as.inner);
    }
    if (s->member->kind != EXPR_MEMBER) return false;
    uint32_t tid = tc_get_type_def_for_type(s->ctx, base);
    TcMemberDef found;
    return tid != TC_NO_INDEX && !tc_collect_members_rec(s->ctx, tid, s->member->as.member.member.name, false, true, &found, 1, 0);
}

static void leave_out_lacking(Solver *s, Node *n) {
    uint32_t kept = 0;
    if (!s->member || n->count < 2u) return;
    for (uint32_t i = 0; i < n->count; ++i) {
        if (n->choices[i].unknown) return;
        kept += !lacks_member(s, &n->choices[i]);
    }
    if (!kept || kept == n->count) return;
    kept = 0;
    for (uint32_t i = 0; i < n->count; ++i) if (!lacks_member(s, &n->choices[i])) n->choices[kept++] = n->choices[i];
    n->count = kept;
}

static uint32_t choose(Solver *s, const Node *n, TcType *expected, bool *unknown, bool *ambiguous) {
    TcContext *ctx = s->ctx;
    uint32_t best = NOWHERE;
    Score least = 0;
    bool plain_only = leaves_out_generic(ctx, n, expected);
    bool have_known = false;
    for (uint32_t i = 0; i < n->count; ++i) {
        const Choice *c = &n->choices[i];
        Score score;
        if ((plain_only && c->op->generic) || !gives(ctx, c, expected, &score)) continue;
        if (!c->unknown) { have_known = true; break; }
    }
    for (uint32_t i = 0; i < n->count; ++i) {
        const Choice *c = &n->choices[i];
        Score score;
        if ((plain_only && c->op->generic) || (have_known && c->member_unknown) ||
            !gives(ctx, c, expected, &score)) continue;
        if (best == NOWHERE || score < least) {
            best = i;
            least = score;
            *ambiguous = c->ambiguous;
            *unknown = c->unknown;
        } else if (score == least) {
            const Verdict v = judge_choices(ctx, n, c, &n->choices[best]);
            if (v.better && !v.worse) best = i, *ambiguous = c->ambiguous, *unknown = c->unknown;
            else if (v.better && v.worse) *ambiguous = true;
            *unknown |= v.unknown;
        }
    }
    return best;
}

static void commit(Solver *s, Node *n, uint32_t pick, TcType *want);

static void commit_literal(TcContext *ctx, const Node *n, TcType *want) {
    TcType *t = want;
    while (t->kind == TC_TY_OPTIONAL) t = plain(ctx, t->as.inner);
    if (is_box(ctx, t) && n->literal != TC_LIT_NIL) t = n->kind == NODE_CONTEXT ? n->type : literal_type(ctx, n);
    if (n->named) {
        (void)tc_unify(ctx, tc_check_expr(ctx, n->expr, NULL, n->target), n->literal == TC_LIT_NIL ? want : t, NULL);
        return;
    }
    const AstExpr *lit = n->expr->kind == EXPR_PREFIX ? n->expr->as.op_expr.rhs : n->expr;
    if (n->expr->kind == EXPR_PREFIX && lit->kind == EXPR_FLOAT) {
        TcType *had = tc_check_expr(ctx, lit, t, false);
        (void)tc_unify(ctx, had, t, NULL);
    } else {
        TcType *had = tc_check_expr(ctx, n->expr, t, false);
        (void)tc_unify(ctx, had, t, NULL);
    }
    tc_set_expr_type(ctx, n->expr, t);
}

/* The overload with what its parameters stand for. */
static TcSpecCand chosen(TcContext *ctx, const Choice *c) {
    TcSpecCand cand = c->op->cand;
    if (c->self) cand.self_type = c->self;
    /* The associated types that a protocol lists have no binding of their own: they follow from Self. */
    bool bound = cand.owner_gen_param_count > 0;
    for (uint32_t i = 0; i < cand.owner_gen_param_count; ++i) bound &= c->bound[i] != NULL;
    if (bound) {
        cand.owner_type_args = ARENA_ALLOC_N(&ctx->arena, TcType *, cand.owner_gen_param_count);
        cand.owner_type_arg_count = cand.owner_gen_param_count;
        for (uint32_t i = 0; i < cand.owner_gen_param_count; ++i) {
            /* The operands may leave one open; matching the arguments binds it or finds that it stays unknown. */
            if (!c->bound[i]) c->bound[i] = tc_mk_tvar(ctx, TC_LIT_NONE, false);
            cand.owner_type_args[i] = c->bound[i];
        }
        TcSubst sub = {0};
        for (uint32_t i = 0; i < cand.owner_gen_param_count; ++i) tc_subst_add(&sub, cand.owner_gen_params[i].id, c->bound[i]);
        cand.self_type = tc_subst(ctx, cand.self_type, &sub, 0);
    }
    return cand;
}

static void commit_operator(Solver *s, Node *n, const Choice *c) {
    TcContext *ctx = s->ctx;
    for (uint32_t i = 0; i < n->arity; ++i) commit(s, n->side[i], c->pick[i], c->want[i]);
    TcSpecCand cand = chosen(ctx, c);
    AstCallArg args[2] = {{0}, {0}};
    TcSettled settled = {{NULL, NULL}, {NULL, NULL}};
    for (uint32_t i = 0; i < n->arity; ++i) {
        args[i] = (AstCallArg){.value = (AstExpr *)(uintptr_t)n->side[i]->written, .loc = n->side[i]->written->loc};
        settled.expr[i] = n->side[i]->written;
        settled.type[i] = c->want[i];
    }
    const TcSettled *outer = ctx->settled;
    const AstExpr *current = ctx->current_expr;
    ctx->settled = &settled;
    ctx->current_expr = n->expr;
    (void)tc_resolve_overload_call(ctx, cand.debug_name, &cand, 1, args, n->arity, NULL, 0, NULL, n->expr->loc);
    ctx->settled = outer;
    ctx->current_expr = current;
    tc_set_expr_type(ctx, n->expr, c->type);
    TcExprMapSlot *slot = ctx->silent ? NULL : tc_expr_slot(ctx, n->expr);
    if (slot && slot->call && cand.is_member) slot->call->operator_self = cand.self_type;
}

/* ---- A literal beside a value where everything is taken ----
 * Measured: in print(x ?? 0) the literal is what x is, if the Optional of x is there before the operator is looked at.
 * That of `p?.x` and of a generic call is put around the value. Then a literal that would become something else than
 * usual keeps its usual type, and both become an Any. */

static bool is_unusual(TcContext *ctx, const AstExpr *e, TcType *t) {
    e = tc_unwrap_parens(e);
    while (t->kind == TC_TY_OPTIONAL) t = plain(ctx, t->as.inner);
    switch (e->kind) {
        case EXPR_BINARY: return is_unusual(ctx, e->as.op_expr.lhs, t) || is_unusual(ctx, e->as.op_expr.rhs, t);
        case EXPR_TERNARY: return is_unusual(ctx, e->as.ternary.then_expr, t) || is_unusual(ctx, e->as.ternary.else_expr, t);
        case EXPR_ARRAY: return e->as.array.elem_count != 0;
        case EXPR_DICT: return e->as.dict.elem_count != 0;
        case EXPR_PREFIX:
            e = tc_unwrap_parens(e->as.op_expr.rhs);
            return (e->kind == EXPR_INT || e->kind == EXPR_FLOAT) && is_unusual(ctx, e, t);
        case EXPR_INT: return !same(ctx, t, tc_mk_int(ctx));
        case EXPR_FLOAT: return !same(ctx, t, tc_mk_double(ctx));
        case EXPR_BOOL: return !same(ctx, t, tc_mk_bool(ctx));
        case EXPR_STRING: case EXPR_STRING_INTERP: return !same(ctx, t, tc_mk_string(ctx));
        default: return false;
    }
}

static bool is_name(const AstType *t, StrView name) {
    return t && t->kind == TYPE_NAMED && !t->as.named.base && !t->as.named.generic_arg_count && sv_eq(t->as.named.name.name, name);
}

static const AstType *unwrap_ast_optional(const AstType *t) {
    if (!t) return NULL;
    if (t->kind == TYPE_OPTIONAL) return t->as.unary.inner;
    if (t->kind == TYPE_NAMED && t->as.named.generic_arg_count == 1 && sv_eq_cstr(t->as.named.name.name, "Optional") &&
        (!t->as.named.base || (t->as.named.base->kind == TYPE_NAMED && !t->as.named.base->as.named.base &&
                               sv_eq_cstr(t->as.named.base->as.named.name.name, "Swift"))))
        return t->as.named.generic_args[0];
    return NULL;
}

/* `func f<T>(_: T) -> T?` and `func f<T>(_: () -> T) -> T?`: a T that comes from a value is open until the operator is chosen.
 * One from a T.Type or a KeyPath<A, T> is not, and a T of the type around the function never is. */
static bool gives_open_optional(const TcDeclRef *ref) {
    const AstDecl *d = ref && (ref->kind == TC_REF_FUNC || ref->kind == TC_REF_METHOD) ? ref->declaration : NULL;
    const AstType *made = d && d->kind == DECL_FUNC ? unwrap_ast_optional(d->as.func_decl.ret_type) : NULL;
    if (!made) return false;
    const AstGenericClause *own = &d->as.func_decl.generics;
    for (uint32_t i = 0; i < own->param_count; ++i) {
        const StrView name = own->params[i].name.name;
        if (!is_name(made, name)) continue;
        for (uint32_t k = 0; k < d->as.func_decl.param_count; ++k) {
            const AstType *p = d->as.func_decl.params[k].type;
            while (p && p->kind == TYPE_ATTRIBUTED) p = p->as.attributed.inner;
            if (is_name(p, name)) return true;
            if (p && p->kind == TYPE_FUNC) {
                const AstType *ret = p->as.func.ret_type, *ret_in = unwrap_ast_optional(ret);
                if (is_name(ret, name) || is_name(ret_in, name)) return true;
            }
        }
    }
    return false;
}

/* Only where it is certain. The same question is asked again when the tree is built, which refuses what is left. */
static bool is_put_around(TcContext *ctx, const AstExpr *e) {
    e = tc_unwrap_parens(e);
    bool chain = false;
    const AstExpr *open = forced(ctx, e, &chain);
    if (chain) {
        const bool silent = ctx->silent;
        ctx->silent = true;
        const TcType *t = plain(ctx, tc_check_expr(ctx, open, NULL, false));
        ctx->silent = silent;
        return t->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, (TcType *)(uintptr_t)t, 0) && t->kind != TC_TY_OPTIONAL;
    }
    if (e->kind == EXPR_TRY && sv_eq_cstr(e->as.try_expr.qualifier, "?")) {
        const TcType *t = tc_expr_type(ctx, e->as.try_expr.expr);
        return t && tc_resolve(ctx, (TcType *)(uintptr_t)t)->kind != TC_TY_OPTIONAL;
    }
    const TcExprMapSlot *slot = e->kind == EXPR_CALL ? tc_expr_slot(ctx, e) : NULL;
    return slot && gives_open_optional(slot->decl);
}

static bool has_put_around(TcContext *ctx, const Node *n) {
    for (uint32_t i = 0; i < n->arity; ++i) {
        const Node *side = n->side[i];
        if (side->kind == NODE_OPERATOR ? has_put_around(ctx, side) : side->kind == NODE_VALUE && is_put_around(ctx, side->expr))
            return true;
    }
    return false;
}

/* The choice in which both sides become the box that is wanted, if the one that was made is not what stock takes. */
static uint32_t in_the_box(Solver *s, Node *n, const Choice *made, TcType *want) {
    TcContext *ctx = s->ctx;
    want = plain(ctx, want);
    while (want->kind == TC_TY_OPTIONAL) want = plain(ctx, want->as.inner);
    if (ctx->silent || n->arity != 2 || !is_box(ctx, want) || same(ctx, made->type, want) || !made->op->generic) return NOWHERE;
    const TcType *result = result_type(ctx, made->op);
    if (result->kind == TC_TY_OPTIONAL) result = plain(ctx, result->as.inner);
    if (result->kind != TC_TY_GEN_PARAM || !is_unusual(ctx, n->expr, made->type) || !has_put_around(ctx, n)) return NOWHERE;
    ask_for(s, n, want);
    for (uint32_t i = 0; i < n->count; ++i)
        if (n->choices[i].op == made->op && same(ctx, n->choices[i].type, want)) return i;
    return NOWHERE;
}

static void note_operand(TcContext *ctx, const Node *n, TcType *want) {
    if (ctx->lift) tc_note_operand(ctx, n->expr, n->type, want);
}

/* In a trial of a call its other arguments may still have to know what an operator in a closure decided. */
static void commit_in_trial(TcContext *ctx, const Node *n, uint32_t pick, TcType *want) {
    if (n->kind == NODE_OPERATOR) {
        const Choice *c = pick < n->count ? &n->choices[pick] : NULL;
        for (uint32_t i = 0; c && i < n->arity; ++i) commit_in_trial(ctx, n->side[i], c->pick[i], c->want[i]);
        return;
    }
    note_operand(ctx, n, want);
    const TcType *open = n->kind == NODE_OPEN ? tc_resolve(ctx, n->type) : NULL;
    if (open && open->kind == TC_TY_VAR && ctx->tvars[open->as.var.id].awaited) (void)tc_unify(ctx, n->type, want, NULL);
}

/* Calls (directly or under try/await) whose generic result can widen from the operator's parameter type. */
static bool takes_place_want(const AstExpr *e) {
    for (;;) {
        e = tc_unwrap_parens(e);
        if (!e) return false;
        if (e->kind == EXPR_TRY) e = e->as.try_expr.expr;
        else if (e->kind == EXPR_AWAIT) e = e->as.unary.inner;
        else break;
    }
    return e->kind == EXPR_CALL;
}

static void commit(Solver *s, Node *n, uint32_t pick, TcType *want) {
    TcContext *ctx = s->ctx;
    note_operand(ctx, n, want);
    if (n->kind == NODE_OPERATOR) {
        commit_operator(s, n, &n->choices[pick]);
        const uint32_t box = in_the_box(s, n, &n->choices[pick], want);
        if (box != NOWHERE) commit_operator(s, n, &n->choices[box]);
    }
    else if (n->kind == NODE_CONTEXT && n->named) commit_literal(ctx, n, want);
    else if (n->kind == NODE_LITERAL && (n->named || n->literal != TC_LIT_NIL)) commit_literal(ctx, n, want);
    else if (n->kind == NODE_OPEN) (void)tc_unify(ctx, tc_check_expr(ctx, n->expr, NULL, n->target), want, &(int32_t){0});
    else if (n->kind == NODE_LITERAL) (void)tc_unify(ctx, tc_check_expr(ctx, n->expr, want, false), want, &(int32_t){0});
    else if (n->kind == NODE_VALUE && want && n->type && !same(ctx, n->type, want) &&
             takes_place_want(n->expr) && (!n->held || converts(ctx, n->type, want, n->depth, &(Score){0}))) {
        bool failed = false;
        TcType *found = try_expr(ctx, n->expr, want, &failed, NULL, NULL, NULL);
        const bool ok = !failed && !tc_type_has_unknown(ctx, found, 0) &&
                        converts(ctx, found, want, n->depth, &(Score){0});
        (void)tc_check_expr(ctx, n->expr, ok ? want : NULL, n->target);
    }
    else {
        TcType *got = tc_check_expr(ctx, n->expr, n->kind == NODE_VALUE || n->kind == NODE_PLACE ? NULL : want, n->target);
        if (n->kind == NODE_CONTEXT && n->untyped && want && got && got->kind != TC_TY_ERROR &&
            tc_type_has_variable(ctx, got, 0))
            (void)tc_unify(ctx, got, want, &(int32_t){0});
    }
    TcType *t = tc_expr_type(ctx, n->expr);
    for (const AstExpr *e = n->written; e != n->expr; e = e->as.tuple.elems[0].value) tc_set_expr_type(ctx, e, t);
}

static TcType *best_type(TcContext *ctx, const Node *n) {
    if (n->kind != NODE_OPERATOR) return n->type;
    const Choice *best = NULL;
    for (uint32_t i = 0; i < n->count; ++i) if (!best || n->choices[i].score < best->score) best = &n->choices[i];
    return best ? best->type : tc_mk_error(ctx);
}

/* No overload takes the operands: the innermost such operator is the error. */
static TcType *report(Solver *s, Node *n) {
    TcContext *ctx = s->ctx;
    uint32_t errors = ctx->error_count;
    bool nested = false;
    for (uint32_t i = 0; i < n->arity; ++i) {
        Node *side = n->side[i];
        if (side->kind == NODE_OPERATOR && side->failed) (void)report(s, side), nested = true;
        else if (side->kind == NODE_LITERAL && side->literal == TC_LIT_NIL) continue; /* the other side is what is wrong */
        else if (side->kind != NODE_OPERATOR && (side->kind != NODE_CONTEXT || side->untyped || side->type)) {
            TcType *t = tc_resolve(ctx, tc_check_expr(ctx, side->expr, NULL, side->target));
            nested |= side->failed || side->kind == NODE_OPEN || (side->untyped && !is_known(ctx, t)) || t->kind == TC_TY_ERROR;
        }
    }
    if (nested) return ctx->silent || ctx->error_count != errors ? tc_mk_error(ctx) : tc_mk_unknown(ctx);
    StrView op = n->expr->as.op_expr.op;
    TcType *a = best_type(ctx, n->side[0]), *b = n->arity == 2 ? best_type(ctx, n->side[1]) : NULL;
    if (n->arity == 2 && a && b)
        tc_diag_emit(ctx, TC_DIAG_ERROR, n->expr->loc,
                     "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, a), tc_ty_str(ctx, b));
    else if (a || b)
        tc_diag_emit(ctx, TC_DIAG_ERROR, n->expr->loc, "%s operator '%.*s' cannot be applied to an operand of type '%s'",
                     n->arity == 2 ? "binary" : "unary", (int)op.len, op.ptr, tc_ty_str(ctx, a ? a : b));
    else tc_diag_emit(ctx, TC_DIAG_ERROR, n->expr->loc, "operator '%.*s' needs an operand with a type", (int)op.len, op.ptr);
    return tc_mk_error(ctx);
}

static bool measure_text_leaves(TcContext *ctx, const Node *n, bool *one_scalar, bool *one_cluster) {
    if (n->kind == NODE_CONTEXT && n->expr->kind == EXPR_STRING) {
        bool scalar = false, cluster = false;
        text_measure(&ctx->arena, n->expr->as.lit, &scalar, &cluster);
        *one_scalar = *one_scalar && scalar;
        *one_cluster = *one_cluster && cluster;
        return true;
    }
    if (n->kind != NODE_OPERATOR) return false;
    bool found = false;
    for (uint32_t i = 0; i < n->arity; ++i)
        found |= measure_text_leaves(ctx, n->side[i], one_scalar, one_cluster);
    return found;
}

/* (1 + 2) in `max(1 + 2, 2.5)`: its literals wait for a type like a single one does. */
static TcType *wait_for_type(TcContext *ctx, const Node *n, TcType *type) {
    TcLitKind kind = same(ctx, type, tc_mk_int(ctx)) ? TC_LIT_INT : same(ctx, type, tc_mk_string(ctx)) ? TC_LIT_STRING : TC_LIT_FLOAT;
    TcType *var = tc_mk_tvar(ctx, kind, true);
    if (kind == TC_LIT_STRING) {
        bool one_scalar = true, one_cluster = true;
        if (measure_text_leaves(ctx, n, &one_scalar, &one_cluster)) {
            ctx->tvars[var->as.var.id].one_scalar = one_scalar;
            ctx->tvars[var->as.var.id].one_cluster = one_cluster;
        }
    }
    if (ctx->silent) return var;
    tc_record_deferred_lit(ctx, var->as.var.id, n->expr->loc);
    ctx->deferred_lits[ctx->deferred_count - 1u].tree = n->written;
    return var;
}

/* A closure is looked at when the types of its parameters are known: in `(0..<3).map { ... }` the bounds are of Int. */
void tc_image_settle_literals(TcContext *ctx, TcType *type) { default_inside(ctx, type, 0); }

/* 0...1 in `(0...1).contains(x)`: the bounds wait too, as the range follows from their type. */
static TcType *wait_inside(TcContext *ctx, const Node *n, const Choice *c) {
    const TcType *made = plain(ctx, result_type(ctx, c->op)), *t = c->type;
    if (t->kind != TC_TY_NOMINAL || t->as.nominal.type_arg_count != 1 || made->kind != TC_TY_NOMINAL ||
        !is_open(ctx, c->op, NULL, result_type(ctx, c->op), 0)) return NULL;
    TcType *bound = plain(ctx, t->as.nominal.type_args[0]);
    if (!same(ctx, bound, tc_mk_int(ctx)) && !same(ctx, bound, tc_mk_double(ctx)) && !same(ctx, bound, tc_mk_string(ctx))) return NULL;
    TcType *range = ARENA_ALLOC(&ctx->arena, TcType);
    *range = *t;
    range->closed = false;
    range->shape = 0;
    range->as.nominal.type_args = ARENA_ALLOC_N(&ctx->arena, TcType *, 1);
    range->as.nominal.type_args[0] = wait_for_type(ctx, n, bound);
    return range;
}

/* ---- CGFloat beside Double ---- */

/* Either type would do for `g * (d + 3)`. Which one it is follows from the order in which the
 * operators are solved: one that has its turn before an operand of it is solved takes the type of
 * the other operand. Its turn comes by how much is known about its operands, then by how few
 * overloads take them, then from the outside in and from left to right. */

enum { TURN_KNOWN = 96, TURN_SIGN = 90, TURN_HALF = 66, TURN_ASKED = 100, TURN_ONLY_ASKED = 131, TURN_SIGN_ASKED = 30,
       TURN_DOUBLE_WAITS = 5, TURN_READY_BELOW = 15, MANY_OVERLOADS = 40 };

typedef struct Turn { uint32_t score, overloads, place; TcType *type; } Turn;

typedef struct Order {
    Node **nodes;                  /* the operators, from the outside in */
    uint32_t count, cap;
    Turn *turns;                   /* a heap; what a node had to offer before stays in it */
    uint32_t turn_count, turn_cap;
    bool cgfloat, twice;           /* the operand types there are */
} Order;

static bool is_float_type(const TcType *t) {
    return t && t->kind == TC_TY_PRIM && (t->as.prim == TC_PRIM_DOUBLE || t->as.prim == TC_PRIM_CGFLOAT);
}

/* The overloads that take a value of the type there, whatever the other operand is. */
static bool takes(TcContext *ctx, const Op *op, uint32_t side, TcType *type) {
    TcType *p = plain(ctx, parameter(ctx, op, side));
    TcSubst sub = {0};
    Score score = 0;
    if (!op->generic) return converts(ctx, type, p, 0, &score);
    if (!bind(ctx, op, &sub, p, type)) return false;
    TcType *want = plain(ctx, tc_subst(ctx, p, &sub, 0));
    if (!is_open(ctx, op, &sub, want, 0) && !converts(ctx, type, want, 0, &score)) return false;
    if (op->protocol && sub.self_type &&
        tc_image_conforms(ctx, sub.self_type, tc_image_id(ctx, op->protocol - 1u)) == TC_IMAGE_NO) return false;
    const TcImageRules *rules = op->cand.rules;
    for (uint32_t i = 0; rules && i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        TcType *t = same(ctx, r->subject, p) ? type : plain(ctx, tc_subst(ctx, r->subject, &sub, 0));
        if (is_open(ctx, op, &sub, t, 0)) continue;
        if (r->kind == SDK_REQ_CONFORMS && r->def != TC_NO_INDEX &&
            tc_image_conforms(ctx, t, tc_image_id(ctx, r->def)) == TC_IMAGE_NO) return false;
        if (r->kind != SDK_REQ_SAME_TYPE) continue;
        TcType *other = plain(ctx, tc_subst(ctx, r->other, &sub, 0));
        if (!is_open(ctx, op, &sub, other, 0) && !same(ctx, t, other)) return false;
    }
    return true;
}

static uint32_t type_place(const TcType *t) { return !t ? 0 : t->as.prim == TC_PRIM_DOUBLE ? 1u : 2u; }

static uint32_t overloads_for(TcContext *ctx, OpTable *t, TcType *left, TcType *right) {
    uint32_t *known = &t->taking[type_place(left)][type_place(right)];
    if (*known) return *known - 1u;
    uint32_t count = 0;
    for (uint32_t i = 0; i < t->count; ++i) {
        const Op *op = entry_op(ctx, &t->entries[i]);
        count += op && (!left || takes(ctx, op, 0, left)) && (!right || takes(ctx, op, 1, right));
    }
    *known = count + 1u;
    return count;
}

/* Whether the operator makes a Double of Doubles. */
static bool is_float_operator(TcContext *ctx, const Node *n) {
    OpTable *t = table_for(ctx, n);
    if (t->floats) return t->floats == 2u;
    TcType *type = tc_mk_double(ctx);
    SdkDeclId id = tc_image_decl_of_type(ctx, type);
    t->floats = 1;
    for (uint32_t i = 0; id != SDK_NONE && i < t->count && t->floats == 1u; ++i) {
        OpEntry *e = &t->entries[i];
        if (e->param[0] != id || (n->arity == 2 && e->param[1] != id)) continue;
        const Op *op = entry_op(ctx, e);
        if (op && same(ctx, plain(ctx, result_type(ctx, op)), type)) t->floats = 2;
    }
    return t->floats == 2u;
}

/* The result of `func f<T>(_ x: T) -> T` is found after the operators next to it. */
static bool returns_own_parameter(TcContext *ctx, const TcSymbol *f) {
    TcType *t = f->ret_type ? tc_resolve(ctx, f->ret_type) : NULL;
    for (uint32_t i = 0; t && t->kind == TC_TY_GEN_PARAM && i < f->gen_param_count; ++i)
        if (f->gen_params[i].id == t->as.gen_param.id) return true;
    return false;
}

static bool is_found_late(TcContext *ctx, const Node *n) {
    if (n->kind == NODE_OPERATOR) return n->count && n->choices[0].op->generic;
    const AstExpr *callee = n->expr->kind == EXPR_CALL ? n->expr->as.call.callee : NULL;
    if (!callee || callee->kind != EXPR_IDENT) return false;
    TcSymbol *all[TC_MAX_OVERLOAD_CANDS];
    uint32_t count = tc_lookup_funcs(ctx, callee->as.ident.name, all, TC_MAX_OVERLOAD_CANDS);
    for (uint32_t i = 0; i < count; ++i) if (returns_own_parameter(ctx, all[i])) return true;
    return false;
}

/* False when something in the tree is neither of the two types nor a number. */
static bool put_in_order(Solver *s, Order *o, Node *n) {
    TcContext *ctx = s->ctx;
    n->solved = n->asked = NULL;
    n->late = false;
    if (n->kind == NODE_LITERAL) return n->literal == TC_LIT_INT || n->literal == TC_LIT_FLOAT;
    if (n->kind == NODE_OPERATOR && is_float_operator(ctx, n)) {
        if (o->count == o->cap) {
            Node **more = TC_SCRATCH_N(ctx, Node *, o->cap ? o->cap * 2u : 8u);
            if (o->count) memcpy(more, o->nodes, sizeof(*more) * o->count);
            o->nodes = more;
            o->cap = o->cap ? o->cap * 2u : 8u;
        }
        n->place = o->count;
        o->nodes[o->count++] = n;
        for (uint32_t i = 0; i < n->arity; ++i) {
            if (!put_in_order(s, o, n->side[i])) return false;
            n->side[i]->above = n;
        }
        return true;
    }
    TcType *t = n->kind == NODE_OPERATOR ? best_type(ctx, n) : n->type;
    if (!is_float_type(t)) return false;
    *(t->as.prim == TC_PRIM_DOUBLE ? &o->twice : &o->cgfloat) = true;
    /* The branches of a conditional are joined after the operator around it is solved. */
    if (n->expr->kind == EXPR_TERNARY) return true;
    n->solved = t;
    n->late = is_found_late(ctx, n);
    return true;
}

static bool names_value(const Node *n) {
    return n->expr->kind == EXPR_IDENT || n->expr->kind == EXPR_MEMBER || (n->kind == NODE_OPERATOR && n->arity == 1);
}

/* An operand that has one number in it goes first, except for a plain `x + 1`. */
static bool is_ready(const Node *n) {
    if (n->kind != NODE_OPERATOR || n->arity != 2) return false;
    const Node *l = n->side[0], *r = n->side[1];
    if (l->kind == NODE_LITERAL) return r->solved;
    return r->kind == NODE_LITERAL && l->solved && (r->literal == TC_LIT_FLOAT || !names_value(l));
}

static bool next_turn(TcContext *ctx, const Node *n, Turn *out) {
    Node *l = n->side[0], *r = n->arity == 2 ? n->side[1] : NULL;
    *out = (Turn){.overloads = MANY_OVERLOADS, .place = n->place, .type = n->asked};
    if (!r) {
        out->score = l->solved ? TURN_SIGN : TURN_SIGN_ASKED;
        if (l->solved) out->type = l->solved;
        return out->type;
    }
    if (!l->solved && !r->solved) {
        out->score = TURN_ONLY_ASKED;
        return out->type;
    }
    const Node *known = l->solved ? l : r, *other = l->solved ? r : l;
    out->type = known->solved;
    if (l->solved && r->solved) {
        bool equal = same(ctx, l->solved, r->solved);
        out->score = TURN_KNOWN + (equal ? 5u : 0u);
        if (!equal) out->type = tc_mk_double(ctx);
    } else {
        out->score = TURN_HALF;
        if (other->kind != NODE_LITERAL && known->solved->as.prim == TC_PRIM_DOUBLE) out->score -= TURN_DOUBLE_WAITS;
        if (is_ready(other)) out->score -= TURN_READY_BELOW;
        if (n->asked && same(ctx, n->asked, known->solved)) out->score += TURN_ASKED;
    }
    if (!known->late || r->solved == l->solved) out->overloads = overloads_for(ctx, table_for(ctx, n), l->solved, r->solved);
    return true;
}

static bool goes_before(const Turn *a, const Turn *b) {
    if (a->score != b->score) return a->score > b->score;
    return a->overloads != b->overloads ? a->overloads < b->overloads : a->place < b->place;
}

static void add_turn(TcContext *ctx, Order *o, const Node *n) {
    Turn t;
    if (!n || n->kind != NODE_OPERATOR || n->solved || !next_turn(ctx, n, &t)) return;
    if (o->turn_count == o->turn_cap) {
        Turn *more = TC_SCRATCH_N(ctx, Turn, o->turn_cap ? o->turn_cap * 2u : 16u);
        if (o->turn_count) memcpy(more, o->turns, sizeof(*more) * o->turn_count);
        o->turns = more;
        o->turn_cap = o->turn_cap ? o->turn_cap * 2u : 16u;
    }
    uint32_t at = o->turn_count++;
    for (; at && goes_before(&t, &o->turns[(at - 1u) / 2u]); at = (at - 1u) / 2u) o->turns[at] = o->turns[(at - 1u) / 2u];
    o->turns[at] = t;
}

static Turn take_turn(Order *o) {
    Turn first = o->turns[0], last = o->turns[--o->turn_count];
    uint32_t at = 0;
    for (uint32_t next; (next = 2u * at + 1u) < o->turn_count; at = next) {
        if (next + 1u < o->turn_count && goes_before(&o->turns[next + 1u], &o->turns[next])) ++next;
        if (!goes_before(&o->turns[next], &last)) break;
        o->turns[at] = o->turns[next];
    }
    o->turns[at] = last;
    return first;
}

/* The type that the whole tree gets, or NULL when the order does not decide it. */
static TcType *type_by_order(Solver *s, Node *root) {
    TcContext *ctx = s->ctx;
    Order o = {0};
    root->above = NULL;
    if (!put_in_order(s, &o, root) || !o.cgfloat || !o.twice) return NULL;
    for (uint32_t i = 0; i < o.count; ++i) add_turn(ctx, &o, o.nodes[i]);
    while (!root->solved && o.turn_count) {
        Turn t = take_turn(&o), now;
        Node *n = o.nodes[t.place];
        if (n->solved || !next_turn(ctx, n, &now) || now.score != t.score || now.overloads != t.overloads || now.type != t.type) continue;
        n->solved = t.type;
        n->late = n->arity == 1;
        for (uint32_t i = 0; i < n->arity; ++i) {
            Node *side = n->side[i];
            if (side->kind != NODE_OPERATOR || side->solved) continue;
            side->asked = t.type;
            add_turn(ctx, &o, side);
        }
        add_turn(ctx, &o, n->above);
        if (n->above) add_turn(ctx, &o, n->above->above);
    }
    return root->solved;
}

static uint32_t pick_by_order(Solver *s, Node *n, uint32_t pick) {
    const Choice *c = &n->choices[pick];
    if (n->arity != 2 || !is_float_type(c->type) || !(c->score >> 32 & 0xffff) || !is_float_operator(s->ctx, n)) return pick;
    TcType *type = type_by_order(s, n);
    for (uint32_t i = 0; type && i < n->count; ++i)
        if (!n->choices[i].op->generic && !n->choices[i].unknown && !n->choices[i].ambiguous && same(s->ctx, n->choices[i].type, type)) return i;
    return pick;
}

static TcType *answer(Solver *s, Node *n, TcType *expected, const AstDecl **selected) {
    TcContext *ctx = s->ctx;
    TcType *want = expected ? plain(ctx, expected) : NULL;
    /* A result such as Box<_> can rule out unrelated choices. Only a
     * settled result can supply types to the operands themselves. */
    const bool contextual = want && want->kind != TC_TY_VAR && !tc_type_has_unknown(ctx, want, 0);
    const bool open = !contextual || tc_type_has_variable(ctx, want, 0);
    if (!open) {
        TcType *inner = want;
        ask_for(s, n, want);
        while (inner->kind == TC_TY_OPTIONAL) ask_for(s, n, inner = plain(ctx, inner->as.inner));
    }
    if (n->failed || !n->count) {
        if (n->expr->kind == EXPR_ASSIGN) tc_check_compound_place(ctx, n->expr);
        return report(s, n);
    }
    bool unknown = false, ambiguous = false;
    uint32_t pick = contextual ? choose(s, n, want, &unknown, &ambiguous) : NOWHERE;
    /* The caller says what is wrong with the type that it has without a context. */
    if (pick == NOWHERE) {
        unknown = ambiguous = false;
        pick = choose(s, n, NULL, &unknown, &ambiguous);
        uint32_t ordered = pick_by_order(s, n, pick);
        if (ordered != pick) pick = ordered, unknown = ambiguous = false;
    }
    const Choice *c = &n->choices[pick];
    if (n->expr->kind == EXPR_ASSIGN) {
        if (unknown || ambiguous || c->op->cand.param_count != 2 || c->op->cand.params[0].is_inout)
            tc_check_compound_place(ctx, n->expr);
        else n->side[0]->target = false;
    }
    if (unknown) {
        /* When one operand of a binary operator is untyped only because it uses a shorthand
         * closure parameter whose type the other operand determines (e.g.
         * `AsyncSpec(token: $0) != nil || $0.text == "async"`), commit the known side first
         * and re-solve once so the untyped side sees the inferred parameter type. */
        if (!s->retried && n->arity == 2) {
            bool u0 = n->side[0]->untyped || (n->side[0]->kind == NODE_OPERATOR && n->side[0]->count &&
                      n->side[0]->choices[0].unknown);
            bool u1 = n->side[1]->untyped || (n->side[1]->kind == NODE_OPERATOR && n->side[1]->count &&
                      n->side[1]->choices[0].unknown);
            if (!u0 && n->side[0]->kind == NODE_OPERATOR) {
                for (uint32_t k = 0; k < n->side[0]->arity; ++k) u0 |= n->side[0]->side[k]->untyped;
            }
            if (!u1 && n->side[1]->kind == NODE_OPERATOR) {
                for (uint32_t k = 0; k < n->side[1]->arity; ++k) u1 |= n->side[1]->side[k]->untyped;
            }
            if (u0 != u1) {
                uint32_t known = u0 ? 1u : 0u;
                Node *ks = n->side[known];
                if (!ks->failed && (ks->kind == NODE_VALUE || (ks->kind == NODE_OPERATOR && c->pick[known] != NOWHERE))) {
                    uint32_t mark = tc_trail_mark(ctx);
                    bool sav_s = ctx->silent;
                    if (ctx->silent) {
                        /* Bind closure params via a lightweight silent check of the known operand. */
                        (void)tc_check_expr(ctx, ks->expr, c->want[known], ks->target);
                    } else {
                        commit(s, ks, c->pick[known], c->want[known]);
                    }
                    Solver s2 = *s;
                    s2.retried = true;
                    s2.unknown = false;
                    s2.member_unknown = false;
                    Node *n2 = new_node(&s2, n->expr, n->depth);
                    solve(&s2, n2);
                    leave_out_lacking(&s2, n2);
                    bool unk2 = false, amb2 = false;
                    uint32_t pick2 = contextual ? choose(&s2, n2, want, &unk2, &amb2) : NOWHERE;
                    if (pick2 == NOWHERE) {
                        unk2 = amb2 = false;
                        pick2 = choose(&s2, n2, NULL, &unk2, &amb2);
                    }
                    if (!n2->failed && pick2 != NOWHERE && !unk2 && !amb2) {
                        ctx->silent = sav_s;
                        return answer(&s2, n2, expected, selected);
                    }
                    tc_trail_rollback(ctx, mark);
                    ctx->silent = sav_s;
                }
            }
        }
        for (uint32_t i = 0; i < n->arity; ++i)
            if (n->side[i]->kind == NODE_VALUE) (void)tc_check_expr(ctx, n->side[i]->expr, NULL, n->side[i]->target);
        return tc_mk_unknown(ctx);
    }
    if (ambiguous) {
        StrView op = n->expr->as.op_expr.op;
        tc_diag_emit(ctx, TC_DIAG_ERROR, n->expr->loc, "ambiguous use of operator '%.*s'", (int)op.len, op.ptr);
        return tc_mk_error(ctx);
    }
    if (open && only_literals(n) && (same(ctx, c->type, tc_mk_int(ctx)) || same(ctx, c->type, tc_mk_double(ctx))))
        return wait_for_type(ctx, n, c->type);
    TcType *range = open && only_literals(n) ? wait_inside(ctx, n, c) : NULL;
    if (range) return range;
    if (!ctx->silent) commit(s, n, pick, open ? c->type : want);
    else commit_in_trial(ctx, n, pick, want);
    /* Overload trials do not write the expression map. */
    if (selected) *selected = ctx->silent ? c->op->cand.declaration : tc_resolved_overload(ctx, n->expr);
    /* Fewer conversions decide between the overloads of an enclosing call. */
    ctx->spec_cost += (int32_t)(c->score >> 32 & 0xffff) * tc_conversion_cost(ctx, TC_CONV_DOUBLE, 2) +
                      (int32_t)(c->score >> 16 & 0xffff) * tc_literal_cost(ctx, false, 1) +
                      (int32_t)(c->score >> 8 & 0xff) * tc_conversion_cost(ctx, TC_CONV_OPTIONAL, 0);
    return ctx->silent ? c->type : tc_expr_type(ctx, n->expr);
}

/* NULL when an operand has a type that the rules elsewhere still take. */
TcType *tc_image_operator(TcContext *ctx, const AstExpr *expr, TcType *expected) {
    if (!tc_image(ctx) || !is_operator(expr)) return NULL;
    /* Only the base itself has the member, not what is inside of it. */
    const AstExpr *member = ctx->member_of;
    Solver s = {.ctx = ctx};
    const AstExpr *mb = NULL;
    if (member && member->kind == EXPR_MEMBER) mb = tc_unwrap_parens(member->as.member.base);
    else if (member && (member->kind == EXPR_SUBSCRIPT || member->kind == EXPR_CALL)) mb = tc_unwrap_parens(member->as.call.callee);
    if (mb == expr && member->kind == EXPR_MEMBER) s.member = member;
    else if (mb && mb->kind == EXPR_OPTIONAL_CHAIN && tc_unwrap_parens(mb->as.unary.inner) == expr) {
        s.member = member;
        s.optional_base = true;
    }
    ctx->member_of = NULL;
    s.expected = expected;
    Node *n = new_node(&s, expr, 0);
    solve(&s, n);
    leave_out_lacking(&s, n);
    TcType *type = answer(&s, n, expected, NULL);
    ctx->member_of = member;
    return type;
}

/* `target op= value`; the target has been checked. False as above. */
TcType *tc_image_assignment(TcContext *ctx, const AstExpr *expr, TcType *target, const AstDecl **selected) {
    target = plain(ctx, target);
    if (!tc_image(ctx)) return NULL;
    Solver s = {.ctx = ctx};
    Node *n = new_node(&s, expr, 0), *left = new_node(&s, expr->as.op_expr.lhs, 1);
    n->kind = NODE_OPERATOR;
    n->arity = 2;
    left->kind = NODE_VALUE;
    left->type = target;
    left->target = true;
    n->side[0] = left;
    n->side[1] = operand(&s, expr->as.op_expr.rhs, 1);
    n->failed = n->side[1]->failed;
    if (!n->failed) try_operators(&s, n);
    const AstExpr *outer = ctx->assigned;
    ctx->assigned = expr;
    TcType *got = answer(&s, n, NULL, selected);
    ctx->assigned = outer;
    return got ? got : tc_mk_void(ctx);
}

/* An operator named as a function: the operands are values of the types that the context wants.
 * NULL when no overload fits, an unknown type when the context says too little. */
static TcType *operator_value(TcContext *ctx, const AstExpr *expr, StrView op, TcType *want, AstExprKind kind) {
    uint32_t arity = want->as.func.param_count;
    AstExpr none = {.kind = EXPR_WILDCARD, .loc = expr->loc}, use = {.kind = kind, .loc = expr->loc};
    use.as.op_expr.op = op;
    use.as.op_expr.lhs = kind == EXPR_PREFIX ? NULL : &none;
    use.as.op_expr.rhs = kind == EXPR_POSTFIX ? NULL : &none;
    Solver s = {.ctx = ctx};
    Node *n = new_node(&s, &use, 0);
    n->kind = NODE_OPERATOR;
    n->arity = arity;
    bool open = true;
    for (uint32_t i = 0; i < arity; ++i) {
        Node *side = n->side[i] = new_node(&s, &none, 1);
        TcType *t = plain(ctx, want->as.func.params[i].type);
        if (tc_type_has_unknown(ctx, t, 0)) return tc_mk_unknown(ctx);
        side->type = t;
        side->target = want->as.func.params[i].is_inout;
        side->kind = t->kind == TC_TY_VAR ? NODE_OPEN : NODE_VALUE;
        if (t->kind == TC_TY_VAR && tc_literal_default(ctx, t) != t) {
            side->kind = NODE_LITERAL;
            side->literal = ctx->tvars[t->as.var.id].lit_kind;
            side->type = tc_literal_default(ctx, t);
        }
        open &= side->kind == NODE_OPEN;
    }
    if (open) return tc_mk_unknown(ctx);
    try_own_operators(&s, n);
    try_image_operators(&s, n);
    TcType *ret = plain(ctx, want->as.func.ret);
    bool unknown = false, ambiguous = false, any = tc_type_has_variable(ctx, ret, 0) || tc_type_has_unknown(ctx, ret, 0);
    uint32_t pick = choose(&s, n, any ? NULL : ret, &unknown, &ambiguous);
    if (pick == NOWHERE) return NULL;
    if (unknown || ambiguous) return tc_mk_unknown(ctx);
    TcSpecCand cand = chosen(ctx, &n->choices[pick]);
    for (uint32_t i = 0; i < arity; ++i)
        if (!tc_assignable(ctx, want->as.func.params[i].type, n->choices[pick].want[i], &(int32_t){0})) return NULL;
    return tc_function_value(ctx, expr, &cand, 1, false, want);
}

/* A function of one parameter is a prefix operator, or else a postfix one like x... */
TcType *tc_image_operator_value(TcContext *ctx, const AstExpr *expr, StrView op, TcType *want) {
    uint32_t arity = want->as.func.param_count;
    if (arity == 2) return operator_value(ctx, expr, op, want, EXPR_BINARY);
    if (arity != 1) return NULL;
    TcType *before = operator_value(ctx, expr, op, want, EXPR_PREFIX);
    return before ? before : operator_value(ctx, expr, op, want, EXPR_POSTFIX);
}

/* The type of a tree of literals is known now. */
void tc_image_finish_tree(TcContext *ctx, const AstExpr *tree, TcType *type) {
    TcScratchMark mark = tc_scratch_mark(ctx);
    (void)tc_image_operator(ctx, tc_unwrap_parens(tree), type);
    tc_scratch_release(ctx, mark);
}
