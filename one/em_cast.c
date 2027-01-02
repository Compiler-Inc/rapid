/*
 * em_cast.c: casts, checked at run time or free of code, and weak, unowned and unmanaged storage.
 */
#include "em_regalloc.h"
#include "em_value.h"
#include "sym_rt.h"

/* ---- The same bits as another type ---- */

static bool same_bits(EmFn *e, const IrInst *i) {
    const IrValue *from = i->operands[0], *to = i->results[0];
    if (ev_size(e, from) < ev_size(e, to)) {
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_CASTS, i, "a cast gives more bytes than it takes");
    }
    if (ev_size(e, to)) ev_value_from(e, to, em_home(e, from));
    return em_ok(e);
}

static bool same_address(EmFn *e, const IrInst *i) {
    em_get_addr(e, 9, i->operands[0]);
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_upcast(EmFn *e, const IrInst *i) { return same_bits(e, i); }
bool em_op_unchecked_ref_cast(EmFn *e, const IrInst *i) { return same_bits(e, i); }
bool em_op_unchecked_trivial_bit_cast(EmFn *e, const IrInst *i) { return same_bits(e, i); }
bool em_op_ref_to_raw_pointer(EmFn *e, const IrInst *i) {
    int reg = em_reg_of(e, i->operands[0]);
    if (!reg) return same_bits(e, i);
    em_put(e, reg, i->results[0]);
    return em_ok(e);
}
bool em_op_raw_pointer_to_ref(EmFn *e, const IrInst *i) { return same_bits(e, i); }
bool em_op_unmanaged_to_ref(EmFn *e, const IrInst *i) { return same_bits(e, i); }
bool em_op_ref_to_unmanaged(EmFn *e, const IrInst *i) { return same_bits(e, i); }
bool em_op_objc_metatype_to_object(EmFn *e, const IrInst *i) { return same_bits(e, i); }
bool em_op_unchecked_addr_cast(EmFn *e, const IrInst *i) { return same_address(e, i); }
bool em_op_address_to_pointer(EmFn *e, const IrInst *i) { return same_address(e, i); }
bool em_op_pointer_to_address(EmFn *e, const IrInst *i) {
    const IrValue *from = i->operands[0], *to = i->results[0];
    if (em_addr_is_dead_after_fold(e, to)) return em_ok(e);
    if (ev_size(e, from) == 8 && ev_size(e, to) == 8) {
        int sr = em_reg_of(e, from);
        if (sr) {
            em_put(e, sr, to);
            return em_ok(e);
        }
        int dr = em_reg_of(e, to);
        if (dr) {
            em_get(e, dr, from);
            return em_ok(e);
        }
    }
    return same_bits(e, i);
}

/* The bits of the table in a Builtin.ImplicitActor that say where the actor comes from; an ordinary `any Actor` has none. */
#define IMPLICIT_ACTOR_FLAGS (UINT64_C(3) << 60)

bool em_op_unchecked_value_cast(EmFn *e, const IrInst *i) {
    if (ev_size(e, i->operands[0]) != ev_size(e, i->results[0])) {
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_CASTS, i, "a cast of a value changes its size");
    }
    const Ty *actor = ty_builtin(e->cx, "ImplicitActor");
    if (i->operands[0]->ty != actor || i->results[0]->ty == actor) return same_bits(e, i);
    EmMem from = em_home(e, i->operands[0]), to = em_home(e, i->results[0]);
    em_load(e, 9, from, 8);
    em_load(e, 10, em_at(from, 8), 8);
    em_const(e, 11, ~IMPLICIT_ACTOR_FLAGS);
    em_word(e, 0x8A000000u | 11u << 16 | 10u << 5 | 10u);                    /* and x10, x10, x11 */
    em_store(e, 9, to, 8);
    em_store(e, 10, em_at(to, 8), 8);
    return em_ok(e);
}
/* The value itself does not change: em_op_destroy_value looks for this instruction. */
bool em_op_drop_deinit(EmFn *e, const IrInst *i) { return same_bits(e, i); }

/* ---- Metatypes as Swift and Objective-C hold them ---- */

