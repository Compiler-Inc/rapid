/*
 * lw_cast.c: `is`, `as?` and `as!`.
 *
 * References and metatypes are cast as objects, and a metatype to an object. Everything else goes through memory: the runtime takes the value there
 * and writes the new one. Arrays, dictionaries and sets have functions of their own in the library.
 *
 * Which Optionals are opened before that, cast_levels.h says. A nil in one that the result has too is no failure: from
 * there the code goes to a block of its own that makes the nil of that level.
 */
#include "lw_cast.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P21); these lines go when they are there. */
typedef struct LwMerge LwMerge;
typedef enum LwExist { LW_EX_NONE = 0, LW_EX_OPAQUE, LW_EX_CLASS, LW_EX_ERROR, LW_EX_META } LwExist;
LwMerge *lw_merge(LwFn *f, const Ty *lowered, LwWant want);
LwWant lw_merge_want(const LwMerge *m, TlPattern pattern);
void lw_merge_give(LwFn *f, LwMerge *m, LwVal v);
LwVal lw_merge_end(LwFn *f, LwMerge *m);
bool lw_opt_some(LwFn *f, const Ty *lowered, LwVal payload, IrValue *into, LwVal *out);
bool lw_opt_none(LwFn *f, const Ty *lowered, IrValue *into, LwVal *out);
bool lw_opt_open(LwFn *f, LwVal v, IrBlock **none, IrValue **payload);
bool lw_unexpected_nil(LwFn *f, SrcLoc loc, bool is_implicit);
LwExist lw_exist_kind(LwFn *f, const Ty *t);
LwVal lw_thick(LwFn *f, LwVal metatype);
bool lw_call_literal_init(LwFn *f, const Ty *type, DclKnown proto, LwVal *args, uint32_t count, LwWant want, LwVal *out);

static bool refuse(LwFn *f, OneWhy why, const char *what) {
    return lw_refuse(f, why, ONE_CAP_CASTS, f->b.loc, "%s", what);
}

/* ---- How a cast is done ---- */

static bool is_reference(LwFn *f, const Ty *t) {
    return ty_is_class(f->cx, t, f->sig) || lw_exist_kind(f, t) == LW_EX_CLASS;
}

static bool is_thick_meta(LwFn *f, const Ty *t, TlPattern pattern) {
    if (!ty_is(t, TY_METATYPE) && !ty_is(t, TY_EXIST_META)) return false;
    return lw_lowered(f, t, pattern)->meta == TY_META_THICK;
}

/* Is the type written out, and not a parameter that stands for one? */
static bool is_written_out(const Ty *t) { return ty_is(t, TY_NOMINAL) || ty_is(t, TY_EXIST); }

static bool as_object(LwFn *f, const Ty *from, const Ty *to, bool bridges) {
    if (bridges) return false;
    if (is_reference(f, from) && is_reference(f, to)) return true;
    if (is_thick_meta(f, from, tl_opaque()) && is_thick_meta(f, to, tl_exact())) return true;
    /* Concrete non-class metatypes (e.g. S.Type -> AnyObject) box through swift_dynamicCast rather than
     * swift_dynamicCastMetatypeToObjectConditional, and concrete metatypes to concrete classes always fail. */
    return is_thick_meta(f, from, tl_exact()) && is_written_out(to) && is_reference(f, to) &&
           (!ty_is(to, TY_NOMINAL) || (ty_is(from, TY_METATYPE) && ty_is(from->as.inner, TY_PARAM)));
}

/* What the runtime writes is abstracted as for a T. */
static bool adapted(LwFn *f, LwVal v, const Ty *formal, TlPattern pattern, LwVal *out) {
    const Ty *wanted = lw_lowered(f, formal, pattern);
    *out = v;
    if (!v.v || v.v->ty == wanted) return true;
    if (ty_is(formal, TY_METATYPE) && wanted->meta == TY_META_THIN) *out = lw_plain(irb_metatype(&f->b, wanted));
    else *out = lw_reabstract(f, v, formal, tl_opaque(), pattern);
    return out->v != NULL;
}

