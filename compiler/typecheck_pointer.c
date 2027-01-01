#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* What a pointer parameter takes besides a value of its own type: the place after '&', the elements
 * of an array, the text of a string, and a pointer that allows more. */

typedef enum PointerKind { NO_POINTER, READING, WRITING, RAW_READING, RAW_WRITING, AUTORELEASING } PointerKind;

/* The kind of `ty`, and in `pointee` what it points to if the type says so. */
static PointerKind pointer_kind(TcContext *ctx, TcType *ty, TcType **pointee) {
    static const char *const names[] = {
        [READING] = "UnsafePointer", [WRITING] = "UnsafeMutablePointer", [RAW_READING] = "UnsafeRawPointer",
        [RAW_WRITING] = "UnsafeMutableRawPointer", [AUTORELEASING] = "AutoreleasingUnsafeMutablePointer"};
    *pointee = NULL;
    if (!ctx->opts.image || ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count)
        return NO_POINTER;
    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
    if (!td->image_id || td->parent || !sv_eq_cstr(td->module, "Swift")) return NO_POINTER;
    for (unsigned k = READING; k <= AUTORELEASING; ++k) {
        if (!sv_eq_cstr(td->name, names[k])) continue;
        if (ty->as.nominal.type_arg_count) *pointee = ty->as.nominal.type_args[0];
        return (PointerKind)k;
    }
    return NO_POINTER;
}

static TcType *plain(TcContext *ctx, TcType *ty) { return tc_unwrap_alias(ctx, tc_resolve(ctx, ty)); }

static TcType *without_optional(TcContext *ctx, TcType *ty, bool *optional) {
    ty = plain(ctx, ty);
    *optional = ty->kind == TC_TY_OPTIONAL;
    return *optional ? plain(ctx, ty->as.inner) : ty;
}

bool tc_is_pointer_parameter(TcContext *ctx, TcType *want) {
    bool optional;
    TcType *pointee;
    return ctx->opts.image && pointer_kind(ctx, without_optional(ctx, want, &optional), &pointee) != NO_POINTER;
}

static bool same(TcContext *ctx, TcType *a, TcType *b) {
    uint32_t mark = tc_trail_mark(ctx);
    if (a && b && tc_unify(ctx, a, b, NULL)) return true;
    tc_trail_rollback(ctx, mark);
    return false;
}

/* What C makes no difference between: integers of one width with and without a sign, and a Bool where one byte is wanted. */
static bool counterpart(TcContext *ctx, TcType *have, TcType *want) {
    static const TcPrimKind of[] = {
        [TC_PRIM_INT] = TC_PRIM_UINT, [TC_PRIM_INT8] = TC_PRIM_UINT8, [TC_PRIM_INT16] = TC_PRIM_UINT16,
        [TC_PRIM_INT32] = TC_PRIM_UINT32, [TC_PRIM_INT64] = TC_PRIM_UINT64};
    have = plain(ctx, have), want = plain(ctx, want);
    if (have->kind != TC_TY_PRIM || want->kind != TC_TY_PRIM) return false;
    const TcPrimKind a = have->as.prim, b = want->as.prim;
    if (a == TC_PRIM_BOOL) return b == TC_PRIM_INT8 || b == TC_PRIM_UINT8;
    return (a >= TC_PRIM_INT && a <= TC_PRIM_INT64 && of[a] == b) || (b >= TC_PRIM_INT && b <= TC_PRIM_INT64 && of[b] == a);
}

static bool points_to(TcContext *ctx, TcType *have, TcType *want, bool to_c) {
    return same(ctx, have, want) || (to_c && counterpart(ctx, have, want));
}

static bool from_place(TcContext *ctx, TcType *place, PointerKind to, TcType *pointee, bool to_c) {
    bool raw = to == RAW_READING || to == RAW_WRITING;
    if (place->kind == TC_TY_ARRAY && to != AUTORELEASING && (raw || points_to(ctx, place->as.inner, pointee, to_c))) return true;
    return raw || points_to(ctx, place, pointee, to_c && to != AUTORELEASING);
}