static bool convert_metatype(EmFn *e, const IrInst *i, const char *function) {
    em_load(e, 0, em_home(e, i->operands[0]), 8);
    em_runtime(e, function);
    em_store(e, 0, em_home(e, i->results[0]), 8);
    return em_ok(e);
}

bool em_op_thick_to_objc_metatype(EmFn *e, const IrInst *i) {
    if (!ev_size(e, i->operands[0])) {
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_CASTS, i, "a metatype without bits becomes an object");
    }
    return convert_metatype(e, i, "swift_getObjCClassFromMetadata");
}
bool em_op_objc_to_thick_metatype(EmFn *e, const IrInst *i) {
    return convert_metatype(e, i, "swift_getObjCClassMetadata");
}

/* ---- Checked casts ----
 * One function of the runtime does them all. It takes both sides in memory and the formal types. */

enum { CAST_MUST = 1, CAST_TAKE = 2, CAST_DESTROY_ON_FAILURE = 4 };

static bool has_formal_bits(EmFn *e, const IrInst *i, const Ty *lowered, const Ty *formal) {
    return ev_is_generic_form(e, lowered, formal) ||
           em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_CASTS, i, "cast of a value that generic code would hold differently");
}

/* w0: whether it worked. Places with a base that calls destroy have to be pinned. */
static bool dynamic_cast(EmFn *e, const IrInst *i, EmMem to, EmMem from, const Ty *type, uint32_t flags) {
    int held = em_hold(e);
    if (held < 0 || !em_metadata(e, held, type) || !em_metadata(e, 3, i->at.ty2)) return false;
    ev_move(e, 2, held);
    em_const(e, 4, flags);
    em_lea(e, 0, to);
    em_lea(e, 1, from);
    em_runtime(e, "swift_dynamicCast");
    return true;
}

static bool cast_addresses(EmFn *e, const IrInst *i, uint32_t flags) {
    if (!has_formal_bits(e, i, i->operands[0]->ty, i->at.ty) || !has_formal_bits(e, i, i->operands[1]->ty, i->at.ty2)) return false;
    int from = em_hold(e), to = em_hold(e);
    if (from < 0 || to < 0) return false;
    em_get_addr(e, from, i->operands[0]);
    em_get_addr(e, to, i->operands[1]);
    return dynamic_cast(e, i, (EmMem){(uint8_t)to, 0}, (EmMem){(uint8_t)from, 0}, i->at.ty, flags);
}

bool em_op_unconditional_checked_cast_addr(EmFn *e, const IrInst *i) {
    return cast_addresses(e, i, CAST_MUST | CAST_TAKE | CAST_DESTROY_ON_FAILURE) && em_ok(e);
}

/* A metatype becomes an object only if it is that of a class; the function that casts any value would put another one into
 * a box. So the stock compiler asks for the object first, and casts that to the wanted type. */
static bool is_class_to_object(const IrInst *i) {
    return (i->at.ty->kind == TY_METATYPE || i->at.ty->kind == TY_EXIST_META) &&
           i->at.ty2->kind != TY_METATYPE && i->at.ty2->kind != TY_EXIST_META;
}

static const Ty *any_object(EmFn *e) { return ty_exist(e->cx, NULL, 0, NULL, true, NULL, 0); }

static bool must_be_class_object(EmFn *e, const IrInst *i) {
    EmMem to = em_home(e, i->results[0]), object = em_scratch(e, 8, 8);
    const Ty *object_type = any_object(e);
    em_load(e, 0, em_home(e, i->operands[0]), 8);
    for (int reg = 1; reg <= 3; reg++) em_const(e, reg, 0);                  /* no file, line and column */
    em_runtime(e, "swift_dynamicCastMetatypeToObjectUnconditional");
    em_store(e, 0, i->at.ty2 == object_type ? to : object, 8);
    return (i->at.ty2 == object_type || dynamic_cast(e, i, to, object, object_type, CAST_MUST | CAST_TAKE)) && em_ok(e);
}

bool em_op_unconditional_checked_cast(EmFn *e, const IrInst *i) {

    const IrValue *from = i->operands[0], *to = i->results[0];
    if (!has_formal_bits(e, i, from->ty, i->at.ty) || !has_formal_bits(e, i, to->ty, i->at.ty2)) return false;
    if (is_class_to_object(i)) return must_be_class_object(e, i);
    EmMem none = em_scratch(e, 8, 8);              /* where a value without bits is said to be */
    return dynamic_cast(e, i, ev_size(e, to) ? em_home(e, to) : none, ev_size(e, from) ? em_home(e, from) : none,
                        i->at.ty, CAST_MUST | CAST_TAKE | CAST_DESTROY_ON_FAILURE) && em_ok(e);
}