/* ---- The value to cast ---- */

/* Turns an Optional into what it holds. nil goes to `no`, or stops the program when that is NULL. */
static bool open_optional(LwFn *f, LwVal *v, LwJump *no, SrcLoc loc) {
    IrBlock *none;
    IrValue *payload;
    if (!lw_opt_open(f, *v, &none, &payload)) return false;
    IrBlock *some = f->b.block;
    irb_at(&f->b, none);
    if (no) lw_go(f, no, NULL, 0);
    else if (!lw_unexpected_nil(f, loc, false)) return false;
    irb_at(&f->b, some);
    *v = lw_own(f, payload);
    return true;
}

static bool levels_of(LwFn *f, const TtExpr *e, CastLevels *out) {
    return cast_levels(f->cx, e->as.cast.expr->ty, e->as.cast.to, e->kind == TT_E_IS, f->sig, out) ||
           refuse(f, ONE_WHY_UNKNOWN, "it is not known whether a cast takes an Optional as it is");
}

/* One way out for each level that the result has too: nils[i] is reached by a nil under i others. */
static LwJump *nil_exits(LwFn *f, const CastLevels *levels) {
    LwJump *nils = ONE_NEW_N(f->cx->arena, LwJump, levels->kept + 1);
    for (uint32_t i = 0; i < levels->kept; i++) nils[i] = lw_jump_here(f);
    return nils;
}

/* The operand, abstracted as for a T, without its Optionals. `no` NULL: the program stops where the cast fails. */
static bool operand(LwFn *f, const TtExpr *e, const CastLevels *levels, LwJump *no, LwJump *nils, SrcLoc loc, LwVal *v) {
    LwWant want = lw_want(LW_OWNED);
    want.pattern = tl_opaque();
    if (!lw_expr(f, e, want, v)) return false;
    for (uint32_t i = 0; i < levels->extra; i++)
        if (!open_optional(f, v, no, loc)) return false;
    for (uint32_t i = 0; i < levels->kept; i++)
        if (!open_optional(f, v, &nils[i], loc)) return false;
    return true;
}

/* The value in memory that the runtime may take it from. */
static IrValue *in_memory(LwFn *f, LwVal v, const Ty *from) {
    if (v.v && v.v->is_addr && v.cleanup.index) { lw_cleanup_off(f, v.cleanup); return v.v; }
    IrValue *memory = lw_temp(f, v.v ? v.v->ty : tl_lower(f->cx, from, tl_opaque()));
    lw_put(f, v, memory);
    return memory;
}

/* ---- Collections ---- */

/* The function of the library that casts from one Array to another, and so on. NULL: these are no such types. */
static const Dcl *collection_cast(LwFn *f, const Ty *from, const Ty *to, bool force, const Substs **subs) {
    static const DclKnown rows[][3] = {
        {DCL_K_ARRAY, DCL_K_ARRAY_FORCE_CAST, DCL_K_ARRAY_TRY_CAST},
        {DCL_K_DICTIONARY, DCL_K_DICT_FORCE_CAST, DCL_K_DICT_TRY_CAST},
        {DCL_K_SET, DCL_K_SET_FORCE_CAST, DCL_K_SET_TRY_CAST},
    };
    if (!ty_is(from, TY_NOMINAL) || !ty_is(to, TY_NOMINAL) || ty_decl(from) != ty_decl(to)) return NULL;
    for (size_t i = 0; i < sizeof rows / sizeof *rows; i++) {
        if (!dcl_is_known(f->cx, ty_decl(from), rows[i][0])) continue;
        const Dcl *func = dcl_known(f->cx, rows[i][force ? 1 : 2]);
        const uint32_t n = from->as.nominal.arg_count;
        const Ty *types[4];
        const GenSig *sig;
        if (!func || n > 2 || !dcl_sig(f->cx, func, &sig) || !sig || sig->param_count != 2 * n) return NULL;
        for (uint32_t k = 0; k < n; k++) {
            types[k] = from->as.nominal.args[k];
            types[n + k] = to->as.nominal.args[k];
        }
        *subs = ty_substs(f->cx, sig, types, f->sig);
        return *subs ? func : NULL;
    }
    return NULL;
}

