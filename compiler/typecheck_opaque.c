/* typecheck_opaque.c - the hidden types of `some P` results. */
#include "typecheck_internal.h"
#include <string.h>

/* Whether two types come from the same `some` with the same arguments, or are the same member of what one hides. */
bool tc_same_hidden(const TcContext *ctx, const TcOpaque *a, const TcOpaque *b) {
    if (a == b) return true;
    if (!a || !b || !a->base != !b->base) return false;
    if (a->base) return sv_eq(a->member, b->member) && tc_same_hidden(ctx, a->base->opaque, b->base->opaque);
    if (a->syntax ? a->syntax != b->syntax : !a->library || a->library != b->library || a->index != b->index) return false;
    if (a->arg_count != b->arg_count) return false;
    for (uint32_t i = 0; i < a->arg_count; ++i) {
        if (tc_resolve(ctx, a->args[i]) == tc_resolve(ctx, b->args[i])) continue;
        const uint64_t shape = tc_type_shape(ctx, a->args[i], true, 0);
        if (!shape || shape != tc_type_shape(ctx, b->args[i], true, 0)) return false;
    }
    return true;
}

/* What the declaration is generic over at this point: its parameters, and Self in a protocol. A parameter can be open more
 * than once, where a type inside a generic one is entered from there, and a member of one can be open for its bounds. */
static void note_owner(TcContext *ctx, TcOpaque *opaque) {
    TcType *self = ctx->cur_self_type ? tc_resolve(ctx, ctx->cur_self_type) : NULL;
    if (self && self->kind == TC_TY_METATYPE) self = tc_resolve(ctx, self->as.inner);
    bool in_protocol = self && self->kind == TC_TY_NOMINAL && self->as.nominal.type_def_idx < ctx->typedef_count &&
                       ctx->typedefs[self->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL;
    if (!ctx->active_gen_count && !in_protocol) return;
    opaque->args = ARENA_ALLOC_N(&ctx->arena, TcType *, ctx->active_gen_count + 1u);
    for (uint32_t i = 0; i < ctx->active_gen_count; ++i) {
        TcType *param = tc_mk_gen(ctx, ctx->active_gens[i].name, ctx->active_gens[i].id);
        bool known = tc_gen_place(ctx, param).kind == TC_GEN_MEMBER_PLACE;
        for (uint32_t k = 0; k < i && !known; ++k) known = ctx->active_gens[k].id == ctx->active_gens[i].id;
        if (!known) opaque->args[opaque->arg_count++] = param;
    }
    if (in_protocol)
        opaque->args[opaque->arg_count++] = tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0,
                                                          self->as.nominal.type_def_idx);
}

/* `some` gives one hidden type for each place it is written, so the place is its identity. */
TcType *tc_mk_opaque(TcContext *ctx, TcType *bound, const AstType *syntax) {
    if (bound->kind == TC_TY_ERROR) return bound;
    TcOpaque *opaque = ARENA_ALLOC(&ctx->arena, TcOpaque);
    memset(opaque, 0, sizeof(*opaque));
    opaque->syntax = syntax;
    opaque->place = opaque;
    if (!syntax) {
        opaque->library = ctx->table_member;
        opaque->index = ctx->table_opaques++;
    } else {
        opaque->decl = ctx->typed_decl;
        if (ctx->opts.image) note_owner(ctx, opaque);
    }
    TcType *ty = ARENA_ALLOC(&ctx->arena, TcType);
    *ty = *bound;
    ty->opaque = opaque;
    ty->closed = false;
    ty->shape = 0;
    return ty;
}

/* Replace nested `some P` results inside a function's return type (e.g. `Box<some P>`) with fresh type variables
 * so checking the returned expression infers their underlying types instead of binding generic parameters to `some P`. */
