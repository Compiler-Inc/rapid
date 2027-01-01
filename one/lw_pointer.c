/*
 * lw_pointer.c: what C calls a pointer: `&x`, arrays, strings and other pointers as arguments.
 *
 * All pointer types are structs around one Builtin.RawPointer, and the library functions that convert between them are
 * transparent: stock leaves no call of them behind. So nothing is called here but what has work to do, the functions for
 * arrays and strings. These also give an owner of the memory, which lives until the call is over.
 */
#include "lw_foreign.h"

static const Dcl *raw_field(LwFn *f, const Ty *pointer) {
    DclList fields;
    const Dcl *d = ty_decl(pointer);
    if (d && d->kind == DCL_STRUCT && dcl_fields(f->cx, d, &fields) && fields.count == 1) return fields.items[0];
    fr_refuse(f, UNKNOWN, "it is not known what a pointer type consists of");
    return NULL;
}

LwVal lw_pointer_from_raw(LwFn *f, IrValue *raw, const Ty *pointer) {
    return raw_field(f, pointer) ? lw_plain(irb_struct(&f->b, pointer, &raw, 1)) : lw_plain(NULL);
}

LwVal lw_raw_of_pointer(LwFn *f, LwVal pointer) {
    IrValue *p = lw_borrowed(f, pointer);
    const Dcl *field = p ? raw_field(f, p->ty) : NULL;
    return lw_plain(field ? irb_field(&f->b, p, field) : NULL);
}

/* ---- Pointer owner lifetime frames ----
 * A C-pointer conversion inside an inner branch/conversion scope (such as Optional mapping or optional chaining)
 * must NOT destroy its backing owner before jumping to the merge block; the enclosing scope registers it instead. */

typedef struct LwPtrKeep {
    struct LwPtrKeep *prev;
    LwFn *f;
    ONE_VEC(IrValue *) owners;
} LwPtrKeep;

void lw_ptr_keep_push(LwFn *f, LwPtrKeep *frame);
void lw_ptr_keep_pop(LwFn *f, LwPtrKeep *frame);
bool lw_ptr_keep_active(LwFn *f);
void lw_ptr_owner_keep(LwFn *f, IrValue *owner);

static _Thread_local LwPtrKeep *ptr_keep_top;

void lw_ptr_keep_push(LwFn *f, LwPtrKeep *frame) {
    frame->prev = ptr_keep_top;
    frame->f = f;
    frame->owners.items = NULL;
    frame->owners.count = 0;
    frame->owners.cap = 0;
    ptr_keep_top = frame;
}

void lw_ptr_keep_pop(LwFn *f, LwPtrKeep *frame) {
    (void)f;
    if (ptr_keep_top == frame) ptr_keep_top = frame->prev;
    frame->prev = NULL;
}

bool lw_ptr_keep_active(LwFn *f) {
    return ptr_keep_top && ptr_keep_top->f == f;
}

void lw_ptr_owner_keep(LwFn *f, IrValue *owner) {
    if (!owner || owner->own == IR_NONE) return;
    if (ptr_keep_top && ptr_keep_top->f == f && owner->own == IR_OWNED && !owner->is_addr) {
        *ONE_PUSH(f->cx->arena, &ptr_keep_top->owners) = owner;
        return;
    }
    (void)lw_own(f, owner);
}

/* ---- Arrays and strings ---- */