static bool call_collection_cast(LwFn *f, const TtExpr *e, const Dcl *func, const Substs *subs, LwWant want, LwVal *out) {
    LwVal v;
    return lw_expr(f, e->as.cast.expr, lw_want(LW_BORROWED), &v) && lw_call_decl(f, func, subs, &v, 1, want, out);
}

/* ---- Optionals around the result ---- */

/* The Optionals of the result, the outermost first. */
typedef struct Layers {
    uint32_t count;
    const Ty **lowered;
    TlPattern inside;            /* of the value in the last one */
} Layers;

static Layers layers_of(LwFn *f, const Ty *type, uint32_t count, TlPattern pattern) {
    Layers l = {.count = count, .lowered = ONE_NEW_N(f->cx->arena, const Ty *, count + 1), .inside = lw_pattern_here(f, pattern)};
    for (uint32_t i = 0; i < count; i++) {
        l.lowered[i] = lw_lowered(f, type, l.inside);
        l.inside = tl_wrapped(f->cx, l.inside);
        type = ty_wrapped(f->cx, type);
    }
    return l;
}

/* `v` is inside `levels` Optionals; puts them around it. */
static bool wrap(LwFn *f, const Layers *l, uint32_t levels, IrValue *into, LwVal *v) {
    while (levels--)
        if (!lw_opt_some(f, l->lowered[levels], *v, levels ? NULL : into, v)) return false;
    return true;
}

/* Fills the block `from` with a nil under `under` other Optionals and gives that to `m`. */
static bool give_nil(LwFn *f, const Layers *l, uint32_t under, const LwJump *from, LwWant made, LwMerge *m) {
    LwVal v = lw_plain(NULL);
    irb_at(&f->b, from->used ? from->block : NULL);
    LwScope scope = lw_scope(f);
    if (made.use != LW_IGNORE && !(lw_opt_none(f, l->lowered[under], under ? NULL : made.into, &v) && wrap(f, l, under, made.into, &v)))
        return false;
    lw_merge_give(f, m, v);
    lw_end_scope(f, scope);
    return true;
}

/* ---- as! ---- */

/* Consumes `v`, whose functions and metatypes are abstracted as for a T. */
bool lw_cast_value(LwFn *f, LwVal v, const Ty *from, const Ty *to, bool bridges, TlPattern pattern, LwVal *out) {
    const IrAttrs at = {.ty = from, .ty2 = to};
    if (as_object(f, from, to, bridges)) {
        IrValue *operand = lw_forward(f, lw_thick(f, v));
        return adapted(f, lw_own(f, irb_inst(&f->b, IR_UNCONDITIONAL_CAST_REF_OP, &operand, 1, &at, NULL, 0)->results[0]),
                       to, pattern, out);
    }
    IrValue *both[2] = {in_memory(f, v, from), lw_temp(f, tl_lower(f->cx, to, tl_opaque()))};
    irb_inst(&f->b, IR_UNCONDITIONAL_CAST_OP, both, 2, &at, NULL, 0);
    return adapted(f, lw_own(f, both[1]), to, pattern, out);
}

/* ---- as? and is ---- */

/* Goes on where the cast worked, with the new value; else to `no`, where nothing of the old one is left. */
static bool test_object(LwFn *f, LwVal v, const Ty *from, const Ty *to, LwJump *no, LwVal *out) {
    const bool reachable = irb_reachable(&f->b);
    IrValue *operand = lw_forward(f, lw_thick(f, v));
    IrBlock *yes = irb_block(&f->b), *other = irb_block(&f->b);
    const IrOwn own = is_reference(f, to) ? IR_OWNED : IR_NONE;
    IrValue *made = irb_param(&f->b, yes, tl_lower(f->cx, to, tl_exact()), false, own);
    IrValue *left = irb_param(&f->b, other, operand->ty, false, operand->own);
    IrSucc succs[2] = {{yes, 1, 0}, {other, 1, 0}};
    const IrAttrs at = {.ty = from, .ty2 = to, .succs = succs, .succ_count = 2};
    irb_inst(&f->b, IR_CHECKED_CAST_BR_OP, &operand, 1, &at, NULL, 0);
    irb_at(&f->b, reachable ? other : NULL);
    irb_destroy(&f->b, left);
    lw_go(f, no, NULL, 0);
    irb_at(&f->b, reachable ? yes : NULL);
    *out = lw_own(f, made);
    return true;
}

