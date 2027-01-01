/*
 * lw_collection.c: array and dictionary literals, and the change of a collection to one of other elements.
 *
 * The library makes an array with room for all elements and returns a pointer to the first; the elements are made in
 * place. Until the last one is there, an error on the way destroys the ones made so far and frees the array.
 */
#include "lw.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P21); this line goes when it is there. */
bool lw_call_literal_init(LwFn *f, const Ty *type, DclKnown proto, LwVal *args, uint32_t count, LwWant want, LwVal *out);

static bool refuse(LwFn *f, OneWhy why, const char *what) {
    return lw_refuse(f, why, ONE_CAP_COLLECTIONS, f->b.loc, "%s", what);
}

/* ---- The storage of a literal ---- */

typedef struct NewArray {
    const Ty *elem;              /* formal */
    const Substs *subs;          /* of the generic functions of the library */
    IrValue *array;              /* owned */
    IrValue *first;              /* address of the first element; NULL for no elements */
    LwCleanup unfilled;          /* frees the array without its elements */
} NewArray;

static const Substs *elem_substs(LwFn *f, const Dcl *func, const Ty *const *types, uint32_t count) {
    const GenSig *sig;
    if (!func || !dcl_sig(f->cx, func, &sig) || !sig || sig->param_count != count) return NULL;
    return ty_substs(f->cx, sig, types, f->sig);
}

static void free_unfilled(LwFn *f, void *data, bool on_error) {
    (void)on_error;
    const NewArray *a = data;
    IrFunc *func = lw_func(f, (TlFuncRef){.decl = dcl_known(f->cx, DCL_K_DEALLOC_ARRAY)});
    if (func) irb_apply(&f->b, irb_func_ref(&f->b, func), a->subs, &a->array, 1, 0);
}

static NewArray *new_array(LwFn *f, const Ty *elem, uint32_t count) {
    const Dcl *alloc = dcl_known(f->cx, DCL_K_ALLOC_ARRAY);
    NewArray *a = ONE_NEW(f->cx->arena, NewArray);
    *a = (NewArray){.elem = elem, .subs = elem_substs(f, alloc, &elem, 1)};
    IrFunc *func = a->subs ? lw_func(f, (TlFuncRef){.decl = alloc}) : NULL;
    if (!func || !dcl_known(f->cx, DCL_K_FINALIZE_ARRAY) || !dcl_known(f->cx, DCL_K_DEALLOC_ARRAY)) {
        refuse(f, ONE_WHY_UNKNOWN, "the functions that make an array are not known");
        return NULL;
    }
    IrValue *operands[2] = {irb_int(&f->b, ty_builtin(f->cx, "Word"), count), NULL};
    operands[1] = operands[0];
    operands[0] = irb_func_ref(&f->b, func);
    const IrInst *made = irb_inst(&f->b, IR_APPLY_OP, operands, 2, &(IrAttrs){.subs = a->subs}, NULL, 0);
    if (made->result_count != 2) {
        refuse(f, ONE_WHY_UNKNOWN, "the function that makes an array has other results");
        return NULL;
    }
    a->array = made->results[0];
    if (!count) return a;
    a->first = irb_cast(&f->b, IR_POINTER_TO_ADDRESS_OP, made->results[1], tl_lower(f->cx, elem, tl_opaque()));
    a->unfilled = lw_push_cleanup(f, free_unfilled, a);
    return a;
}

static IrValue *slot(LwFn *f, const NewArray *a, uint32_t i) {
    return i ? irb_index_addr(&f->b, a->first, irb_int(&f->b, ty_builtin(f->cx, "Word"), i)) : a->first;
}

static LwVal finished(LwFn *f, const NewArray *a) {
    if (!a->first) return lw_own(f, a->array);
    lw_cleanup_off(f, a->unfilled);
    IrFunc *func = lw_func(f, (TlFuncRef){.decl = dcl_known(f->cx, DCL_K_FINALIZE_ARRAY)});
    return func ? lw_own(f, irb_apply(&f->b, irb_func_ref(&f->b, func), a->subs, &a->array, 1, 0)) : lw_plain(NULL);
}

/* ---- Literals ---- */