/* Goes to successor 0 if w0 says yes, else to `failed`, which leads to successor 1. */
static bool branch_or(EmFn *e, const IrInst *i, const EmMem *yes, const EmMem *no, int failed) {
    em_jump_bit(e, 0, 0, true, failed);
    if ((yes && !ev_provide(e, i, 0, *yes)) || !em_edge(e, i, 0)) return false;
    em_place(e, failed);
    if (no && !ev_provide(e, i, 1, *no)) return false;
    return em_edge(e, i, 1) && em_ok(e);
}

static bool branch_on_success(EmFn *e, const IrInst *i, const EmMem *yes, const EmMem *no) {
    return branch_or(e, i, yes, no, em_label(e));
}

static const char *local_swift_class_meta(EmFn *e, const Ty *t, const Dcl **decl_out) {
    if (!t || !ty_is(t, TY_NOMINAL) || t->as.nominal.arg_count) return NULL;
    const Dcl *d = t->as.nominal.decl;
    if (!d || d->kind != DCL_CLASS || dcl_foreign(e->cx, d) ||
        (d->flags & (DCL_F_OBJC | DCL_F_RESILIENT)) ||
        dcl_module_of(d) != dcl_this_module(e->cx))
        return NULL;
    const RtDecl *rt = sym_rt_decl(e->cx, d);
    if (!rt || rt->kind != RT_DECL_CLASS || !rt_counted_by_swift(rt)) return NULL;
    const char *meta = sym_metadata(e->cx, d);
    if (!meta || !*meta) return NULL;
    if (decl_out) *decl_out = d;
    return meta;
}

static bool is_strict_swift_subclass(EmFn *e, const Ty *sub, const Ty *base) {
    if (!sub || !base || sub == base) return false;
    const Ty *cur = sub;
    for (int depth = 0; depth < 32; ++depth) {
        cur = ty_superclass(e->cx, cur, e->f->generics);
        if (!cur || !ty_known(cur)) return false;
        if (cur == base) return true;
        if (!local_swift_class_meta(e, cur, NULL)) return false;
    }
    return false;
}

static const char *local_trivial_meta(EmFn *e, const Ty *t, const TlInfo **info_out) {
    if (!t || !ty_is(t, TY_NOMINAL) || t->as.nominal.arg_count) return NULL;
    const Dcl *d = t->as.nominal.decl;
    if (!d || (d->kind != DCL_ENUM && d->kind != DCL_STRUCT) ||
        dcl_foreign(e->cx, d) || (d->flags & (DCL_F_OBJC | DCL_F_RESILIENT)) ||
        dcl_module_of(d) != dcl_this_module(e->cx))
        return NULL;
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    if (!info || !info->is.known || !info->fixed || !info->is.trivial) return NULL;
    const char *meta = sym_metadata(e->cx, d);
    if (!meta || !*meta) return NULL;
    if (info_out) *info_out = info;
    return meta;
}

static bool is_any_error_exist(EmFn *e, const Ty *t) {
    if (!t || !ty_is(t, TY_EXIST)) return false;
    const TlClass k = tl_class(e->cx, t, e->f->generics);
    return k.known && !k.single_ref && !k.address_only &&
           !t->as.exist.any_object && !t->as.exist.superclass;
}

