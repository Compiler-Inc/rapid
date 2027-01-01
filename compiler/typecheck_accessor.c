#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* The accessors of properties and subscripts: which read and which write, and what their bodies hand
 * out. A coroutine yields the value or a place that can be changed and returns nothing, an addressor
 * returns a pointer, `borrow` and `mutate` return the place itself. */

typedef enum Hands { HANDS_NOTHING, HANDS_VALUE, HANDS_PLACE, HANDS_YIELD, HANDS_YIELD_PLACE, HANDS_POINTER,
                     HANDS_MUTABLE_POINTER } Hands;

typedef struct Rule {
    const char *kind;
    bool reads, writes;
    Hands hands;
    const char *parameter;         /* the name that is there without being written */
} Rule;

static const Rule *rule_of(StrView kind) {
    static const Rule rules[] = {
        {"get", true, false, HANDS_VALUE, NULL},
        {"set", false, true, HANDS_NOTHING, "newValue"},
        {"_read", true, false, HANDS_YIELD, NULL},
        {"read", true, false, HANDS_YIELD, NULL},
        {"_modify", false, true, HANDS_YIELD_PLACE, NULL},
        {"modify", false, true, HANDS_YIELD_PLACE, NULL},
        {"borrow", true, false, HANDS_VALUE, NULL},
        {"mutate", false, true, HANDS_PLACE, NULL},
        {"unsafeAddress", true, false, HANDS_POINTER, NULL},
        {"unsafeMutableAddress", false, true, HANDS_MUTABLE_POINTER, NULL},
        {"willSet", false, false, HANDS_NOTHING, "newValue"},
        {"didSet", false, false, HANDS_NOTHING, "oldValue"},
        {"init", false, false, HANDS_NOTHING, "newValue"},
    };
    for (size_t i = 0; i < sizeof(rules) / sizeof(rules[0]); ++i)
        if (sv_eq_cstr(kind, rules[i].kind)) return &rules[i];
    return NULL;
}

bool tc_accessor_reads(const AstAccessor *a) {
    const Rule *r = rule_of(a->kind);
    return r && r->reads;
}

bool tc_accessor_writes(const AstAccessor *a) {
    const Rule *r = rule_of(a->kind);
    return r && r->writes;
}

/* Every subscript of a source file has a block. In the interface of a header one without a block can be set,
 * and one that only reads says `{ get }`. */
bool tc_subscript_writes(const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.func_decl.accessor_count; ++i)
        if (tc_accessor_writes(&d->as.func_decl.accessors[i])) return true;
    return !d->as.func_decl.accessor_count && !d->as.func_decl.has_body;
}

/* Whether its body may change self. */
bool tc_accessor_mutates(const AstAccessor *a) {
    if (a->mods & MOD_MUTATING) return true;
    return !tc_accessor_reads(a) && !(a->mods & MOD_NONMUTATING);
}

/* Whether a variable that is declared with `var` can be written: it has no block, or one that writes or only observes. */
bool tc_binding_writable(const AstPatternBinding *b) {
    bool yes = !b->has_accessor_block;
    for (uint32_t i = 0; i < b->accessor_count; ++i)
        yes = yes || tc_accessor_writes(&b->accessors[i]) || sv_eq_cstr(b->accessors[i].kind, "willSet") || sv_eq_cstr(b->accessors[i].kind, "didSet");
    return yes;
}

StrView tc_accessor_parameter(const AstAccessor *a) {
    const Rule *r = rule_of(a->kind);
    if (!r || !r->parameter) return sv_empty();
    return a->param_name.name.len ? a->param_name.name : sv_from_cstr(r->parameter);
}

/* What the body returns, and in `words` what it yields. */
TcType *tc_accessor_result(TcContext *ctx, const AstAccessor *a, TcType *value, TcBodyWords *words) {
    const Rule *r = rule_of(a->kind);
    *words = (TcBodyWords){0};
    switch (r ? r->hands : HANDS_NOTHING) {
        case HANDS_PLACE: words->returns_place = true; return value;
        case HANDS_VALUE: return value;
        case HANDS_POINTER: return tc_image_swift_type(ctx, "UnsafePointer", &value, 1);
        case HANDS_MUTABLE_POINTER: return tc_image_swift_type(ctx, "UnsafeMutablePointer", &value, 1);
        case HANDS_YIELD_PLACE: words->yields_place = true; words->yields = value; break;
        case HANDS_YIELD: words->yields = value; break;
        case HANDS_NOTHING: break;
    }
    return tc_mk_void(ctx);
}

static bool returns_result(const AstAccessor *a) {
    const Rule *r = rule_of(a->kind);
    return r && r->hands != HANDS_NOTHING && r->hands != HANDS_YIELD && r->hands != HANDS_YIELD_PLACE;
}

