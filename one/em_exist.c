/*
 * em_exist.c: existentials.
 *
 *   any P             a buffer of three words, metadata, one witness table for each protocol that has one. A value that
 *                     does not fit the buffer, or may not be moved, is in a box, and the buffer holds the box
 *   any P, class      the reference, then the tables
 *   any P.Type        the metadata, then the tables
 *   any Error         one reference to a box of the runtime
 */
#include "em_value.h"

bool ev_has_table(const Conf *c) {
    return c->kind != CONF_MARKER && !(c->proto->flags & (DCL_F_MARKER | DCL_F_OBJC));
}

uint32_t ev_table_count(const Ty *t) {
    while (ty_is(t, TY_EXIST_META) || ty_is(t, TY_METATYPE)) t = t->as.inner;
    uint32_t count = 0;
    if (!ty_is(t, TY_EXIST)) return 0;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        count += !(t->as.exist.protos[i]->flags & (DCL_F_MARKER | DCL_F_OBJC));
    }
    return count;
}

bool ev_is_opaque_exist(EmFn *e, const Ty *t) {
    return ty_is(t, TY_EXIST) && tl_class(e->cx, t, e->f->generics).address_only;
}

/* Stores the witness tables of the instruction behind each other. `to` must survive calls. */
static bool store_tables(EmFn *e, const IrInst *i, const Ty *exist, EmMem to) {
    uint32_t count = 0;
    for (uint32_t k = 0; k < i->at.conf_count; k++) {
        if (!ev_has_table(i->at.confs[k])) continue;
        if (!em_witness_table(e, 9, i->at.confs[k])) return false;
        em_store(e, 9, em_at(to, 8 * (int64_t)count++), 8);
    }
    return count == ev_table_count(exist) ||
           em_refuse(e, ONE_WHY_BUG, ONE_CAP_EXISTENTIALS, i, "conformances do not fit the existential type");
}

/* ---- The buffer ---- */

/* w10: the value witness flags of the metadata in `meta`. Goes to `label` if the value is in the buffer itself. */
static void jump_if_inline(EmFn *e, int meta, int label) {
    em_load(e, 10, (EmMem){(uint8_t)meta, EV_VWT}, 8);
    em_load(e, 10, (EmMem){10, EV_VW_FLAGS}, 4);
    em_word(e, 0x120f014bu); /* and w11, w10, #0x20000 (EV_NOT_INLINE_BIT) */
    em_jump_zero(e, 11, false, true, label);
}

/* x11 = the alignment mask in the flags in w10. */
static void align_mask(EmFn *e) { em_word(e, 0x12001C00u | 10u << 5 | 11u); }

static bool fits_buffer(const TlInfo *info) { return info->size <= EV_BUFFER && info->align <= 8 && info->takable; }

/* x1 = room for a value of the type whose metadata is in the container at x(held) already. */
static void make_room(EmFn *e, int held, const TlInfo *info) {
    int done = em_label(e);
    em_load(e, 0, (EmMem){(uint8_t)held, EV_EXIST_META}, 8);
    if (!info->fixed || fits_buffer(info)) ev_move(e, 1, held);
    if (!info->fixed) jump_if_inline(e, 0, done);
    if (!info->fixed || !fits_buffer(info)) {
        em_runtime(e, "swift_allocBox");
        em_store(e, 0, (EmMem){(uint8_t)held, 0}, 8);
    }
    em_place(e, done);
}

bool em_op_init_existential_addr(EmFn *e, const IrInst *i) {
    const IrValue *container = i->operands[0];
    const TlInfo *info = ev_info(e, i->results[0]->ty);
    int held = em_hold(e);
    if (!info || held < 0) return false;
    if (!ev_is_generic_form(e, i->results[0]->ty, i->at.ty)) {
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_EXISTENTIALS, i, "an existential around a value that generic code would hold differently");
    }
    em_get_addr(e, held, container);
    if (!em_metadata(e, 9, i->at.ty)) return false;
    em_store(e, 9, (EmMem){(uint8_t)held, EV_EXIST_META}, 8);
    if (!store_tables(e, i, container->ty, (EmMem){(uint8_t)held, EV_EXIST_TABLES})) return false;
    make_room(e, held, info);
    em_put(e, 1, i->results[0]);
    return em_ok(e);
}