bool em_op_checked_cast_addr_br(EmFn *e, const IrInst *i) {
    static const uint32_t flags[] = {
        [IR_CAST_TAKE_ALWAYS] = CAST_TAKE | CAST_DESTROY_ON_FAILURE, [IR_CAST_TAKE_ON_SUCCESS] = CAST_TAKE, [IR_CAST_COPY] = 0,
    };
    uint32_t cflags = flags[i->at.number];
    const TlInfo *to_info = NULL;
    const char *to_meta = NULL;
    if (is_any_error_exist(e, i->at.ty) &&
        (to_meta = local_trivial_meta(e, i->at.ty2, &to_info)) != NULL) {
        if (!has_formal_bits(e, i, i->operands[0]->ty, i->at.ty) ||
            !has_formal_bits(e, i, i->operands[1]->ty, i->at.ty2)) return false;
        int from = em_hold(e), to = em_hold(e);
        if (from < 0 || to < 0) return false;
        em_get_addr(e, from, i->operands[0]);
        em_get_addr(e, to, i->operands[1]);
        EmMem err_out = em_scratch(e, 24, 8);
        em_load(e, 0, (EmMem){(uint8_t)from, 0}, 8);
        ev_move(e, 1, from);
        em_lea(e, 2, err_out);
        em_runtime(e, "swift_getErrorValue");
        em_load(e, 9, em_at(err_out, 8), 8);
        em_symbol(e, 10, to_meta, true);
        em_word(e, 0xEB0A013Fu); /* cmp x9, x10 */
        int fallback = em_label(e), failed = em_label(e);
        em_jump_cond(e, EV_NE, fallback);
        if (to_info->size) {
            em_load(e, 9, err_out, 8);
            em_copy_bytes(e, (EmMem){(uint8_t)to, 0}, (EmMem){9, 0}, to_info->size);
        }
        if (cflags & CAST_TAKE) {
            em_load(e, 0, (EmMem){(uint8_t)from, 0}, 8);
            em_runtime(e, "swift_errorRelease");
        }
        if (!em_edge(e, i, 0)) return false;
        em_place(e, fallback);
        if (!dynamic_cast(e, i, (EmMem){(uint8_t)to, 0}, (EmMem){(uint8_t)from, 0}, i->at.ty, cflags))
            return false;
        return branch_or(e, i, NULL, NULL, failed);
    }
    return cast_addresses(e, i, cflags) && branch_on_success(e, i, NULL, NULL);
}

bool em_op_checked_cast_br(EmFn *e, const IrInst *i) {
    const IrValue *from = i->operands[0];
    const IrBlock *yes = i->at.succs[0].block;
    if (i->at.flags & IR_F_EXACT) return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_CASTS, i, "cast to exactly one class");
    if (yes->params.count == i->at.succs[0].count) {
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_CASTS, i, "nobody takes the result of a cast");
    }
    const IrValue *result = yes->params.items[0];
    if (!has_formal_bits(e, i, from->ty, i->at.ty) || !has_formal_bits(e, i, result->ty, i->at.ty2)) return false;
    uint32_t size = ev_size(e, result), align = e->homes[result->id].align;
    EmMem to = em_scratch(e, size > 8 ? size : 8, align > 8 ? align : 8);
    EmMem value = ev_size(e, from) ? em_home(e, from) : to;
    if (size == 8 && ev_size(e, from) == 8 && from->ty == i->at.ty && result->ty == i->at.ty2) {
        const Dcl *to_decl = NULL;
        const char *from_meta = local_swift_class_meta(e, i->at.ty, NULL);
        const char *to_meta = local_swift_class_meta(e, i->at.ty2, &to_decl);
        if (from_meta && to_meta && is_strict_swift_subclass(e, i->at.ty2, i->at.ty)) {
            int failed = em_label(e);
            em_get(e, 9, from);
            em_load(e, 10, (EmMem){9, 0}, 8);
            em_symbol(e, 11, to_meta, true);
            if (to_decl->flags & DCL_F_FINAL) {
                em_word(e, 0xEB0B015Fu); /* cmp x10, x11 */
                em_jump_cond(e, EV_NE, failed);
            } else {
                int loop = em_label(e), matched = em_label(e);
                em_symbol(e, 12, from_meta, true);
                em_place(e, loop);
                em_word(e, 0xEB0B015Fu); /* cmp x10, x11 */
                em_jump_cond(e, EV_EQ, matched);
                em_word(e, 0xEB0C015Fu); /* cmp x10, x12 */
                em_jump_cond(e, EV_EQ, failed);
                em_load(e, 10, (EmMem){10, 8}, 8);
                em_jump_zero(e, 10, true, false, loop);
                em_jump(e, failed);
                em_place(e, matched);
            }
            em_store(e, 9, to, 8);
            if (!ev_provide(e, i, 0, to) || !em_edge(e, i, 0)) return false;
            em_place(e, failed);
            if (!ev_provide(e, i, 1, value)) return false;
            return em_edge(e, i, 1) && em_ok(e);
        }
    }
    if (!is_class_to_object(i)) return dynamic_cast(e, i, to, value, i->at.ty, CAST_TAKE) && branch_on_success(e, i, &to, &value);
    EmMem object = em_scratch(e, 8, 8);
    const int failed = em_label(e);
    em_load(e, 0, value, 8);
    em_runtime(e, "swift_dynamicCastMetatypeToObjectConditional");
    em_jump_zero(e, 0, true, true, failed);
    em_store(e, 0, object, 8);
    return dynamic_cast(e, i, to, object, any_object(e), CAST_TAKE) && branch_or(e, i, &to, &value, failed);
}