static bool from_text(TcContext *ctx, PointerKind to, TcType *pointee) {
    if (to == RAW_READING) return true;
    TcType *unit = plain(ctx, pointee);
    return unit->kind == TC_TY_PRIM && (unit->as.prim == TC_PRIM_INT8 || unit->as.prim == TC_PRIM_UINT8);
}

static bool from_pointer(TcContext *ctx, PointerKind from, TcType *have, PointerKind to, TcType *pointee, bool to_c) {
    /* The bytes behind a raw pointer, for a function of C that wants bytes. */
    if (to_c && (from == RAW_READING ? to == READING : from == RAW_WRITING && (to == READING || to == WRITING)))
        return from_text(ctx, to, pointee);
    if (from == RAW_READING || to == AUTORELEASING) return false;
    if (from == RAW_WRITING) return to == RAW_READING;
    if (from != WRITING && (to == WRITING || to == RAW_WRITING)) return false;
    if ((to == RAW_READING || to == RAW_WRITING) && have) {
        TcType *pt = tc_resolve(ctx, have);
        if (pt->kind == TC_TY_VAR && pt->as.var.id < ctx->tvar_count && !ctx->tvars[pt->as.var.id].pointer_to_raw) {
            tc_trail_push(ctx, pt->as.var.id);
            ctx->tvars[pt->as.var.id].pointer_to_raw = true;
        }
    }
    return to == RAW_READING || to == RAW_WRITING || points_to(ctx, have, pointee, to_c);
}

/* Whether an argument that is not of the type `want` can still be passed. `place` is what stood
 * after '&'. An autoclosure is called later, so it takes nothing that lives only for the call. `to_c`: the
 * call names a function or method of a header. */
bool tc_pointer_argument(TcContext *ctx, TcType *have, TcType *want, bool place, bool autoclosure, bool to_c, int32_t *cost) {
    bool to_optional, from_optional;
    TcType *target = without_optional(ctx, want, &to_optional), *pointee, *own;
    PointerKind to = pointer_kind(ctx, target, &pointee);
    if (to == NO_POINTER) return false;
    /* strdup(s) is unwrapped where the context needs it to be. */
    have = plain(ctx, have);
    if (!place && !to_optional && have->kind == TC_TY_OPTIONAL && have->implicit_unwrap) have = plain(ctx, have->as.inner);
    TcType *source = without_optional(ctx, have, &from_optional);
    /* A text literal is the text of a String here. */
    if (source->kind == TC_TY_VAR && ctx->tvars[source->as.var.id].lit_kind == TC_LIT_STRING && !place && !autoclosure &&
        (to == READING || to == RAW_READING) && from_text(ctx, to, pointee) && tc_unify(ctx, source, tc_mk_string(ctx), NULL))
        source = plain(ctx, source);
    PointerKind from = pointer_kind(ctx, source, &own);
    bool ok;
    if (place) {
        TcType *placed = plain(ctx, have);
        ok = !autoclosure && (from_place(ctx, placed, to, pointee, to_c) ||
                              (placed->kind == TC_TY_OPTIONAL && placed->implicit_unwrap &&
                               from_place(ctx, plain(ctx, placed->as.inner), to, pointee, to_c)));
    }
    else if (from != NO_POINTER) ok = (to_optional || !from_optional) && from_pointer(ctx, from, own, to, pointee, to_c);
    else if (autoclosure || (from_optional && !to_optional) || (to != READING && to != RAW_READING)) ok = false;
    else if (source->kind == TC_TY_ARRAY) ok = to == RAW_READING || points_to(ctx, source->as.inner, pointee, to_c);
    else ok = source->kind == TC_TY_PRIM && source->as.prim == TC_PRIM_STRING && from_text(ctx, to, pointee);
    if (ok && cost) *cost += 1;
    return ok;
}
