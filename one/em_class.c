/*
 * em_class.c: making and freeing class instances, metatypes, uniqueness. Size and alignment are read from the metadata of the class, which is
 * right for every class, whatever its superclass or its arguments are.
 */
#include "em_value.h"

#include <mach-o/loader.h>

/* x1, x2: size and alignment mask of instances of the class whose metadata is in `meta`. */
static void instance_size(EmFn *e, int meta) {
    em_load(e, 1, (EmMem){(uint8_t)meta, EV_CLASS_SIZE}, 4);
    em_load(e, 2, (EmMem){(uint8_t)meta, EV_CLASS_ALIGN_MASK}, 2);
}

/* x3 = stride, x4 = alignment mask of the elements behind the fields. */
static bool element_size(EmFn *e, const Ty *element) {
    const TlInfo *info = ev_info(e, element);
    if (!info) return false;
    if (info->fixed) {
        em_const(e, 3, info->stride);
        em_const(e, 4, info->align - 1u);
        return true;
    }
    if (!ev_metadata(e, 5, element)) return false;
    em_load(e, 5, (EmMem){5, EV_VWT}, 8);
    em_load(e, 3, (EmMem){5, EV_VW_STRIDE}, 8);
    em_load(e, 4, (EmMem){5, EV_VW_FLAGS}, 4);
    em_word(e, 0x12001C00u | 4u << 5 | 4u);
    return true;
}

/* x1 = x1 rounded up to the alignment whose mask is in x4. */
static void round_up(EmFn *e) {
    em_word(e, 0x8B000000u | 4u << 16 | 1u << 5 | 1u);
    em_word(e, 0x8A200000u | 4u << 16 | 1u << 5 | 1u);
}

/* The class is in the held register `cls`; `count`: the operand that says how many elements follow, or NULL. */
static bool allocate(EmFn *e, const IrInst *i, int cls, const IrValue *count) {
    if (i->at.flags & IR_F_OBJC) {
        if (count) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_OBJC_CLASSES, i, "elements behind an Objective-C object");
        ev_move(e, 0, cls);
        em_runtime(e, "swift_getObjCClassFromMetadata");
        em_runtime(e, "objc_allocWithZone");
    } else {
        if (count && !element_size(e, i->at.ty2)) return false;
        instance_size(e, cls);
        if (count) {
            round_up(e);
            em_get(e, 6, count);
            em_word(e, 0x9B000000u | 3u << 16 | 1u << 10 | 6u << 5 | 1u);    /* madd: + count * stride */
            em_word(e, 0xAA000000u | 4u << 16 | 2u << 5 | 2u);
        }
        ev_move(e, 0, cls);
        em_runtime(e, "swift_allocObject");
    }
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

bool em_op_alloc_ref(EmFn *e, const IrInst *i) {
    int cls = em_hold(e);
    if (cls < 0 || !em_metadata(e, cls, i->at.ty)) return false;
    return allocate(e, i, cls, i->operand_count ? i->operands[0] : NULL);
}

bool em_op_alloc_ref_dynamic(EmFn *e, const IrInst *i) {
    const IrValue *meta = i->operands[0];
    int cls = em_hold(e);
    if (cls < 0) return false;
    em_get(e, cls, meta);
    if (meta->ty->meta == TY_META_OBJC) {
        if (!(i->at.flags & IR_F_OBJC)) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_CLASSES, i, "a Swift object of an Objective-C class");
        ev_move(e, 0, cls);
        em_runtime(e, "objc_allocWithZone");
        em_put(e, 0, i->results[0]);
        return em_ok(e);
    }
    return allocate(e, i, cls, i->operand_count > 1 ? i->operands[1] : NULL);
}

static bool is_default_actor(EmFn *e, const Ty *t, bool *yes) {
    *yes = false;
    for (; t && !*yes; t = ty_superclass(e->cx, t, e->f->generics)) {
        if (!ty_known(t)) return ev_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "the superclass of a class is not known");
        const Dcl *d = ty_decl(t);
        *yes = d && (d->flags & DCL_F_DEFAULT_ACTOR);
    }
    return true;
}