/* ---- weak, unowned ----
 * Storage for an object that only the Swift runtime counts has functions of its own; those for any object can read it as
 * well, so an unknown class is no reason to refuse. An existential has its witness tables behind the reference. */

typedef enum RefStorage { NATIVE_WEAK = 0, ANY_WEAK, NATIVE_UNOWNED, ANY_UNOWNED } RefStorage;

static const Ty *referent(EmFn *e, const Ty *ref) {
    const Ty *wrapped = ty_wrapped(e->cx, ref->as.ref.type);
    return wrapped ? wrapped : ref->as.ref.type;
}

static RefStorage storage_of(EmFn *e, const Ty *ref) {
    bool native = ev_is_native(e, referent(e, ref));
    if (ref->as.ref.kind == TY_REF_WEAK) return native ? NATIVE_WEAK : ANY_WEAK;
    return native ? NATIVE_UNOWNED : ANY_UNOWNED;
}

static void copy_tables(EmFn *e, const Ty *ref, EmMem to, EmMem from) {
    em_copy_bytes(e, em_at(to, 8), em_at(from, 8), 8u * ev_table_count(referent(e, ref)));
}

bool ev_ref_op(EmFn *e, EmValueOp op, const Ty *ref, EmMem to, EmMem from) {
    static const char *const functions[][5] = {
        [NATIVE_WEAK] = {"swift_weakCopyInit", "swift_weakCopyAssign", "swift_weakTakeInit", "swift_weakTakeAssign",
                         "swift_weakDestroy"},
        [ANY_WEAK] = {"swift_unknownObjectWeakCopyInit", "swift_unknownObjectWeakCopyAssign",
                      "swift_unknownObjectWeakTakeInit", "swift_unknownObjectWeakTakeAssign",
                      "swift_unknownObjectWeakDestroy"},
        [ANY_UNOWNED] = {"swift_unknownObjectUnownedCopyInit", "swift_unknownObjectUnownedCopyAssign",
                         "swift_unknownObjectUnownedTakeInit", "swift_unknownObjectUnownedTakeAssign",
                         "swift_unknownObjectUnownedDestroy"},
    };
    RefStorage storage = storage_of(e, ref);
    if (storage == NATIVE_UNOWNED) return ev_refuse(e, ONE_WHY_BUG, ONE_CAP_CLASSES, "an unowned word is no memory type");
    if (!ev_pin(e, &to) || (op != EM_DESTROY && !ev_pin(e, &from))) return false;
    em_lea(e, 0, to);
    if (op != EM_DESTROY) em_lea(e, 1, from);
    em_runtime(e, functions[storage][op]);
    if (op != EM_DESTROY) copy_tables(e, ref, to, from);
    return true;
}

/* An `unowned` that code may hold in registers is the reference itself, counted another way, and its witness tables. */
static bool is_unowned_word(EmFn *e, const IrInst *i, const Ty *ref) {
    if (ty_is(ref, TY_REF) && ref->as.ref.kind == TY_REF_UNOWNED && storage_of(e, ref) == NATIVE_UNOWNED) return true;
    return em_refuse(e, ONE_WHY_BUG, ONE_CAP_CLASSES, i, "no unowned reference that is held as a word");
}

bool em_op_ref_to_unowned(EmFn *e, const IrInst *i) { return is_unowned_word(e, i, i->results[0]->ty) && same_bits(e, i); }