/* The body of an accessor of a property. The caller says whether it may change self. */
void tc_check_accessor_body(TcContext *ctx, const AstDecl *decl, const AstAccessor *a, StrView name, TcType *type) {
    if (!a->has_body || (ctx->opts.bodies_left_out && !a->body_count)) return;
    tc_push_scope(ctx);
    TcType *saved_ret = ctx->cur_ret_type;
    TcBodyWords saved_words = ctx->words, words;
    TcType *result = tc_accessor_result(ctx, a, type, &words);
    ctx->words = words;
    StrView parameter = tc_accessor_parameter(a);
    if (parameter.len && !a->param_name.name.len) tc_scope_add_var(ctx, parameter, type, false)->fixed = TC_FIXED_IMPLICIT;
    else if (parameter.len) tc_scope_add_var(ctx, parameter, type, false);
    if (returns_result(a)) {
        tc_check_computed_getter_body(ctx, decl, a, name, result);
    } else {
        ctx->cur_ret_type = result;
        tc_check_stmts(ctx, a->body, a->body_count);
    }
    ctx->words = saved_words;
    ctx->cur_ret_type = saved_ret;
    tc_pop_scope(ctx);
}

/* The operand of a statement that the tree keeps as the call `word(operand)`. */
static const AstExpr *callee_named(const AstExpr *e, const char *word) {
    if (e->kind != EXPR_CALL || e->as.call.trailer_count || !e->as.call.callee) return NULL;
    const AstExpr *callee = e->as.call.callee;
    return callee->kind == EXPR_IDENT && sv_eq_cstr(callee->as.ident.name, word) ? callee : NULL;
}

static void record_word(TcContext *ctx, const AstExpr *call, TcType *operand, bool place) {
    const AstExpr *callee = call->as.call.callee;
    TcFuncParam param = {.type = operand, .is_inout = place};
    TcDeclRef ref = tc_named_ref(TC_REF_FUNC, callee->as.ident.name);
    tc_set_expr_type(ctx, callee, tc_mk_func(ctx, &param, 1u, tc_mk_void(ctx), false, false));
    tc_record_decl(ctx, callee, ref);
    tc_set_expr_type(ctx, call, tc_mk_void(ctx));
    tc_record_decl(ctx, call, ref);
}

static bool same_yield_place_type(TcContext *ctx, TcType *a, TcType *b, uint32_t depth);

static bool collect_proto_parts(TcContext *ctx, TcType *ty, TcType **out, uint32_t *count, uint32_t cap, uint32_t depth) {
    if (depth > 16u) return false;
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_body_type(ctx, ty)));
    if (!ty || ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
    if (td->kind != TC_NOM_PROTOCOL) return false;
    if (td->part_count) {
        for (uint32_t i = 0; i < td->part_count; ++i) {
            if (!collect_proto_parts(ctx, td->parts[i], out, count, cap, depth + 1u)) return false;
        }
        return true;
    }
    if (*count >= cap) return false;
    out[(*count)++] = ty;
    return true;
}

/* True if protocol `sub` equals or inherits from protocol `sup` (with matching primary associated type args). */
static bool proto_part_implies(TcContext *ctx, TcType *sub, TcType *sup, uint32_t depth) {
    uint32_t sub_tid = sub->as.nominal.type_def_idx, sup_tid = sup->as.nominal.type_def_idx;
    if (sub_tid == sup_tid || (ctx->opts.image && tc_image_same_named(ctx, sub_tid, sup_tid))) {
        if (sub->as.nominal.type_arg_count != sup->as.nominal.type_arg_count) return false;
        for (uint32_t i = 0; i < sub->as.nominal.type_arg_count; ++i) {
            if (!same_yield_place_type(ctx, sub->as.nominal.type_args[i], sup->as.nominal.type_args[i], depth + 1u))
                return false;
        }
        return true;
    }
    if (sup->as.nominal.type_arg_count) return false;
    return tc_nominal_is_subtype_of(ctx, sub_tid, sup->as.nominal.name, 0);
}

/* Canonical type equality for inout `yield &expr`, covering body equalities, re-exported aliases, and
 * canonically equivalent protocol compositions (`any Base & Sub` == `any Sub` where `Sub: Base`). */