static bool test_memory(LwFn *f, LwVal v, const Ty *from, const Ty *to, LwJump *no, LwVal *out) {
    const bool reachable = irb_reachable(&f->b);
    IrValue *both[2] = {in_memory(f, v, from), lw_temp(f, tl_lower(f->cx, to, tl_opaque()))};
    IrBlock *yes = irb_block(&f->b), *other = irb_block(&f->b);
    IrSucc succs[2] = {{yes, 2, 0}, {other, 2, 0}};
    const IrAttrs at = {.ty = from, .ty2 = to, .number = IR_CAST_TAKE_ALWAYS, .succs = succs, .succ_count = 2};
    irb_inst(&f->b, IR_CHECKED_CAST_ADDR_BR_OP, both, 2, &at, NULL, 0);
    irb_at(&f->b, reachable ? other : NULL);
    lw_go(f, no, NULL, 0);
    irb_at(&f->b, reachable ? yes : NULL);
    *out = lw_own(f, both[1]);
    return true;
}

static bool test_collection(LwFn *f, LwVal v, const Dcl *func, const Substs *subs, LwJump *no, LwVal *out) {
    return lw_call_decl(f, func, subs, &v, 1, lw_want(LW_OWNED), out) && open_optional(f, out, no, f->b.loc);
}

static bool test(LwFn *f, LwVal v, const Ty *from, const Ty *to, bool bridges, LwJump *no, LwVal *out) {
    const Substs *subs;
    const Dcl *func = collection_cast(f, from, to, false, &subs);
    if (func) return test_collection(f, v, func, subs, no, out);
    return as_object(f, from, to, bridges) ? test_object(f, v, from, to, no, out) : test_memory(f, v, from, to, no, out);
}

/* ---- The nodes ---- */

static bool force(LwFn *f, LwVal v, const Ty *from, const Ty *to, bool bridges, TlPattern pattern, LwVal *out) {
    const Substs *subs;
    const Dcl *func = collection_cast(f, from, to, true, &subs);
    if (!func) return lw_cast_value(f, v, from, to, bridges, pattern, out);
    LwWant want = lw_want(LW_OWNED);
    want.pattern = pattern;
    return lw_call_decl(f, func, subs, &v, 1, want, out);
}

bool lw_expr_as_force(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const Ty *to = e->as.cast.to;
    const Substs *subs;
    const Dcl *func = collection_cast(f, e->as.cast.expr->ty, to, true, &subs);
    if (func) return call_collection_cast(f, e, func, subs, want, out);
    CastLevels levels;
    LwVal v;
    if (!levels_of(f, e, &levels)) return false;
    if (!levels.kept) {
        return operand(f, e->as.cast.expr, &levels, NULL, NULL, e->loc, &v) &&
               force(f, v, levels.from, levels.to, e->as.cast.bridges, want.pattern, out);
    }
    const Layers l = layers_of(f, to, levels.kept, want.pattern);
    LwMerge *m = lw_merge(f, l.lowered[0], want);
    if (!m) return false;
    const LwWant made = lw_merge_want(m, want.pattern);
    LwJump *nils = nil_exits(f, &levels);
    LwScope scope = lw_scope(f);
    if (!operand(f, e->as.cast.expr, &levels, NULL, nils, e->loc, &v) ||
        !force(f, v, levels.from, levels.to, e->as.cast.bridges, l.inside, &v)) return false;
    if (made.use != LW_IGNORE && !wrap(f, &l, levels.kept, made.into, &v)) return false;
    lw_merge_give(f, m, v);
    lw_end_scope(f, scope);
    for (uint32_t i = 0; i < levels.kept; i++)
        if (!give_nil(f, &l, i, &nils[i], made, m)) return false;
    *out = lw_merge_end(f, m);
    return true;
}