/* The library gives (owner, pointer). The pointer is good as long as the owner lives: until the enclosing call ends. */
static bool owned_memory(LwFn *f, DclKnown which, const Ty *const *types, LwVal arg, LwVal *out) {
    const Dcl *func = dcl_known(f->cx, which);
    const GenSig *sig;
    if (!func || !dcl_sig(f->cx, func, &sig)) return fr_refuse(f, UNKNOWN, "a pointer conversion is not there");
    const Substs *subs = ty_substs(f->cx, sig, types, f->sig);
    if (!subs) return fr_refuse(f, UNKNOWN, "a pointer conversion does not fit its types");
    LwVal pair;
    if (!lw_call_decl(f, func, subs, &arg, 1, lw_want(LW_OWNED), &pair)) return false;
    if (!pair.v || pair.v->is_addr || !ty_is(pair.v->ty, TY_TUPLE)) {
        return fr_refuse(f, UNKNOWN, "a pointer conversion gives no owner and pointer");
    }
    uint32_t count = 0;
    IrValue *const *parts = irb_destructure(&f->b, lw_forward(f, pair), &count);
    if (count != 2) return fr_refuse(f, UNKNOWN, "a pointer conversion gives no owner and pointer");
    IrValue *owner = parts[0];
    lw_ptr_owner_keep(f, owner);
    IrValue *const depends[2] = {parts[1], owner};
    *out = lw_plain(lw_one(f, IR_MARK_DEPENDENCE_OP, depends, 2, (IrAttrs){0}));
    return true;
}

static const Ty *element(const Ty *array) { return array->as.nominal.arg_count == 1 ? array->as.nominal.args[0] : NULL; }

static bool keep_source_if_inner(LwFn *f, LwVal v) {
    if (lw_ptr_keep_active(f) && v.cleanup.index && v.v && !v.v->is_addr && v.v->own == IR_OWNED) {
        lw_cleanup_off(f, v.cleanup);
        lw_ptr_owner_keep(f, v.v);
    }
    return true;
}

bool lw_conv_array_to_ptr(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    const TtExpr *array = e->as.convert.expr;
    if (lw_is_late_pointer(e)) {
        LwPlace *place = lw_late_pointer_place(f, e);
        return place && lw_late_pointer_open(f, e, place, out);
    }
    const Ty *types[2] = {element(array->ty), e->ty};
    LwVal v;
    return lw_expr(f, array, lw_want(LW_BORROWED), &v) && keep_source_if_inner(f, v) &&
           owned_memory(f, DCL_K_CONST_ARRAY_TO_PTR, types, v, out);
}

bool lw_conv_string_to_ptr(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    LwVal v;
    return lw_expr(f, e->as.convert.expr, lw_want(LW_BORROWED), &v) && keep_source_if_inner(f, v) &&
           owned_memory(f, DCL_K_STRING_TO_PTR, &e->ty, v, out);
}

bool lw_conv_ptr_to_ptr(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    LwVal v;
    if (!lw_expr(f, e->as.convert.expr, lw_want(LW_ANY), &v)) return false;
    v = lw_raw_of_pointer(f, v);
    if (!v.v) return false;
    *out = lw_pointer_from_raw(f, v.v, lw_type(f, e->ty));
    return out->v != NULL;
}

/* ---- `&x` ---- */

static LwVal raw_pointer_to(LwFn *f, IrValue *addr, const Ty *pointer) {
    return lw_pointer_from_raw(f, lw_one(f, IR_ADDRESS_TO_POINTER_OP, &addr, 1, (IrAttrs){0}), pointer);
}

/* An object in memory that Objective-C fills without retaining: the variable gets what is there when the call is over. */
typedef struct WriteBack { IrValue *unretained, *variable; } WriteBack;

static void write_back(LwFn *f, void *data, bool on_error) {
    (void)on_error;
    const WriteBack *w = data;
    IrValue *bits = irb_load(&f->b, w->unretained, IR_F_TRIVIAL);
    IrValue *object = irb_cast(&f->b, IR_UNMANAGED_TO_REF_OP, bits, w->variable->ty);
    irb_store(&f->b, irb_copy(&f->b, object), w->variable, IR_F_ASSIGN);
}