/* `width` items make one element: 1, or 2 as a tuple of key and value. */
static bool fill(LwFn *f, const NewArray *a, const TtExpr *e, uint32_t width) {
    const uint32_t count = e->as.list.count;
    LwCleanup *made = ONE_NEW_N(f->cx->arena, LwCleanup, count + 1);
    IrValue *whole = NULL;
    for (uint32_t i = 0; i < count; i++) {
        const TtExpr *item = e->as.list.items[i];
        if (item->kind == TT_E_PACK_EXPAND || ty_is(item->ty, TY_PACK_EXPANSION)) {
            return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_PACKS, item->loc, "a parameter pack in a collection literal");
        }
        if (i % width == 0) whole = slot(f, a, i / width);
        LwWant want = lw_into(width == 1 ? whole : irb_elem(&f->b, whole, i % width));
        want.pattern = tl_opaque();
        LwVal ignored;
        if (!lw_expr(f, item, want, &ignored)) return false;
        made[i] = lw_push_destroy_addr(f, want.into);
    }
    for (uint32_t i = 0; i < count; i++) lw_cleanup_off(f, made[i]);
    return true;
}

/* What was made only for the elements ends when the array is finished: also in `print(make().n)`, before the call. */
static bool make_array(LwFn *f, const Ty *elem, const TtExpr *e, uint32_t width, LwVal *out) {
    if (!ty_known(elem)) return refuse(f, ONE_WHY_UNKNOWN, "the element type of a collection literal is not known");
    const LwScope scope = lw_scope(f);
    const NewArray *a = new_array(f, elem, e->as.list.count / width);
    if (!a || !fill(f, a, e, width)) return false;
    IrValue *array = lw_forward(f, finished(f, a));
    lw_end_scope(f, scope);
    *out = array ? lw_own(f, array) : lw_plain(NULL);
    return array != NULL;
}

/* What `init(arrayLiteral:)` or `init(dictionaryLiteral:)` of the node takes. */
static const Ty *literal_element(LwFn *f, const TtRef *init) {
    const Ty *type = init->decl ? dcl_type(f->cx, init->decl) : NULL;
    if (!ty_is(type, TY_FUNC) || type->as.func.param_count != 1 || !type->as.func.params[0].variadic) return NULL;
    return ty_subst(f->cx, type->as.func.params[0].type, init->subs, f->sig);
}

/* The arguments of a library collection: Element; Key and Value. NULL: `type` is no such collection. */
static const Ty *const *collection_args(LwFn *f, const Ty *type, DclKnown which, uint32_t count) {
    if (!ty_is(type, TY_NOMINAL) || !dcl_is_known(f->cx, ty_decl(type), which)) return NULL;
    return type->as.nominal.arg_count == count ? type->as.nominal.args : NULL;
}

static bool call_literal_init(LwFn *f, const TtExpr *e, LwVal *list, LwWant want, LwVal *out) {
    const TtRef *init = &e->as.list.init;
    const Ty *type = init->decl ? dcl_type(f->cx, init->decl) : NULL;
    const Ty *res = ty_is(type, TY_FUNC) ? ty_subst(f->cx, type->as.func.result, init->subs, f->sig) : NULL;
    if (res && ty_is_class(f->cx, e->ty, f->sig) && res->kind != TY_SELF && res != e->ty) {
        const Ty *self_meta = ty_metatype_as(f->cx, ty_metatype(f->cx, e->ty), TY_META_THICK);
        const Ty *base_meta = ty_metatype_as(f->cx, ty_metatype(f->cx, res), TY_META_THICK);
        IrValue *meta = irb_metatype(&f->b, self_meta);
        IrValue *up = irb_inst(&f->b, IR_UPCAST_OP, &meta, 1, &(IrAttrs){.ty = base_meta}, NULL, 0)->results[0];
        LwVal args[2] = {*list, lw_plain(up)};
        if (!lw_call_decl(f, init->decl, init->subs, args, 2, lw_want(LW_OWNED), out)) return false;
        IrValue *raw = lw_forward(f, *out);
        IrValue *casted = irb_inst(&f->b, IR_UNCHECKED_REF_CAST_OP, &raw, 1, &(IrAttrs){.ty = lw_type(f, e->ty)}, NULL, 0)->results[0];
        *out = lw_finish(f, lw_own(f, casted), want);
        return true;
    }
    return lw_call_decl(f, init->decl, init->subs, list, 1, want, out);
}

bool lw_expr_array(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtRef *init = &e->as.list.init;
    LwVal array;
    if (!e->as.list.conf || dcl_is_known(f->cx, ty_decl(e->ty), DCL_K_ARRAY)) {
        const Ty *const *args = collection_args(f, e->ty, DCL_K_ARRAY, 1);
        return make_array(f, args ? args[0] : NULL, e, 1, out);
    }
    return make_array(f, literal_element(f, init), e, 1, &array) &&
           call_literal_init(f, e, &array, want, out);
}