/* x1 = the address of the value in the container at x(held). To change it, a box that is shared is copied first. */
static void project(EmFn *e, int held, bool mutable) {
    int done = em_label(e);
    em_load(e, 9, (EmMem){(uint8_t)held, EV_EXIST_META}, 8);
    ev_move(e, 1, held);
    jump_if_inline(e, 9, done);
    align_mask(e);
    if (mutable) {
        ev_move(e, 0, held);
        ev_move(e, 1, 9);
        ev_move(e, 2, 11);
        em_runtime(e, "swift_makeBoxUnique");
    } else {
        em_load(e, 1, (EmMem){(uint8_t)held, 0}, 8);
        em_word(e, me_add_imm(12, 11, EV_OBJECT_HEADER));
        em_word(e, 0x8A200000u | 11u << 16 | 12u << 5 | 12u);                /* bic: rounded up to the alignment */
        em_word(e, 0x8B000000u | 12u << 16 | 1u << 5 | 1u);
    }
    em_place(e, done);
}

bool em_op_open_existential_addr(EmFn *e, const IrInst *i) {
    const IrValue *container = i->operands[0];
    int held = em_hold(e);
    if (held < 0) return false;
    em_get_addr(e, held, container);
    EmMem at = {(uint8_t)held, 0};
    if (!em_bind_opened(e, i->at.ty, em_at(at, EV_EXIST_META), em_at(at, EV_EXIST_TABLES),
                        ev_table_count(container->ty))) return false;
    project(e, held, (i->at.flags & IR_F_MUTABLE) != 0);
    em_put(e, 1, i->results[0]);
    return em_ok(e);
}

/* The value was never set or is gone; only a box is left. */
bool em_op_deinit_existential_addr(EmFn *e, const IrInst *i) {
    int done = em_label(e);
    em_get_addr(e, 12, i->operands[0]);
    em_load(e, 9, (EmMem){12, EV_EXIST_META}, 8);
    jump_if_inline(e, 9, done);
    em_load(e, 0, (EmMem){12, 0}, 8);
    em_runtime(e, "swift_deallocBox");
    em_place(e, done);
    return em_ok(e);
}

/* ---- Copy and destroy ---- */

static void destroy_container(EmFn *e, EmMem at) {
    int in_buffer = em_label(e), done = em_label(e);
    em_load(e, 1, em_at(at, EV_EXIST_META), 8);
    em_load(e, 10, (EmMem){1, EV_VWT}, 8);
    em_load(e, 10, (EmMem){10, EV_VW_FLAGS}, 4);
    /* Inline + POD (neither EV_NON_POD_BIT nor EV_NOT_INLINE_BIT set) needs no destroy work. */
    em_word(e, 0x1210054bu); /* and w11, w10, #0x30000 */
    em_jump_zero(e, 11, false, true, done);
    em_word(e, 0x120f014bu); /* and w11, w10, #0x20000 (EV_NOT_INLINE_BIT) */
    em_jump_zero(e, 11, false, true, in_buffer);
    em_load(e, 0, at, 8);
    em_runtime(e, "swift_release");
    em_jump(e, done);
    em_place(e, in_buffer);
    em_lea(e, 0, at);
    ev_call_witness(e, 1, EV_VW_DESTROY);
    em_place(e, done);
}

/* Both places survive calls. */
static void copy_container(EmFn *e, EmMem to, EmMem from, uint32_t size) {
    int slow = em_label(e), done = em_label(e);
    em_load(e, 2, em_at(from, EV_EXIST_META), 8);
    em_copy_bytes(e, em_at(to, EV_EXIST_META), em_at(from, EV_EXIST_META), size - EV_EXIST_META);
    em_load(e, 10, (EmMem){2, EV_VWT}, 8);
    em_load(e, 10, (EmMem){10, EV_VW_FLAGS}, 4);
    /* Non-inline or non-POD must go through the value witness copy helper. */
    em_word(e, 0x1210054bu); /* and w11, w10, #0x30000 */
    em_jump_zero(e, 11, false, false, slow);
    em_copy_bytes(e, to, from, EV_BUFFER);
    em_jump(e, done);
    em_place(e, slow);
    em_lea(e, 0, to);
    em_lea(e, 1, from);
    ev_call_witness(e, 2, EV_VW_BUFFER_COPY);
    em_place(e, done);
}