bool lw_cast_opt(LwFn *f, const TtExpr *value, const CastLevels *levels, bool bridges, const Ty *type, SrcLoc loc, LwWant want,
                 LwVal *out) {
    LwVal v;
    const uint32_t around = levels->kept + 1;
    const Layers l = layers_of(f, type, around, want.pattern);
    LwMerge *m = lw_merge(f, l.lowered[0], want);
    if (!m) return false;
    const LwWant made = lw_merge_want(m, want.pattern);
    LwJump no = lw_jump_here(f), *nils = nil_exits(f, levels);
    LwScope scope = lw_scope(f);
    if (!operand(f, value, levels, &no, nils, loc, &v) || !test(f, v, levels->from, levels->to, bridges, &no, &v)) return false;
    if (made.use != LW_IGNORE && !(adapted(f, v, levels->to, l.inside, &v) && wrap(f, &l, around, made.into, &v))) return false;
    lw_merge_give(f, m, v);
    lw_end_scope(f, scope);
    if (!give_nil(f, &l, 0, &no, made, m)) return false;
    for (uint32_t i = 0; i < levels->kept; i++)
        if (!give_nil(f, &l, i + 1, &nils[i], made, m)) return false;
    *out = lw_merge_end(f, m);
    return true;
}

bool lw_expr_as_opt(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const Ty *to = e->as.cast.to;
    const Substs *subs;
    if (ty_wrapped(f->cx, e->ty) != to) return refuse(f, ONE_WHY_BUG, "`as?` gives something else than an Optional of its type");
    const Dcl *func = collection_cast(f, e->as.cast.expr->ty, to, false, &subs);
    if (func) return call_collection_cast(f, e, func, subs, want, out);
    CastLevels levels;
    return levels_of(f, e, &levels) && lw_cast_opt(f, e->as.cast.expr, &levels, e->as.cast.bridges, e->ty, e->loc, want, out);
}

static void answer(LwFn *f, LwJump *end, bool yes) {
    IrValue *flag = irb_int(&f->b, ty_builtin(f->cx, "Int1"), yes ? -1 : 0);
    lw_go(f, end, &flag, 1);
}

IrValue *lw_cast_test(LwFn *f, const TtExpr *value, const CastLevels *levels, bool bridges, SrcLoc loc) {
    LwJump end = lw_jump_here(f), no = lw_jump_here(f), *nils = nil_exits(f, levels);
    IrValue *flag = irb_param(&f->b, end.block, ty_builtin(f->cx, "Int1"), false, IR_NONE);
    LwScope scope = lw_scope(f);
    LwVal v;
    if (!operand(f, value, levels, &no, nils, loc, &v) || !test(f, v, levels->from, levels->to, bridges, &no, &v)) return NULL;
    answer(f, &end, true);
    lw_end_scope(f, scope);
    irb_at(&f->b, no.used ? no.block : NULL);
    answer(f, &end, false);
    for (uint32_t i = 0; i < levels->kept; i++) {       /* a nil that the type has too */
        irb_at(&f->b, nils[i].used ? nils[i].block : NULL);
        answer(f, &end, true);
    }
    irb_at(&f->b, end.used ? end.block : NULL);
    return flag;
}

bool lw_expr_is(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    CastLevels levels;
    if (!levels_of(f, e, &levels)) return false;
    IrValue *flag = lw_cast_test(f, e->as.cast.expr, &levels, e->as.cast.bridges, e->loc);
    if (!flag) return false;
    LwVal arg = lw_plain(flag);
    return lw_call_literal_init(f, e->ty, DCL_K_BUILTIN_BOOL, &arg, 1, want, out);
}