bool lw_expr_dict(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtRef *init = &e->as.list.init;
    LwVal pairs;
    if (e->as.list.count % 2) return refuse(f, ONE_WHY_BUG, "a dictionary literal with a key that has no value");
    if (e->as.list.conf) {
        return make_array(f, literal_element(f, init), e, 2, &pairs) &&
               call_literal_init(f, e, &pairs, want, out);
    }
    const Ty *const *args = collection_args(f, e->ty, DCL_K_DICTIONARY, 2);
    if (!args) return refuse(f, ONE_WHY_BUG, "a dictionary literal of another type without its init");
    const TyElem elems[2] = {{.type = args[0]}, {.type = args[1]}};
    return make_array(f, ty_tuple(f->cx, elems, 2), e, 2, &pairs) &&
           lw_call_literal_init(f, e->ty, DCL_K_BY_DICTIONARY, &pairs, 1, want, out);
}

/* ---- [T] to [U] ----
 * The library casts each element at run time. That gives what the conversion of one element would give, unless a function
 * changes its conventions or a number its type. */

static bool more_than_a_cast(LwFn *f) {
    return refuse(f, ONE_WHY_TODO, "a conversion of the elements of a collection that is more than a cast");
}

typedef struct TupleSlot { uint32_t hole, index; } TupleSlot;

static bool cast_does_it(LwFn *f, const TtExpr *inner, const TupleSlot *slot) {
    if (!inner) return true;
    if (inner->kind == TT_E_PLACEHOLDER) return !slot || more_than_a_cast(f);
    if (inner->kind == TT_E_ELEM) {
        const TtExpr *base = inner->as.elem.base;
        if (slot && inner->as.elem.index == slot->index && base && base->kind == TT_E_PLACEHOLDER &&
            base->as.hole == slot->hole) {
            return true;
        }
        return more_than_a_cast(f);
    }
    /* `any C & P` to C: the instance of C is inside. */
    if (inner->kind == TT_E_OPEN) return cast_does_it(f, inner->as.open.value, slot) && cast_does_it(f, inner->as.open.body, NULL);
    if (inner->kind != TT_E_CONVERT) return more_than_a_cast(f);
    switch (inner->as.convert.how) {
    case TT_C_UPCAST: case TT_C_ERASE: case TT_C_EXIST_TO_EXIST: case TT_C_ERASE_META: case TT_C_UPCAST_META:
    case TT_C_WRAP: case TT_C_HASHABLE: case TT_C_META_TO_OBJECT: case TT_C_CF:
    case TT_C_BRIDGE_TO_OBJC: case TT_C_BRIDGE_FROM_OBJC:
        break;
    case TT_C_MAP_OPTIONAL: case TT_C_COLLECTION:
        if (!cast_does_it(f, inner->as.convert.inner, NULL) || !cast_does_it(f, inner->as.convert.inner2, NULL)) return false;
        break;
    case TT_C_TUPLE:
        for (uint32_t i = 0; i < inner->as.convert.elem_count; i++) {
            const TupleSlot next = {.hole = inner->as.convert.hole, .index = i};
            if (!inner->as.convert.elems[i] || !cast_does_it(f, inner->as.convert.elems[i], &next)) return false;
        }
        break;
    default: return more_than_a_cast(f);
    }
    return cast_does_it(f, inner->as.convert.expr, slot);
}

bool lw_conv_collection(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    static const struct { DclKnown type, func; uint32_t args; } rows[] = {
        {DCL_K_ARRAY, DCL_K_ARRAY_FORCE_CAST, 1}, {DCL_K_DICTIONARY, DCL_K_DICT_UPCAST, 2}, {DCL_K_SET, DCL_K_SET_UPCAST, 1},
    };
    const TtExpr *source = e->as.convert.expr;
    if (!cast_does_it(f, e->as.convert.inner, NULL) || !cast_does_it(f, e->as.convert.inner2, NULL)) return false;
    for (size_t i = 0; i < sizeof rows / sizeof *rows; i++) {
        const Ty *const *from = collection_args(f, source->ty, rows[i].type, rows[i].args);
        const Ty *const *to = collection_args(f, e->ty, rows[i].type, rows[i].args);
        if (!from || !to) continue;
        const Ty *types[4];
        for (uint32_t k = 0; k < rows[i].args; k++) { types[k] = from[k]; types[rows[i].args + k] = to[k]; }
        const Dcl *func = dcl_known(f->cx, rows[i].func);
        const Substs *subs = elem_substs(f, func, types, 2 * rows[i].args);
        LwVal v;
        if (!subs) return refuse(f, ONE_WHY_UNKNOWN, "the function that converts a collection is not known");
        return lw_expr(f, source, lw_want(LW_BORROWED), &v) && lw_call_decl(f, func, subs, &v, 1, want, out);
    }
    return refuse(f, ONE_WHY_UNSUPPORTED, "the conversion of a collection that is not of the library");
}