bool ev_exist_op(EmFn *e, EmValueOp op, const Ty *t, EmMem to, EmMem from) {
    const uint32_t size = EV_EXIST_TABLES + 8u * ev_table_count(t);
    if (op == EM_TAKE) {
        em_copy_bytes(e, to, from, size);
        return true;
    }
    if (op == EM_COPY) {
        if (!ev_pin(e, &to) || !ev_pin(e, &from)) return false;
        copy_container(e, to, from, size);
        return true;
    }
    if (!ev_pin(e, &to)) return false;
    if (op == EM_DESTROY) {
        destroy_container(e, to);
        return true;
    }
    EmMem old = em_scratch(e, size, 8);
    if (op == EM_COPY_ASSIGN && !ev_pin(e, &from)) return false;
    em_copy_bytes(e, old, to, size);
    if (op == EM_COPY_ASSIGN) copy_container(e, to, from, size);
    else em_copy_bytes(e, to, from, size);
    destroy_container(e, old);
    return true;
}

/* ---- Class existentials ---- */

bool em_op_init_existential_ref(EmFn *e, const IrInst *i) {
    const IrValue *result = i->results[0];
    EmMem home = em_home(e, result);
    const uint32_t size = ev_size(e, result), tables = 8u * ev_table_count(result->ty);
    em_copy_bytes(e, home, em_home(e, i->operands[0]), 8);
    /* An NSError as `any Error` is the object alone. What lies behind it is the next value of the frame. */
    if (size == 8) return em_ok(e);
    if (size != 8 + tables) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_EXISTENTIALS, i, "an existential has no room for its tables");
    return store_tables(e, i, result->ty, em_at(home, 8)) && em_ok(e);
}

bool em_op_open_existential_ref(EmFn *e, const IrInst *i) {
    const IrValue *from = i->operands[0];
    EmMem home = em_home(e, from), meta = em_scratch(e, 8, 8);
    em_copy_bytes(e, em_home(e, i->results[0]), home, 8);
    em_load(e, 0, home, 8);
    if (ev_is_native(e, from->ty)) {
        em_load(e, 0, (EmMem){0, 0}, 8);
    } else {
        em_runtime(e, "swift_getObjectType");
    }
    em_store(e, 0, meta, 8);
    return em_bind_opened(e, i->at.ty, meta, em_at(home, 8), ev_table_count(from->ty)) && em_ok(e);
}

/* ---- Existential metatypes ---- */

bool em_op_init_existential_metatype(EmFn *e, const IrInst *i) {
    const IrValue *from = i->operands[0], *result = i->results[0];
    EmMem home = em_home(e, result);
    if (ev_size(e, from) != 8) {
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_EXISTENTIALS, i, "a metatype without bits becomes an existential");
    }
    em_copy_bytes(e, home, em_home(e, from), 8);
    if (result->ty->meta == TY_META_OBJC) return em_ok(e);
    return store_tables(e, i, result->ty, em_at(home, 8)) && em_ok(e);
}

bool em_op_open_existential_metatype(EmFn *e, const IrInst *i) {
    const IrValue *from = i->operands[0];
    const Ty *opened = ty_is(i->at.ty, TY_METATYPE) ? i->at.ty->as.inner : i->at.ty;
    if (!ty_is(opened, TY_OPENED)) {
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_EXISTENTIALS, i, "metatype of a metatype is opened");
    }
    EmMem home = em_home(e, from), meta = home;
    em_copy_bytes(e, em_home(e, i->results[0]), home, 8);
    if (from->ty->meta == TY_META_OBJC) {
        meta = em_scratch(e, 8, 8);
        em_load(e, 0, home, 8);
        em_runtime(e, "swift_getObjCClassMetadata");
        em_store(e, 0, meta, 8);
    }
    return em_bind_opened(e, opened, meta, em_at(home, 8), ev_table_count(from->ty)) && em_ok(e);
}

/* Fills `out` with address, metadata and witness table of the error whose reference is at `ref`. An error that is an NSError
 * is its own value: the runtime then gives the address `ref`, so that has to be the home, which lives as long as the value. */
static void error_value(EmFn *e, EmMem ref, EmMem out) {
    em_load(e, 0, ref, 8);
    em_lea(e, 1, ref);
    em_lea(e, 2, out);
    em_runtime(e, "swift_getErrorValue");
}

/* x0 = the type of the value of type `t` (class, existential or opened) that operand 0 is or points to. The tables of an
 * existential go to `tables` if that is not NULL. */