bool em_op_strong_copy_unowned_value(EmFn *e, const IrInst *i) {
    if (!is_unowned_word(e, i, i->operands[0]->ty) || !same_bits(e, i)) return false;
    em_load(e, 0, em_home(e, i->results[0]), 8);
    em_runtime(e, "swift_unownedRetainStrong");
    return em_ok(e);
}

/* The strong reference that a word of storage for a native `unowned` or an `unowned(unsafe)` holds. */
static void load_word(EmFn *e, const IrInst *i, const Ty *ref, EmMem from, EmMem home) {
    bool take = (i->at.flags & IR_F_TAKE) != 0;
    em_copy_bytes(e, home, from, 8);
    em_load(e, 0, home, 8);
    if (ref->as.ref.kind == TY_REF_UNMANAGED) em_retain(e, 0, referent(e, ref));
    else em_runtime(e, take ? "swift_unownedRetainStrongAndRelease" : "swift_unownedRetainStrong");
}

bool em_op_load_ref(EmFn *e, const IrInst *i) {
    static const char *const functions[][2] = {
        [NATIVE_WEAK] = {"swift_weakLoadStrong", "swift_weakTakeStrong"},
        [ANY_WEAK] = {"swift_unknownObjectWeakLoadStrong", "swift_unknownObjectWeakTakeStrong"},
        [ANY_UNOWNED] = {"swift_unknownObjectUnownedLoadStrong", "swift_unknownObjectUnownedTakeStrong"},
    };
    const Ty *ref = i->operands[0]->ty;
    if (!ty_is(ref, TY_REF)) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_CLASSES, i, "no storage of a reference");
    EmMem home = em_home(e, i->results[0]);
    int held = em_hold(e);
    if (held < 0) return false;
    EmMem from = {(uint8_t)held, 0};
    RefStorage storage = storage_of(e, ref);
    em_get_addr(e, held, i->operands[0]);
    copy_tables(e, ref, home, from);
    if (ref->as.ref.kind == TY_REF_UNMANAGED || storage == NATIVE_UNOWNED) {
        load_word(e, i, ref, from, home);
        return em_ok(e);
    }
    em_lea(e, 0, from);
    em_runtime(e, functions[storage][(i->at.flags & IR_F_TAKE) != 0]);
    em_store(e, 0, home, 8);
    return em_ok(e);
}

/* The new reference is in place before the old one goes. */
static void store_word(EmFn *e, EmMem to, EmMem value, bool assign) {
    EmMem old = em_scratch(e, 8, 8);
    em_load(e, 0, value, 8);
    em_runtime(e, "swift_unownedRetain");
    if (assign) em_copy_bytes(e, old, to, 8);
    em_copy_bytes(e, to, value, 8);
    if (!assign) return;
    em_load(e, 0, old, 8);
    em_runtime(e, "swift_unownedRelease");
}

bool em_op_store_ref(EmFn *e, const IrInst *i) {
    static const char *const functions[][2] = {
        [NATIVE_WEAK] = {"swift_weakInit", "swift_weakAssign"},
        [ANY_WEAK] = {"swift_unknownObjectWeakInit", "swift_unknownObjectWeakAssign"},
        [ANY_UNOWNED] = {"swift_unknownObjectUnownedInit", "swift_unknownObjectUnownedAssign"},
    };
    const Ty *ref = i->operands[1]->ty;
    if (!ty_is(ref, TY_REF)) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_CLASSES, i, "no storage of a reference");
    bool assign = (i->at.flags & IR_F_ASSIGN) != 0;
    EmMem value = em_home(e, i->operands[0]);
    int held = em_hold(e);
    if (held < 0) return false;
    EmMem to = {(uint8_t)held, 0};
    RefStorage storage = storage_of(e, ref);
    em_get_addr(e, held, i->operands[1]);
    if (ref->as.ref.kind == TY_REF_UNMANAGED) {
        em_copy_bytes(e, to, value, 8);
    } else if (storage == NATIVE_UNOWNED) {
        store_word(e, to, value, assign);
    } else {
        em_lea(e, 0, to);
        em_load(e, 1, value, 8);
        em_runtime(e, functions[storage][assign]);
    }
    copy_tables(e, ref, to, value);
    return em_ok(e);
}