LwVal lw_autoreleasing_pointer(LwFn *f, IrValue *variable, const Ty *pointer) {
    const Ty *ty = variable->ty;
    const Ty *object = ty_wrapped(f->cx, ty) ? ty_wrapped(f->cx, ty) : ty;
    if (!lw_class(f, object).single_ref) {
        fr_refuse(f, UNSUPPORTED, "an autoreleasing pointer to something that is no object");
        return lw_plain(NULL);
    }
    const Ty *kept = ty_ref(f->cx, TY_REF_UNMANAGED, ty);
    IrValue *memory = lw_temp(f, kept), *now = irb_load_borrow(&f->b, variable);
    irb_store(&f->b, irb_cast(&f->b, IR_REF_TO_UNMANAGED_OP, now, kept), memory, IR_F_INIT);
    irb_end_borrow(&f->b, now);
    WriteBack *w = ONE_NEW(f->cx->arena, WriteBack);
    *w = (WriteBack){memory, variable};
    lw_push_cleanup(f, write_back, w);
    return raw_pointer_to(f, memory, pointer);
}

/* Below the Optionals that the parameter may put around it. */
static const TtExpr *pointer_conversion(const TtExpr *arg) {
    while (arg && arg->kind == TT_E_CONVERT && arg->as.convert.how == TT_C_WRAP) arg = arg->as.convert.expr;
    return arg && arg->kind == TT_E_CONVERT ? arg : NULL;
}

bool lw_is_late_pointer(const TtExpr *arg) {
    const TtExpr *e = pointer_conversion(arg);
    if (!e || (e->as.convert.how != TT_C_INOUT_TO_PTR && e->as.convert.how != TT_C_ARRAY_TO_PTR)) return false;
    return e->as.convert.expr->kind == TT_E_INOUT;
}

LwPlace *lw_late_pointer_place(LwFn *f, const TtExpr *arg) {
    const TtExpr *e = pointer_conversion(arg);
    if (!one_use(f->cx, ONE_LOWER, ONE_CAP_C_INTEROP, arg->loc)) return NULL;
    return lw_place(f, e->as.convert.expr->as.unary);
}

static bool open_pointer(LwFn *f, const TtExpr *e, LwPlace *place, LwVal *out) {
    const bool to_array = e->as.convert.how == TT_C_ARRAY_TO_PTR;
    const Dcl *kind = ty_decl(e->ty);
    /* Through this pointer nobody writes: a getter is enough, and no setter or observer runs. */
    const bool only_read = !to_array && (dcl_is_known(f->cx, kind, DCL_K_UNSAFE_POINTER) || dcl_is_known(f->cx, kind, DCL_K_UNSAFE_RAW_POINTER));
    IrValue *addr = lw_place_open_at(f, place, only_read ? IR_ACCESS_READ : IR_ACCESS_MODIFY, e->as.convert.expr->loc);
    if (!addr) return false;
    if (to_array) {
        const Ty *types[2] = {element(e->as.convert.expr->ty), e->ty};
        return owned_memory(f, DCL_K_MUTABLE_ARRAY_TO_PTR, types, lw_plain(addr), out);
    }
    const Ty *to = lw_type(f, e->ty);
    bool unretained = dcl_is_known(f->cx, ty_decl(to), DCL_K_AUTORELEASING_POINTER);
    *out = unretained ? lw_autoreleasing_pointer(f, addr, to) : raw_pointer_to(f, addr, to);
    return out->v != NULL;
}

/* The Optionals around the pointer, from the inside out. */
static bool wrap_pointer(LwFn *f, const TtExpr *arg, const TtExpr *inner, LwVal *v) {
    if (arg == inner) return true;
    if (!wrap_pointer(f, arg->as.convert.expr, inner, v)) return false;
    *v = fr_some(f, lw_type(f, arg->ty), *v);
    return v->v != NULL;
}

bool lw_late_pointer_open(LwFn *f, const TtExpr *arg, LwPlace *place, LwVal *out) {
    const TtExpr *e = pointer_conversion(arg);
    return open_pointer(f, e, place, out) && wrap_pointer(f, arg, e, out);
}

bool lw_conv_inout_to_ptr(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    if (!lw_is_late_pointer(e)) return fr_refuse(f, BUG, "what becomes a pointer is no inout argument");
    LwPlace *place = lw_late_pointer_place(f, e);
    return place && lw_late_pointer_open(f, e, place, out);
}