static bool dynamic_type(EmFn *e, const IrInst *i, const Ty *t, const EmMem *tables) {
    const IrValue *v = i->operands[0];
    uint32_t count = 8u * ev_table_count(t);
    const TlClass k = tl_class(e->cx, t, e->f->generics);
    if (!k.known) return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, i, "kind of a type is not known");
    int held = em_hold(e);
    if (held < 0) return false;
    if (v->is_addr) em_get_addr(e, held, v);
    else em_lea(e, held, em_home(e, v));
    EmMem at = {(uint8_t)held, 0};
    if (ev_is_opaque_exist(e, t)) {
        if (tables) em_copy_bytes(e, *tables, em_at(at, EV_EXIST_TABLES), count);
        project(e, held, false);
        ev_move(e, 0, 1);
        em_load(e, 1, em_at(at, EV_EXIST_META), 8);
        em_const(e, 2, 1);
        em_runtime(e, "swift_getDynamicType");
        return true;
    }
    if (ty_is(t, TY_EXIST) && !k.single_ref && !t->as.exist.any_object && !t->as.exist.superclass) {
        EmMem out = em_scratch(e, 24, 8);          /* address, metadata, table */
        error_value(e, at, out);
        if (tables) em_copy_bytes(e, *tables, em_at(out, 16), 8);
        em_load(e, 0, out, 8);
        em_load(e, 1, em_at(out, 8), 8);
        em_const(e, 2, 1);
        em_runtime(e, "swift_getDynamicType");
        return true;
    }
    if (k.single_ref || ty_is(t, TY_EXIST)) {
        if (tables) em_copy_bytes(e, *tables, em_at(at, 8), count);
        em_load(e, 0, at, 8);
        em_runtime(e, "swift_getObjectType");
        return true;
    }
    if (!em_metadata(e, 1, i->results[0]->ty->as.inner)) return false;       /* formal; `t` may be a lowered tuple */
    ev_move(e, 0, held);
    em_const(e, 2, 0);
    em_runtime(e, "swift_getDynamicType");
    return true;
}

static bool finish_metatype(EmFn *e, const IrInst *i) {
    const IrValue *result = i->results[0];
    if (result->ty->meta == TY_META_OBJC) em_runtime(e, "swift_getObjCClassFromMetadata");
    em_store(e, 0, em_home(e, result), 8);
    return em_ok(e);
}

bool em_op_value_metatype(EmFn *e, const IrInst *i) {
    if (!ev_size(e, i->results[0])) return true;
    /* Specialized generic `type(of:)` keeps the existential static type instead of opening it. */
    if (ty_is(i->operands[0]->ty, TY_EXIST))
        return em_metadata(e, 0, i->results[0]->ty->as.inner) && finish_metatype(e, i);
    return dynamic_type(e, i, i->operands[0]->ty, NULL) && finish_metatype(e, i);
}

bool em_op_existential_metatype(EmFn *e, const IrInst *i) {
    EmMem tables = em_at(em_home(e, i->results[0]), 8);
    bool objc = i->results[0]->ty->meta == TY_META_OBJC;
    return dynamic_type(e, i, i->operands[0]->ty, objc ? NULL : &tables) && finish_metatype(e, i);
}

/* ---- any Error ---- */

bool em_op_alloc_existential_box(EmFn *e, const IrInst *i) {
    if (i->at.conf_count != 1) {
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_ERRORS, i, "an error box needs one conformance");
    }
    int held = em_hold(e);
    if (held < 0 || !em_metadata(e, held, i->at.ty2) || !em_witness_table(e, 1, i->at.confs[0])) return false;
    ev_move(e, 0, held);
    em_const(e, 2, 0);                             /* no value yet, so nothing to take either */
    em_const(e, 3, 0);
    em_runtime(e, "swift_allocError");
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

bool em_op_project_existential_box(EmFn *e, const IrInst *i) {
    EmMem out = em_scratch(e, 24, 8);
    error_value(e, em_home(e, i->operands[0]), out);
    em_load(e, 0, out, 8);
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

bool em_op_open_existential_box(EmFn *e, const IrInst *i) {
    EmMem out = em_scratch(e, 24, 8);
    error_value(e, em_home(e, i->operands[0]), out);
    em_load(e, 0, out, 8);
    em_put(e, 0, i->results[0]);
    return em_bind_opened(e, i->at.ty, em_at(out, 8), em_at(out, 16), 1) && em_ok(e);
}

bool em_op_dealloc_existential_box(EmFn *e, const IrInst *i) {
    if (!em_metadata(e, 1, i->at.ty)) return false;
    em_load(e, 0, em_home(e, i->operands[0]), 8);
    em_runtime(e, "swift_deallocError");
    return em_ok(e);
}