static bool same_yield_place_type(TcContext *ctx, TcType *a, TcType *b, uint32_t depth) {
    if (!a || !b || depth > 16u) return false;
    a = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_body_type(ctx, a)));
    b = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_body_type(ctx, b)));
    if (a->kind == TC_TY_TUPLE && b->kind == TC_TY_TUPLE) {
        if (a->as.tuple.count != b->as.tuple.count || a->exist != b->exist) return false;
        for (uint32_t i = 0; i < a->as.tuple.count; ++i) {
            if (!sv_eq(a->as.tuple.elems[i].label, b->as.tuple.elems[i].label) ||
                !same_yield_place_type(ctx, a->as.tuple.elems[i].type, b->as.tuple.elems[i].type, depth + 1u))
                return false;
        }
        return true;
    }
    if (tc_unify(ctx, a, b, NULL)) return true;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case TC_TY_OPTIONAL:
        case TC_TY_ARRAY:
        case TC_TY_SET:
            return same_yield_place_type(ctx, a->as.inner, b->as.inner, depth + 1u);
        case TC_TY_DICT:
            return same_yield_place_type(ctx, a->as.dict.key, b->as.dict.key, depth + 1u) &&
                   same_yield_place_type(ctx, a->as.dict.val, b->as.dict.val, depth + 1u);
        case TC_TY_NOMINAL: {
            if (a->exist != b->exist || a->as.nominal.sendable_keypath != b->as.nominal.sendable_keypath) return false;
            uint32_t left = a->as.nominal.type_def_idx, right = b->as.nominal.type_def_idx;
            if (left < ctx->typedef_count && right < ctx->typedef_count &&
                (left == right || (ctx->opts.image && tc_image_same_named(ctx, left, right)))) {
                if (a->as.nominal.type_arg_count != b->as.nominal.type_arg_count) return false;
                for (uint32_t i = 0; i < a->as.nominal.type_arg_count; ++i) {
                    if (!same_yield_place_type(ctx, a->as.nominal.type_args[i], b->as.nominal.type_args[i], depth + 1u))
                        return false;
                }
                return true;
            }
            TcType *pa[16], *pb[16];
            uint32_t na = 0, nb = 0;
            if (!collect_proto_parts(ctx, a, pa, &na, 16u, 0) || !collect_proto_parts(ctx, b, pb, &nb, 16u, 0) ||
                !na || !nb) return false;
            for (uint32_t i = 0; i < na; ++i) {
                bool covered = false;
                for (uint32_t j = 0; j < nb && !covered; ++j) covered = proto_part_implies(ctx, pb[j], pa[i], depth);
                if (!covered) return false;
            }
            for (uint32_t j = 0; j < nb; ++j) {
                bool covered = false;
                for (uint32_t i = 0; i < na && !covered; ++i) covered = proto_part_implies(ctx, pa[i], pb[j], depth);
                if (!covered) return false;
            }
            return true;
        }
        default:
            return false;
    }
}

/* A place of another type cannot be changed through this accessor, so nothing converts. */
static void check_yielded(TcContext *ctx, const AstExpr *value) {
    TcType *want = tc_body_type(ctx, ctx->words.yields);
    const AstExpr *inner = value->kind == EXPR_UNSAFE ? value->as.unary.inner : value;
    bool place = inner->kind == EXPR_INOUT;
    if (place != ctx->words.yields_place) {
        (void)tc_check_expr(ctx, value, want, false);
        if (place) tc_diag_emit(ctx, TC_DIAG_ERROR, value->loc,
                                "'&' may only be used to pass an argument to inout parameter");
        else tc_diag_emit(ctx, TC_DIAG_ERROR, value->loc,
                          "yielding mutable value of type '%s' requires explicit '&'", tc_ty_str(ctx, want));
        return;
    }
    TcType *got = tc_check_expr(ctx, value, want, false);
    tc_record_wanted(ctx, value, want);
    if (place ? !same_yield_place_type(ctx, got, want, 0) : !tc_assignable(ctx, got, want, NULL))
        tc_diag_emit(ctx, TC_DIAG_ERROR, value->loc,
                     place ? "cannot yield reference to storage of type '%s' as an inout yield of type '%s'"
                           : "cannot convert value of type '%s' to expected yield type '%s'",
                     tc_ty_str(ctx, got), tc_ty_str(ctx, want));
}

static bool check_yield(TcContext *ctx, const AstExpr *e) {
    if (!ctx->words.yields || !callee_named(e, "yield")) return false;
    const AstCallArg *args = e->as.call.args;
    if (e->as.call.arg_count != 1u || args[0].label.len) {
        for (uint32_t i = 0; i < e->as.call.arg_count; ++i) (void)tc_check_expr(ctx, args[i].value, NULL, false);
        tc_diag_emit(ctx, TC_DIAG_ERROR, e->loc, "expected 1 yield value(s)");
    } else {
        check_yielded(ctx, args[0].value);
    }
    record_word(ctx, e, ctx->words.yields, ctx->words.yields_place);
    return true;
}

/* `discard self` ends the value without its deinit. The tree does not tell it from discard(self), so a
 * function with that name goes first. */
static bool check_discard(TcContext *ctx, const AstExpr *e) {
    const AstExpr *callee = ctx->words.discards ? callee_named(e, "discard") : NULL;
    if (!callee || e->as.call.arg_count != 1u || e->as.call.args[0].label.len ||
        e->as.call.args[0].value->kind != EXPR_SELF) return false;
    TcSymbol *f;
    TcMemberDef m;
    if (tc_lookup_var_only(ctx, callee->as.ident.name) || tc_lookup_funcs(ctx, callee->as.ident.name, &f, 1u) ||
        tc_collect_members_rec(ctx, ctx->cur_owner_idx, callee->as.ident.name, false, true, &m, 1u, 0)) return false;
    record_word(ctx, e, tc_check_expr(ctx, e->as.call.args[0].value, NULL, false), false);
    return true;
}

bool tc_check_word_stmt(TcContext *ctx, const AstExpr *e) {
    return e && (check_yield(ctx, e) || check_discard(ctx, e));
}