/* The memory alone: the fields are gone already. */
bool em_op_dealloc_ref(EmFn *e, const IrInst *i) {
    const IrValue *object = i->operands[0];
    bool actor;
    if (!is_default_actor(e, object->ty, &actor)) return false;
    if (actor) {
        em_get(e, 0, object);
        em_runtime(e, "swift_defaultActor_deallocate");
        return em_ok(e);
    }
    if (!em_metadata(e, 3, object->ty)) return false;
    instance_size(e, 3);
    em_get(e, 0, object);
    em_runtime(e, "swift_deallocClassInstance");
    return em_ok(e);
}

/* An init gave up: the fields of the superclasses are set, those of the class of operand 1 and below are not. */
bool em_op_dealloc_partial_ref(EmFn *e, const IrInst *i) {
    int cls = em_hold(e);
    if (cls < 0) return false;
    em_get(e, cls, i->operands[1]);
    instance_size(e, cls);
    ev_move(e, 3, 2);
    ev_move(e, 2, 1);
    ev_move(e, 1, cls);
    em_get(e, 0, i->operands[0]);
    em_runtime(e, "swift_deallocPartialClassInstance");
    return em_ok(e);
}

/* The elements start behind the fields of the class that the operand is declared as. */
bool em_op_ref_tail_addr(EmFn *e, const IrInst *i) {
    const IrValue *object = i->operands[0];
    uint32_t offset;
    if (em_object_tail_offset(e->cx, object->ty, i->at.ty, e->f->generics, &offset)) {
        em_get(e, 9, object);
        em_lea(e, 9, (EmMem){9, offset});
        em_put(e, 9, i->results[0]);
        return em_ok(e);
    }
    int cls = em_hold(e);
    if (cls < 0 || !em_metadata(e, cls, object->ty) || !element_size(e, i->at.ty)) return false;
    instance_size(e, cls);
    round_up(e);
    em_get(e, 0, object);
    em_word(e, 0x8B000000u | 1u << 16);
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

/* ---- Metatypes and uniqueness ---- */

/* The formal type is in the instruction, how it is held in the result. A thin one has no bits. */
static bool put_metatype(EmFn *e, const IrInst *i) {
    const IrValue *result = i->results[0];
    if (!ev_size(e, result)) return true;
    if (!em_metatype(e, 9, result->ty)) return false;
    em_put(e, 9, result);
    return em_ok(e);
}

bool em_op_metatype(EmFn *e, const IrInst *i) { return put_metatype(e, i); }
bool em_op_objc_class(EmFn *e, const IrInst *i) { return put_metatype(e, i); }

/* The runtime of macOS 12.3 and iOS 15.4 is the first one that asks Objective-C about the objects it counts. For an older
 * system stock code calls functions that say no for each of them. */
static bool asks_objc(const OneOptions *o) {
    return o && o->min_os >= (o->platform == PLATFORM_MACOS ? 12u << 16 | 3u << 8 : 15u << 16 | 4u << 8);
}

bool em_op_is_unique(EmFn *e, const IrInst *i) {
    const IrValue *addr = i->operands[0];
    const Ty *wrapped = ty_wrapped(e->cx, addr->ty), *t = wrapped ? wrapped : addr->ty;
    bool bridge = ty_is(t, TY_BUILTIN) && sv_eq_cstr(t->as.builtin, "BridgeObject");
    bool native = ty_is(t, TY_BUILTIN) ? sv_eq_cstr(t->as.builtin, "NativeObject") : ev_is_native(e, t);
    if (bridge ? wrapped != NULL : !tl_class(e->cx, t, e->f->generics).single_ref) {
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, i, "uniqueness of something that is no plain reference");
    }
    if (addr->is_addr && addr->id < e->f->value_count &&
        e->homes[addr->id].kind == EM_HOME_FRAME_ADDR) {
        em_load(e, 0, em_home(e, addr), 8);
    } else {
        em_get_addr(e, 9, addr);
        em_load(e, 0, (EmMem){9, 0}, 8);
    }
    const bool any = asks_objc(e->cx->options);
    em_runtime(e, bridge ? any ? "swift_isUniquelyReferenced_nonNull_bridgeObject" : "swift_isUniquelyReferencedNonObjC_nonNull_bridgeObject"
                  : native ? "swift_isUniquelyReferenced_native"
                  : any ? "swift_isUniquelyReferenced" : "swift_isUniquelyReferencedNonObjC");
    em_word(e, 0x12000000u);                        /* and w0, w0, #1 */
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}