static TcType *open_return_rec(TcContext *ctx, TcType *ty, TcOpaqueHole *holes, uint32_t *count, uint32_t max, uint32_t depth) {
    if (!ty || depth > 16u) return ty;
    ty = tc_resolve(ctx, ty);
    if (depth > 0 && ty->opaque && !ty->opaque->base) {
        if (*count >= max) return ty;
        TcType *var = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        TcType *bound = ARENA_ALLOC(&ctx->arena, TcType);
        *bound = *ty;
        bound->opaque = NULL;
        bound->shape = 0;
        holes[(*count)++] = (TcOpaqueHole){var, bound};
        return var;
    }
    switch (ty->kind) {
        case TC_TY_NOMINAL: {
            uint32_t n = ty->as.nominal.type_arg_count;
            if (!n) return ty;
            TcType **args = NULL;
            bool changed = false;
            for (uint32_t i = 0; i < n; ++i) {
                TcType *orig = ty->as.nominal.type_args[i];
                TcType *next = open_return_rec(ctx, orig, holes, count, max, depth + 1u);
                if (next != orig && !changed) {
                    args = ARENA_ALLOC_N(&ctx->arena, TcType *, n);
                    for (uint32_t j = 0; j < n; ++j) args[j] = ty->as.nominal.type_args[j];
                    changed = true;
                }
                if (changed) args[i] = next;
            }
            return changed ? tc_mk_nominal(ctx, ty->as.nominal.module, ty->as.nominal.name, args, n,
                                           ty->as.nominal.type_def_idx) : ty;
        }
        case TC_TY_OPTIONAL:
            /* Keep `(some P)?` intact at the top level so ternary/nil checks preserve its bound. */
            if (depth == 0 && tc_resolve(ctx, ty->as.inner)->opaque) return ty;
            /* fall through */
        case TC_TY_ARRAY:
        case TC_TY_SET:
        case TC_TY_METATYPE: {
            TcType *next = open_return_rec(ctx, ty->as.inner, holes, count, max, depth + 1u);
            if (next == ty->as.inner) return ty;
            TcType *made = ARENA_ALLOC(&ctx->arena, TcType);
            *made = *ty;
            made->as.inner = next;
            made->shape = 0;
            return made;
        }
        case TC_TY_DICT: {
            TcType *k = open_return_rec(ctx, ty->as.dict.key, holes, count, max, depth + 1u);
            TcType *v = open_return_rec(ctx, ty->as.dict.val, holes, count, max, depth + 1u);
            if (k == ty->as.dict.key && v == ty->as.dict.val) return ty;
            TcType *made = ARENA_ALLOC(&ctx->arena, TcType);
            *made = *ty;
            made->as.dict.key = k;
            made->as.dict.val = v;
            made->shape = 0;
            return made;
        }
        case TC_TY_TUPLE: {
            uint32_t n = ty->as.tuple.count;
            if (!n) return ty;
            TcTupleElem *elems = NULL;
            bool changed = false;
            for (uint32_t i = 0; i < n; ++i) {
                TcType *orig = ty->as.tuple.elems[i].type;
                TcType *next = open_return_rec(ctx, orig, holes, count, max, depth + 1u);
                if (next != orig && !changed) {
                    elems = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, n);
                    memcpy(elems, ty->as.tuple.elems, n * sizeof(*elems));
                    changed = true;
                }
                if (changed) elems[i].type = next;
            }
            if (!changed) return ty;
            TcType *made = ARENA_ALLOC(&ctx->arena, TcType);
            *made = *ty;
            made->as.tuple.elems = elems;
            made->shape = 0;
            return made;
        }
        case TC_TY_FUNC: {
            TcType *next = open_return_rec(ctx, ty->as.func.ret, holes, count, max, depth + 1u);
            if (next == ty->as.func.ret) return ty;
            TcType *made = ARENA_ALLOC(&ctx->arena, TcType);
            *made = *ty;
            made->as.func.ret = next;
            made->shape = 0;
            return made;
        }
        default:
            return ty;
    }
}

TcType *tc_open_return_opaque(TcContext *ctx, TcType *ret, TcOpaqueHole *holes, uint32_t *count, uint32_t max) {
    *count = 0;
    if (!ret || ret->opaque) return ret;
    return open_return_rec(ctx, ret, holes, count, max, 0);
}

bool tc_check_return_opaque_holes(TcContext *ctx, const TcOpaqueHole *holes, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        TcType *resolved = tc_resolve(ctx, holes[i].var);
        if (resolved->kind == TC_TY_VAR || resolved->kind == TC_TY_ERROR) continue;
        if (!tc_assignable(ctx, resolved, holes[i].bound, NULL)) return false;
    }
    return true;
}

static uint64_t opaque_args_hash(TcType *const *args, uint32_t count) {
    uint64_t h = 0x9e3779b97f4a7c15ull ^ count;
    for (uint32_t i = 0; i < count; ++i) {
        h ^= (uint64_t)(uintptr_t)args[i] + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    }
    return h;
}

/* The hidden type for other arguments of the declaration. Equal pointer tuples are shared
 * via TcIndexes so speculative substitutions never allocate duplicate TcOpaque/TcType nodes. */
const TcOpaque *tc_subst_opaque(TcContext *ctx, const TcOpaque *opaque, const TcSubst *s, uint32_t depth) {
    if (opaque->base) {
        TcType *base = tc_subst(ctx, (TcType *)(uintptr_t)opaque->base, s, depth + 1u);
        if (base == opaque->base) return opaque;
        const TcOpaque *found = tc_opaque_base_find(ctx, base, opaque->member);
        if (found) return found;
        TcOpaque *made = ARENA_ALLOC(&ctx->arena, TcOpaque);
        *made = *opaque;
        made->base = base;
        made->others = NULL;
        made->others_count = 0;
        made->others_cap = 0;
        made->others_ht = NULL;
        tc_opaque_base_insert(ctx, made);
        return made;
    }
    if (!opaque->arg_count) return opaque;
    TcType *few[8];
    TcScratchMark sm = {0};
    bool on_scratch = opaque->arg_count > 8u;
    if (on_scratch) sm = tc_scratch_mark(ctx);
    TcType **args = on_scratch ? TC_SCRATCH_N(ctx, TcType *, opaque->arg_count) : few;
    bool same = true;
    for (uint32_t i = 0; i < opaque->arg_count; ++i) {
        args[i] = tc_resolve(ctx, tc_subst(ctx, opaque->args[i], s, depth + 1u));
        same &= args[i] == opaque->args[i];
    }
    if (same) {
        if (on_scratch) tc_scratch_release(ctx, sm);
        return opaque;
    }
    uint64_t h = opaque_args_hash(args, opaque->arg_count);
    const TcOpaque *found = tc_opaque_args_find(ctx, opaque->place, args, opaque->arg_count, h);
    if (found) {
        if (on_scratch) tc_scratch_release(ctx, sm);
        return found;
    }
    TcType **kept = ARENA_ALLOC_N(&ctx->arena, TcType *, opaque->arg_count);
    memcpy(kept, args, opaque->arg_count * sizeof(*kept));
    if (on_scratch) tc_scratch_release(ctx, sm);
    TcOpaque *made = ARENA_ALLOC(&ctx->arena, TcOpaque);
    *made = *opaque;
    made->args = kept;
    made->others = NULL;
    made->args_hash = h;
    made->others_count = 0;
    made->others_cap = 0;
    made->others_ht = NULL;
    tc_opaque_args_insert(ctx, made);
    return made;
}
