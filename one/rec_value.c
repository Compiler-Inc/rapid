/*
 * rec_value.c: what the runtime calls for a type whose size depends on its arguments: the functions that copy, move and
 * destroy a value, the ones that read and write extra values, and the one that completes new metadata. For a class only
 * the last one, and those that destroy the fields of an object.
 *
 * They are ordinary functions of the module, made here instruction by instruction, so that the emitter treats the parts of
 * a value as it does everywhere else. Each gets the metadata of the type and finds the arguments and the offsets in it.
 * What only passes its arguments on to the runtime is written by compiler/rt_generic.c.
 */
#include "em_value.h"

#include "rec_value.h"
#include "tl.h"

enum { HAS_TABLE = 0x100, TABLE_IS_OWN = 0x100 };                  /* the runtime may write into the table of value functions itself */
bool lw_open_destroys(IrModule *m, IrFunc *f);               /* lw_ownership.c */
bool lw_open_own_destroy(IrModule *m, IrFunc *f, const Ty *own);

enum { STATE_LAYOUT = 63, ASK_LAYOUT_NOW = 0x13F, TYPE_LAYOUT = 64, EXTRA_COUNT = 84 };

typedef struct Value {
    EmModule *em;
    OneCx *cx;
    const RqItem *item;
    const Dcl *decl;
    const RtDecl *record;
    const GenSig *sig;
    const Ty *self, *meta, *raw, *i64, *i32, *i1;
    DclList parts;                              /* stored properties, or cases */
    const RtLayout **layouts;                   /* of each; NULL: a case that stores nothing */
    const Ty **formal;                          /* the types that the runtime knows them by */
    uint32_t payloads;                          /* cases that store something */
    bool is_fixed;                              /* the size is known here, and so are the places of the parts */
} Value;

static bool refuse(const Value *v, OneWhy why, const char *text) {
    return one_refuse(v->cx, ONE_DATA, why, ONE_CAP_GENERIC_TYPES, v->item->loc, "value functions of a generic type: %s", text);
}

static bool is_enum(const Value *v) { return v->decl->kind == DCL_ENUM; }

/* ---- Instructions ---- */

static IrValue *number(IrB *b, const Ty *type, int64_t n) { return irb_int(b, type, n); }

static IrValue *pointer_at(const Value *v, IrB *b, IrValue *pointer, int64_t offset) {
    IrValue *const both[] = {pointer, number(b, ty_builtin(v->cx, "Word"), offset)};
    return irb_inst(b, IR_INDEX_RAW_POINTER_OP, both, 2, NULL, NULL, 0)->results[0];
}

static IrValue *pointer_plus(IrB *b, IrValue *pointer, IrValue *distance) {
    return irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){pointer, distance}, 2, NULL, NULL, 0)->results[0];
}

static IrValue *read_word(IrB *b, IrValue *pointer, const Ty *type) {
    return irb_load(b, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, pointer, type), IR_F_TRIVIAL);
}

static IrValue *call_builtin(IrB *b, const char *name, const Ty *result, IrValue *x, IrValue *y) {
    IrValue *const both[] = {x, y};
    return irb_builtin(b, name, NULL, result, both, 2);
}

static IrValue *metadata_pointer(const Value *v, IrB *b, IrValue *metatype) {
    return irb_cast(b, IR_UNCHECKED_BITCAST_OP, metatype, v->raw);
}

/* Kind and descriptor, then the arguments, then the offsets of the stored properties. */
static int64_t offsets_at(const Value *v) { return 16 + 8 * (int64_t)rt_key_arguments(&v->record->sig); }

/* The same type that struct_element_addr gives. */
static const Ty *field_type(const Value *v, uint32_t index) {
    const Dcl *field = v->parts.items[index];
    DclStorage st;
    const Ty *t = tl_lower(v->cx, v->formal[index], tl_of_decl(v->cx, field));
    if (!ty_known(t) || !dcl_storage(v->cx, field, &st)) return NULL;
    return st.is_ref && t->kind != TY_REF ? ty_ref(v->cx, st.ref, t) : t;
}

static IrValue *field_pointer(const Value *v, IrB *b, IrValue *value, IrValue *metatype, uint32_t index) {
    if (v->is_fixed) {
        IrValue *whole = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, value, v->self);
        IrValue *field = irb_field(b, whole, v->parts.items[index]);
        return irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &field, 1, NULL, NULL, 0)->results[0];
    }
    IrValue *at = pointer_at(v, b, metadata_pointer(v, b, metatype), offsets_at(v) + 4 * (int64_t)index);
    IrValue *offset = read_word(b, at, v->i32);
    IrValue *wide = irb_builtin(b, "zext_Int32_Word", NULL, ty_builtin(v->cx, "Word"), &offset, 1);
    IrValue *const both[] = {value, wide};
    return irb_inst(b, IR_INDEX_RAW_POINTER_OP, both, 2, NULL, NULL, 0)->results[0];
}

/* ---- Functions ---- */

static const Ty *metatype_of(const Value *v) { return ty_metatype_as(v->cx, ty_metatype(v->cx, v->self), TY_META_THICK); }

static bool open_as(const Value *v, const char *symbol, IrLinkage linkage, const IrSig *sig, IrB *b) {
    if (!symbol || symbol[0] != '_') return refuse(v, ONE_WHY_UNKNOWN, "a name is not known");
    IrFunc *f = ir_func(v->em->ir, symbol + 1, linkage, ir_sig(v->cx, sig), NULL);
    if (!f) return false;
    if (!f->is_declaration) return refuse(v, ONE_WHY_BUG, "a function is made twice");
    f->loc = f->end = v->item->loc;
    f->is_thunk = true;
    f->stage = IR_CANONICAL;
    *b = ir_builder(f);
    b->implicit = true;
    return true;
}

/* `symbol` as the object file has it. `params` and `results` are types without ownership. */
static bool open_with(const Value *v, const char *symbol, const GenSig *generics, const Ty *const *params, uint32_t count,
                      const Ty *const *results, uint32_t result_count, IrB *b) {
    IrSlotTy in[4], out[2];
    for (uint32_t i = 0; i < count; i++) in[i] = (IrSlotTy){.ty = params[i], .conv = IR_IN_TRIVIAL};
    for (uint32_t i = 0; i < result_count; i++) out[i] = (IrSlotTy){.ty = results[i], .conv = IR_OUT_TRIVIAL};
    const IrSig sig = {.rep = IR_REP_THIN, .generics = generics, .params = in, .param_count = count, .results = out,
                       .result_count = result_count};
    return open_as(v, symbol, IR_PRIVATE, &sig, b);
}

static bool open(const Value *v, const char *symbol, const Ty *const *params, uint32_t count, const Ty *const *results,
                 uint32_t result_count, IrB *b) {
    return open_with(v, symbol, v->sig, params, count, results, result_count, b);
}

/* Copy witnesses of a conditionally Copyable generic type run only when its arguments are Copyable. */
static const GenSig *copy_sig(const Value *v) {
    if (!v->record->maybe_copyable || !v->sig) return v->sig;
    const GenSig *s = v->sig;
    GenParam *params = ONE_NEW_N(v->cx->scratch, GenParam, s->param_count + 1);
    GenReq *reqs = ONE_NEW_N(v->cx->scratch, GenReq, s->req_count + 1);
    uint32_t req_count = 0;
    for (uint32_t i = 0; i < s->param_count; i++) {
        params[i] = s->params[i];
        params[i].not_copyable = false;
    }
    for (uint32_t i = 0; i < s->req_count; i++) {
        if (s->reqs[i].kind == GEN_INVERSE && dcl_is_known(v->cx, s->reqs[i].proto, DCL_K_COPYABLE)) continue;
        reqs[req_count++] = s->reqs[i];
    }
    const GenSig *made = ty_sig(v->cx, s->depth_counts, s->depth_count, params, reqs, req_count);
    return made ? made : v->sig;
}

static IrValue *param(const IrB *b, uint32_t i) { return b->f->blocks.items[0]->params.items[i]; }

static const char *witness(const Value *v, RtSymKind kind) { return rt_symbol(v->em->rt, v->record, kind); }

/* ---- Values ---- */

static bool nothing_to_do(const Value *v, const Ty *t) {
    const TlClass c = tl_class(v->cx, t, v->sig);
    return c.known && c.trivial;
}

typedef enum Change { COPY = 0, TAKE, ASSIGN_COPY, ASSIGN_TAKE, DESTROY } Change;
static const uint32_t change_flags[] = {[COPY] = IR_F_INIT, [TAKE] = IR_F_TAKE | IR_F_INIT, [ASSIGN_COPY] = 0,
                                        [ASSIGN_TAKE] = IR_F_TAKE};

static bool change_fields(const Value *v, IrB *b, Change how, IrValue *to, IrValue *from, IrValue *metatype) {
    for (uint32_t i = 0; i < v->parts.count; i++) {
        const Ty *t = field_type(v, i);
        if (!t) return refuse(v, ONE_WHY_UNKNOWN, "the type of a stored property is not known");
        if (how == DESTROY && nothing_to_do(v, t)) continue;
        IrValue *into = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, field_pointer(v, b, to, metatype, i), t);
        if (how == DESTROY) {
            irb_destroy_addr(b, into);
            continue;
        }
        IrValue *out = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, field_pointer(v, b, from, metatype, i), t);
        irb_copy_addr(b, out, into, change_flags[how]);
    }
    return true;
}

static IrValue *case_part(IrB *b, IrOp op, IrValue *whole, const Dcl *which) {
    return irb_inst(b, op, &whole, 1, &(IrAttrs){.decl = which}, NULL, 0)->results[0];
}

/* Goes on behind the enum. The payload stays where it is: a tag that only the runtime can read is not part of it. */
static void change_case(const Value *v, IrB *b, Change how, IrValue *to, IrValue *from) {
    const uint32_t n = v->parts.count;
    IrCase *cases = ONE_NEW_N(v->cx->arena, IrCase, n + 1);
    IrSucc *succs = ONE_NEW_N(v->cx->arena, IrSucc, n + 1);
    IrBlock *done = irb_block(b);
    IrValue *whole = how == DESTROY ? to : from;
    for (uint32_t i = 0; i < n; i++) {
        cases[i].decl = v->parts.items[i];
        succs[i] = (IrSucc){.block = irb_block(b), .first = 1};
    }
    irb_inst(b, IR_SWITCH_ENUM_ADDR_OP, &whole, 1,
             &(IrAttrs){.cases = cases, .case_count = n, .succs = succs, .succ_count = n}, NULL, 0);
    for (uint32_t i = 0; i < n; i++) {
        const Dcl *c = v->parts.items[i];
        irb_at(b, succs[i].block);
        if (v->layouts[i]) {
            const IrOp op = how == DESTROY || how == TAKE || how == ASSIGN_TAKE ? IR_TAKE_ENUM_DATA_ADDR_OP : IR_ENUM_DATA_ADDR_OP;
            IrValue *payload = case_part(b, op, whole, c);
            if (how != DESTROY) irb_copy_addr(b, payload, case_part(b, IR_INIT_ENUM_DATA_ADDR_OP, to, c), change_flags[how]);
            else if (!nothing_to_do(v, payload->ty)) irb_destroy_addr(b, payload);
        }
        if (how != DESTROY) irb_inst(b, IR_INJECT_ENUM_ADDR_OP, &to, 1, &(IrAttrs){.decl = c}, NULL, 0);
        irb_br(b, done, NULL, 0);
    }
    irb_at(b, done);
}

static void change_enum(const Value *v, IrB *b, Change how, IrValue *to, IrValue *from) {
    IrValue *into = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, to, v->self);
    IrValue *out = from ? irb_cast(b, IR_POINTER_TO_ADDRESS_OP, from, v->self) : NULL;
    if (how != ASSIGN_COPY && how != ASSIGN_TAKE) {
        change_case(v, b, how, into, out);
        return;
    }
    IrBlock *differ = irb_block(b), *end = irb_block(b);
    irb_cond_br(b, call_builtin(b, "cmp_eq_RawPointer", v->i1, to, from), end, differ);
    irb_at(b, differ);
    change_case(v, b, DESTROY, into, NULL);
    change_case(v, b, how == ASSIGN_COPY ? COPY : TAKE, into, out);
    irb_br(b, end, NULL, 0);
    irb_at(b, end);
}

static bool has_deinit(const Value *v) { return v->record->has_deinit; }

/* A value that cannot be copied: what is taken over another one ends that first. Its deinit runs, here for the type itself and
 * in lw_ownership.c for its parts. */
static bool change_unique(const Value *v, IrB *b, Change how, IrValue *to, IrValue *from, IrValue *metatype) {
    IrValue *into = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, to, v->self);
    if (how == DESTROY && has_deinit(v)) {
        irb_destroy_addr(b, into);
    } else if (how == ASSIGN_TAKE) {
        irb_destroy_addr(b, into);
        irb_copy_addr(b, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, from, v->self), into, change_flags[TAKE]);
    } else if (is_enum(v)) {
        change_enum(v, b, how, to, from);
    } else if (!change_fields(v, b, how, to, from, metatype)) return false;
    return true;
}

/* (to, from, metadata) gives `to`; (value, metadata) for DESTROY. */
static bool write_change(const Value *v, RtSymKind kind, Change how) {
    IrB b;
    const Ty *const params[] = {v->raw, v->raw, v->meta};
    const bool two = how != DESTROY;
    const GenSig *generics = how == COPY || how == ASSIGN_COPY ? copy_sig(v) : v->sig;
    if (!open_with(v, witness(v, kind), generics, two ? params : params + 1, two ? 3 : 2, &v->raw, two ? 1 : 0, &b)) return false;
    IrValue *to = param(&b, 0), *from = two ? param(&b, 1) : NULL, *metatype = param(&b, two ? 2 : 1);
    const bool noncopy = v->record->not_copyable && !v->record->maybe_copyable;
    if (noncopy) { if (!change_unique(v, &b, how, to, from, metatype)) return false; }
    else if (is_enum(v)) change_enum(v, &b, how, to, from);
    else if (!change_fields(v, &b, how, to, from, metatype)) return false;
    irb_return(&b, two ? to : NULL);
    if (b.f->refused) return false;
    if (!noncopy) return true;
    return how == DESTROY ? lw_open_own_destroy(v->em->ir, b.f, v->self) : lw_open_destroys(v->em->ir, b.f);
}

/* ---- Extra values ---- */

/* As the emitter below gives it: which of the `count` values behind those of the type itself is stored, 0 for none. */
static IrValue *get_single(const Value *v, IrB *b, const Ty *type, IrValue *value, IrValue *count) {
    IrValue *const both[] = {value, count};
    return irb_builtin(b, "type: get_single", ty_substs_plain(v->cx, &type, 1), v->i32, both, 2);
}
static void store_single(const Value *v, IrB *b, const Ty *type, IrValue *value, IrValue *which, IrValue *count) {
    IrValue *const all[] = {value, which, count};
    irb_builtin(b, "type: store_single", ty_substs_plain(v->cx, &type, 1), NULL, all, 3);
}

static IrValue *extra_count(const Value *v, IrB *b, uint32_t index) {
    if (v->layouts[index]->fixed) return number(b, v->i32, v->layouts[index]->xi);
    const Ty *type = ty_metatype_as(v->cx, ty_metatype(v->cx, v->formal[index]), TY_META_THICK);
    IrValue *table = read_word(b, pointer_at(v, b, metadata_pointer(v, b, irb_metatype(b, type)), EV_VWT), v->raw);
    return read_word(b, pointer_at(v, b, table, EXTRA_COUNT), v->i32);
}

/* The runtime took the extra values of the first stored property that has the most. (value, count, metadata), and for
 * `store` (value, which, count, metadata). */
static bool extra_of_struct(const Value *v, IrB *b, bool store) {
    IrValue *value = param(b, 0), *count = param(b, store ? 2 : 1), *metatype = param(b, store ? 3 : 2);
    for (uint32_t i = 0; i < v->parts.count; i++) {
        const RtLayout *l = v->layouts[i];
        if (l->fixed && !l->xi) continue;
        const Ty *t = field_type(v, i);
        if (!t) return refuse(v, ONE_WHY_UNKNOWN, "the type of a stored property is not known");
        if (l->fixed && t->kind == TY_REF) {
            if (t->as.ref.kind != TY_REF_UNOWNED || l->xi != 1u)
                return refuse(v, ONE_WHY_TODO, "extra values of a weak or unowned reference");
            IrBlock *found = irb_block(b), *next = irb_block(b);
            irb_cond_br(b, call_builtin(b, "cmp_eq_Int32", v->i1, extra_count(v, b, i), count), found, next);
            irb_at(b, found);
            IrValue *word = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, field_pointer(v, b, value, metatype, i), v->i64);
            if (store) {
                IrBlock *clear = irb_block(b), *done = irb_block(b);
                irb_cond_br(b, call_builtin(b, "cmp_eq_Int32", v->i1, param(b, 1), number(b, v->i32, 1)), clear, done);
                irb_at(b, clear);
                irb_store(b, number(b, v->i64, 0), word, IR_F_TRIVIAL);
                irb_br(b, done, NULL, 0);
                irb_at(b, done);
                irb_return(b, NULL);
            } else {
                IrBlock *empty = irb_block(b), *full = irb_block(b);
                irb_cond_br(b, call_builtin(b, "cmp_eq_Int64", v->i1, irb_load(b, word, IR_F_TRIVIAL), number(b, v->i64, 0)),
                            empty, full);
                irb_at(b, empty);
                irb_return(b, number(b, v->i32, 1));
                irb_at(b, full);
                irb_return(b, number(b, v->i32, 0));
            }
            irb_at(b, next);
            continue;
        }
        IrBlock *found = irb_block(b), *next = irb_block(b);
        irb_cond_br(b, call_builtin(b, "cmp_eq_Int32", v->i1, extra_count(v, b, i), count), found, next);
        irb_at(b, found);
        IrValue *at = field_pointer(v, b, value, metatype, i);
        if (store) store_single(v, b, v->formal[i], at, param(b, 1), count);
        IrValue *answer = store ? NULL : get_single(v, b, v->formal[i], at, count);
        irb_return(b, answer);
        irb_at(b, next);
    }
    irb_return(b, store ? NULL : number(b, v->i32, 0));
    return true;
}

static uint32_t the_payload(const Value *v) {
    uint32_t i = 0;
    while (!v->layouts[i]) i++;
    return i;
}

/* The cases without payload have the first extra values of the payload; the others are those of the enum. */
static void extra_of_enum(const Value *v, IrB *b, bool store) {
    const uint32_t at = the_payload(v);
    IrValue *value = param(b, 0), *empties = number(b, v->i32, v->parts.count - 1), *all = extra_count(v, b, at);
    IrValue *which = store ? param(b, 1) : get_single(v, b, v->formal[at], value, all);
    IrBlock *none = irb_block(b), *some = irb_block(b);
    irb_cond_br(b, call_builtin(b, "cmp_ule_Int32", v->i1, which, store ? number(b, v->i32, 0) : empties), none, some);
    irb_at(b, none);
    if (store) store_single(v, b, v->formal[at], value, number(b, v->i32, 0), all);
    irb_return(b, store ? NULL : number(b, v->i32, 0));
    irb_at(b, some);
    IrValue *other = call_builtin(b, store ? "add_Int32" : "sub_Int32", v->i32, which, empties);
    if (store) store_single(v, b, v->formal[at], value, other, all);
    irb_return(b, store ? NULL : other);
}

static bool write_extra(const Value *v, const char *symbol, bool store) {
    IrB b;
    const Ty *const get[] = {v->raw, v->i32, v->meta}, *const put[] = {v->raw, v->i32, v->i32, v->meta};
    if (!open(v, symbol, store ? put : get, store ? 4 : 3, &v->i32, store ? 0 : 1, &b)) return false;
    if (is_enum(v)) extra_of_enum(v, &b, store);
    else if (!extra_of_struct(v, &b, store)) return false;
    return !b.f->refused;
}

/* The number of the case is that of the extra value of the payload. (value, metadata); (value, number, metadata) */
static bool write_case_number(const Value *v, bool store) {
    IrB b;
    const Ty *const get[] = {v->raw, v->meta}, *const put[] = {v->raw, v->i32, v->meta};
    const char *symbol = witness(v, store ? RT_SYM_WITNESS_INJECT : RT_SYM_WITNESS_GET_TAG);
    if (!open(v, symbol, store ? put : get, store ? 3 : 2, &v->i32, store ? 0 : 1, &b)) return false;
    const Ty *payload = v->formal[the_payload(v)];
    IrValue *empties = number(&b, v->i32, v->parts.count - 1);
    if (store) store_single(v, &b, payload, param(&b, 0), param(&b, 1), empties);
    irb_return(&b, store ? NULL : get_single(v, &b, payload, param(&b, 0), empties));
    return !b.f->refused;
}

/* ---- Completion ---- */

/* `part` is the type that the layout is of. */
static uint32_t layout_flags(const Value *v, const RtLayout *l, const Ty *part) {
    const TlClass is = part ? tl_class(v->cx, tl_lower(v->cx, part, tl_exact()), v->sig) : (TlClass){.copyable = true};
    const bool fits = l->size <= EV_BUFFER && l->align <= 8 && l->bitwise_takable;
    return (l->align - 1u) | (l->pod ? 0u : 0x10000u) | (fits ? 0u : 0x20000u) | (l->bitwise_takable ? 0u : 0x100000u) |
           (l->addressable ? 0x2000000u : 0u) | (is.copyable ? 0u : 0x800000u);
}

/* What the runtime wants to know of a type whose size is known here: size, stride, flags, number of extra values. */
static IrValue *known_layout(const Value *v, IrB *b, const RtLayout *l, const Ty *part) {
    const uint64_t size = l->size, stride = l->stride;
    const uint32_t flags = layout_flags(v, l, part), extra = l->xi;
    uint8_t *bytes = ONE_NEW_N(v->cx->arena, uint8_t, 24);
    for (int i = 0; i < 8; i++) {
        bytes[i] = (uint8_t)(size >> 8 * i);
        bytes[8 + i] = (uint8_t)(stride >> 8 * i);
        bytes[16 + i] = (uint8_t)((i < 4 ? flags : extra) >> 8 * (i & 3));
    }
    const TyElem words[] = {{.type = v->i64}, {.type = v->i64}, {.type = v->i64}};
    const char *name = one_printf(v->cx->arena, "l_one.layout.%x.%x.%x.%x", l->size, l->stride, flags, extra);
    IrGlobal *g = ir_global(v->em->ir, name, IR_PRIVATE, ty_tuple(v->cx, words, 3), NULL);
    if (!g) return NULL;
    g->is_static = g->is_let = true;
    g->is_declaration = false;
    g->bytes = bytes;
    g->byte_count = 24;
    return irb_inst(b, IR_ADDRESS_TO_POINTER_OP, (IrValue *const[]){irb_global_addr(b, g, false)}, 1, NULL, NULL, 0)->results[0];
}

static IrValue *part_layout(const Value *v, IrB *b, uint32_t index, IrValue *list) {
    if (v->layouts[index]->fixed) return known_layout(v, b, v->layouts[index], v->formal[index]);
    const Ty *const results[] = {v->raw, v->i64};
    const IrAttrs at = {.text = sv_from_cstr("type: state"), .subs = ty_substs_plain(v->cx, &v->formal[index], 1)};
    const IrInst *asked = irb_inst(b, IR_BUILTIN_OP, NULL, 0, &at, results, 2);
    if (asked->result_count != 2) return NULL;
    IrBlock *wait = irb_block(b), *go = irb_block(b);
    irb_cond_br(b, call_builtin(b, "cmp_ugt_Int64", v->i1, asked->results[1], number(b, v->i64, STATE_LAYOUT)), wait, go);
    irb_at(b, wait);                            /* the runtime comes back when the layout of that type is known */
    if (list) irb_dealloc_stack(b, list);
    irb_return_all(b, (IrValue *const[]){asked->results[0], number(b, v->i64, STATE_LAYOUT)}, 2);
    irb_at(b, go);
    return pointer_at(v, b, read_word(b, pointer_at(v, b, asked->results[0], EV_VWT), v->raw), TYPE_LAYOUT);
}

static void call_runtime(const Value *v, IrB *b, const char *name, IrValue *const *args, uint32_t count) {
    IrSlotTy in[5];
    for (uint32_t i = 0; i < count; i++) in[i] = (IrSlotTy){.ty = args[i]->ty, .conv = IR_IN_TRIVIAL};
    const IrSig sig = {.rep = IR_REP_THIN, .params = in, .param_count = count};
    IrFunc *f = ir_func(v->em->ir, name, IR_EXTERNAL, ir_sig(v->cx, &sig), NULL);
    if (f) irb_apply(b, irb_func_ref(b, f), NULL, args, count, 0);
    else b->f->refused = true;
}

/* (metadata) gives the metadata that has to be ready first, or null, and the state that it must reach. */
static bool write_completion(const Value *v) {
    IrB b;
    const Ty *const results[] = {v->raw, v->i64};
    if (!open(v, witness(v, RT_SYM_COMPLETION), &v->meta, 1, results, 2, &b)) return false;
    const uint32_t n = is_enum(v) ? v->payloads : v->parts.count;
    const bool single = is_enum(v) && n == 1;
    TyElem *pointers = ONE_NEW_N(v->cx->arena, TyElem, n + 1);
    for (uint32_t i = 0; i < n; i++) pointers[i] = (TyElem){.type = v->raw};
    IrValue *list = single ? NULL : irb_alloc_stack(&b, ty_tuple(v->cx, pointers, n), NULL), *last = NULL;
    for (uint32_t i = 0, k = 0; i < v->parts.count; i++) {
        if (!v->layouts[i]) continue;
        last = part_layout(v, &b, i, list);
        if (!last) return refuse(v, ONE_WHY_BUG, "the layout of a part");
        if (list) irb_store(&b, last, n == 1 ? list : irb_elem(&b, list, k), IR_F_TRIVIAL);
        k++;
    }
    IrValue *self = metadata_pointer(v, &b, param(&b, 0)), *zero = number(&b, v->i64, 0);
    IrValue *flags = v->sig ? zero : number(&b, v->i64, TABLE_IS_OWN);
    if (single) {
        call_runtime(v, &b, "swift_initEnumMetadataSinglePayload",
                     (IrValue *const[]){self, flags, last, number(&b, v->i64, v->parts.count - 1)}, 4);
    } else {
        IrValue *first = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &list, 1, NULL, NULL, 0)->results[0];
        IrValue *const args[] = {self, flags, number(&b, v->i64, n), first,
                                 is_enum(v) ? NULL : pointer_at(v, &b, self, offsets_at(v))};
        call_runtime(v, &b, is_enum(v) ? "swift_initEnumMetadataMultiPayload" : "swift_initStructMetadata", args,
                     is_enum(v) ? 4 : 5);
    }
    if (list) irb_dealloc_stack(&b, list);
    IrValue *none = irb_builtin(&b, "inttoptr_Int64", NULL, v->raw, &zero, 1);
    irb_return_all(&b, (IrValue *const[]){none, zero}, 2);
    return !b.f->refused;
}

/* ---- Classes ---- */

/* (metadata) gives what has to be ready first, as above. The runtime finds the superclass, whose state it answers with.
 * The metadata of a class that is not generic has its table of methods already. */
static bool write_class_completion(const Value *v, const RtClassMembers *members, RtClassForm form) {
    IrB b;
    const Ty *const results[] = {v->raw, v->i64};
    if (!open(v, witness(v, RT_SYM_COMPLETION), &v->meta, 1, results, 2, &b)) return false;
    const uint32_t own = v->record->is_default_actor ? 1u : 0u, n = own + v->parts.count, words = n ? n : 1;
    TyElem *pointers = ONE_NEW_N(v->cx->arena, TyElem, words);
    for (uint32_t i = 0; i < words; i++) pointers[i] = (TyElem){.type = v->raw};
    IrValue *list = irb_alloc_stack(&b, words == 1 ? v->raw : ty_tuple(v->cx, pointers, words), NULL);
    for (uint32_t i = 0; i < n; i++) {
        static const RtLayout storage = {.fixed = true, .size = 96, .stride = 96, .align = 16, .pod = true, .bitwise_takable = true};
        IrValue *layout = i < own ? known_layout(v, &b, &storage, NULL) : part_layout(v, &b, i - own, list);
        if (!layout) return refuse(v, ONE_WHY_BUG, "the layout of a stored property");
        irb_store(&b, layout, words == 1 ? list : irb_elem(&b, list, i), IR_F_TRIVIAL);
    }
    IrValue *self = metadata_pointer(v, &b, param(&b, 0));
    IrValue *first = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &list, 1, NULL, NULL, 0)->results[0];
    IrValue *own_part = self;
    if (!members->fixed) {
        IrGlobal *base = ir_global(v->em->ir, members->base + 1, IR_EXTERNAL, ty_builtin(v->cx, "Word"), NULL);
        if (!base) return refuse(v, ONE_WHY_BUG, "the variable with the bounds of the class");
        own_part = pointer_plus(&b, self, irb_load(&b, irb_global_addr(&b, base, false), IR_F_TRIVIAL));
    }
    const bool has_table = form == RT_CLASS_UPDATED || form == RT_CLASS_LINKED;
    IrValue *const args[] = {self, number(&b, v->i64, has_table ? HAS_TABLE : 0), number(&b, v->i64, n), first,
                             pointer_at(v, &b, own_part, members->field_offsets)};
    IrSlotTy in[5], out[2];
    for (uint32_t i = 0; i < 5; i++) in[i] = (IrSlotTy){.ty = args[i]->ty, .conv = IR_IN_TRIVIAL};
    for (uint32_t i = 0; i < 2; i++) out[i] = (IrSlotTy){.ty = results[i], .conv = IR_OUT_TRIVIAL};
    const IrSig sig = {.rep = IR_REP_THIN, .params = in, .param_count = 5, .results = out, .result_count = 2};
    IrFunc *runtime = ir_func(v->em->ir, form == RT_CLASS_UPDATED ? "swift_updateClassMetadata2" : "swift_initClassMetadata2", IR_EXTERNAL, ir_sig(v->cx, &sig), NULL);
    if (!runtime) return false;
    IrValue *const all[] = {irb_func_ref(&b, runtime), args[0], args[1], args[2], args[3], args[4]};
    const IrInst *call = irb_inst(&b, IR_APPLY_OP, all, 6, &(IrAttrs){0}, NULL, 0);
    irb_dealloc_stack(&b, list);
    irb_return_all(&b, call->results, 2);
    return !b.f->refused;
}

/* (object) */
static bool write_destroyer(const Value *v, const char *symbol, IrRep rep, IrLinkage linkage) {
    IrB b;
    const IrSlotTy object = {.ty = v->self, .conv = IR_IN_GUARANTEED};
    const IrSig sig = {.rep = rep, .generics = v->sig, .params = &object, .param_count = 1};
    if (!open_as(v, symbol, linkage, &sig, &b)) return false;
    const Dcl *link = ir_list_link(v->cx, &v->parts, v->self, v->sig);
    for (uint32_t i = 0; i < v->parts.count; i++) {
        if (v->parts.items[i] == link) continue;
        const Ty *t = field_type(v, i);
        if (!t) return refuse(v, ONE_WHY_UNKNOWN, "the type of a stored property is not known");
        if (!nothing_to_do(v, t)) irb_destroy_addr(&b, irb_field(&b, param(&b, 0), v->parts.items[i]));
    }
    if (link && !irb_destroy_list(&b, link, param(&b, 0))) return refuse(v, ONE_WHY_UNKNOWN, "the cases of Optional are not known");
    irb_return(&b, NULL);
    return !b.f->refused && lw_open_destroys(v->em->ir, b.f);
}

/* ---- The type ---- */

static bool describe(Value *v) {
    RtEmit *rt = v->em->rt;
    const RtDecl *d = v->record;
    const bool is_class = d->kind == RT_DECL_CLASS;
    if (!is_class && d->maybe_copyable && d->has_deinit) return refuse(v, ONE_WHY_TODO, "a type that can be copied for some arguments and has a deinit");
    if (!dcl_sig(v->cx, v->decl, &v->sig)) return refuse(v, ONE_WHY_UNKNOWN, "its parameters are not known");
    v->self = dcl_self_type(v->cx, v->decl);
    if (!ty_known(v->self)) return refuse(v, ONE_WHY_UNKNOWN, "its own type is not known");
    v->self = ty_reduce(v->cx, v->self, v->sig);
    v->meta = metatype_of(v);
    if (!(is_enum(v) ? dcl_cases : dcl_fields)(v->cx, v->decl, &v->parts) ||
        v->parts.count != (is_enum(v) ? d->ncases : d->nfields)) return refuse(v, ONE_WHY_UNKNOWN, "its parts are not known");
    v->layouts = ONE_NEW_N(v->cx->arena, const RtLayout *, v->parts.count + 1);
    v->formal = ONE_NEW_N(v->cx->arena, const Ty *, v->parts.count + 1);
    for (uint32_t i = 0; i < v->parts.count; i++) {
        if (is_enum(v) && !d->cases[i].payload) continue;
        const bool boxed = is_enum(v) && d->cases[i].indirect;
        v->formal[i] = boxed ? ty_builtin(v->cx, "NativeObject") : ty_of_member(v->cx, v->self, v->parts.items[i], v->sig);
        if (!ty_known(v->formal[i])) return refuse(v, ONE_WHY_UNKNOWN, "the type of a part is not known");
        const RtType box = {.kind = RT_TY_BUILTIN, .name = "Bo"};
        const RtLayout *l = is_enum(v) ? rt_layout(rt, boxed ? &box : d->cases[i].payload, &d->sig) : rt_field_layout(rt, d, i);
        if (!l) return refuse(v, ONE_WHY_UNKNOWN, rt->error ? rt->error : "the layout of a part is not known");
        if (is_enum(v) && l->fixed && !l->size) continue;       /* as a case without payload */
        RtLayout *kept = ONE_NEW(v->cx->arena, RtLayout);
        *kept = *l;
        v->layouts[i] = kept;
        v->payloads++;
    }
    return is_class || v->is_fixed || v->payloads || refuse(v, ONE_WHY_BUG, "nothing in it depends on the parameters");
}

static Value value_of(EmModule *em, const RqItem *item, const RtDecl *d) {
    OneCx *cx = em->cx;
    return (Value){.em = em, .cx = cx, .item = item, .decl = item->key.decl, .record = d, .raw = ty_builtin(cx, "RawPointer"),
                   .i64 = ty_builtin(cx, "Int64"), .i32 = ty_builtin(cx, "Int32"), .i1 = ty_builtin(cx, "Int1")};
}

/* rt_emit_class destroys fields one by one and runs no deinit: it cannot let go of a list, nor of what cannot be copied. */
static bool has_special_fields(const Value *v) {
    const GenSig *sig;
    const Ty *self = dcl_self_type(v->cx, v->decl);
    DclList fields;
    if (!ty_known(self) || !dcl_sig(v->cx, v->decl, &sig) || !dcl_fields(v->cx, v->decl, &fields)) return false;
    self = ty_reduce(v->cx, self, sig);
    for (uint32_t i = 0; i < fields.count; i++) {
        const Ty *t = ty_of_member(v->cx, self, fields.items[i], sig);
        const TlClass is = tl_class(v->cx, tl_lower(v->cx, t, tl_of_decl(v->cx, fields.items[i])), sig);
        if (is.known && !is.copyable) return true;
    }
    return ir_list_link(v->cx, &fields, self, sig);
}

bool rec_class_functions(EmModule *em, const RqItem *item, const RtDecl *d, const char *objc_destroyer, bool *wrote_destroyer) {
    Value v = value_of(em, item, d);
    const char *destroyer = NULL;
    RtClassForm form;
    if (!rt_class_form(em->rt, d, &form) || !rt_field_destroyer(em->rt, d, &destroyer))
        return refuse(&v, ONE_WHY_UNKNOWN, em->rt->error);
    if (rt_has_fixed_places(em->rt, d) && !has_special_fields(&v)) destroyer = NULL;       /* rt_emit_class writes it */
    *wrote_destroyer = destroyer != NULL;
    const IrLinkage linkage = d->access < RT_ACCESS_INTERNAL ? IR_PRIVATE : IR_HIDDEN;
    if (form == RT_CLASS_WHOLE && !objc_destroyer && !destroyer) return true;
    if (!describe(&v)) return false;
    if (objc_destroyer && !write_destroyer(&v, objc_destroyer, IR_REP_THIN, linkage)) return false;
    if (destroyer && !write_destroyer(&v, destroyer, IR_REP_METHOD, linkage)) return false;
    if (form == RT_CLASS_WHOLE) return true;
    const RtClassMembers *members = rt_class_members(em->rt, d);
    if (!members) return refuse(&v, ONE_WHY_UNKNOWN, em->rt->error);
    return write_class_completion(&v, members, form);
}

bool rec_value_functions(EmModule *em, const RqItem *item, const RtDecl *d, RecExtra *extra) {
    OneCx *cx = em->cx;
    Value v = value_of(em, item, d);
    if (!describe(&v)) return false;
    const bool noncopy = d->not_copyable && !d->maybe_copyable;
    if (!noncopy && (!write_change(&v, RT_SYM_WITNESS_COPY, COPY) ||
                     !write_change(&v, RT_SYM_WITNESS_ASSIGN_COPY, ASSIGN_COPY))) return false;
    if (!write_change(&v, RT_SYM_WITNESS_DESTROY, DESTROY) || !write_change(&v, RT_SYM_WITNESS_TAKE, TAKE) ||
        !write_change(&v, RT_SYM_WITNESS_ASSIGN_TAKE, ASSIGN_TAKE) || !write_completion(&v)) return false;
    *extra = (RecExtra){0};
    if (is_enum(&v) && v.payloads > 1) return true;             /* the runtime has functions for all such enums */
    const char *name = rt_symbol(em->rt, d, RT_SYM_VALUE_WITNESSES);
    if (!name) return refuse(&v, ONE_WHY_UNKNOWN, "a name is not known");
    extra->get = one_printf(cx->arena, "_l_one.get_extra.%s", name + 1);
    extra->store = one_printf(cx->arena, "_l_one.store_extra.%s", name + 1);
    if (!write_extra(&v, extra->get, false) || !write_extra(&v, extra->store, true)) return false;
    return !is_enum(&v) || (write_case_number(&v, false) && write_case_number(&v, true));
}

bool rec_unique_functions(EmModule *em, const RqItem *item, const RtDecl *d, const RtLayout *l) {
    if (!d->not_copyable || d->maybe_copyable || l->pod) return true;
    Value v = value_of(em, item, d);
    v.is_fixed = true;
    return describe(&v) && write_change(&v, RT_SYM_WITNESS_DESTROY, DESTROY) &&
           (l->bitwise_takable || write_change(&v, RT_SYM_WITNESS_TAKE, TAKE)) &&
           write_change(&v, RT_SYM_WITNESS_ASSIGN_TAKE, ASSIGN_TAKE);
}

/* ---- The instructions that only these functions have ---- */

static const Ty *asked_type(EmFn *e, const IrInst *i) {
    const Substs *s = i->at.subs;
    if (s && s->types && ty_known(s->types[0])) return s->types[0];
    em_refuse(e, ONE_WHY_BUG, ONE_CAP_GENERIC_TYPES, i, "a question about no type");
    return NULL;
}

/* The metadata, and how far it is, without waiting for it. */
bool em_builtin_TYPE_STATE(EmFn *e, const IrInst *i) {
    const Ty *t = asked_type(e, i);
    if (!t || !em_metadata_state(e, t, ASK_LAYOUT_NOW)) return false;
    em_put(e, 0, i->results[0]);
    em_put(e, 1, i->results[1]);
    return em_ok(e);
}

/* (value, count) */
bool em_builtin_TYPE_GET_SINGLE(EmFn *e, const IrInst *i) {
    const Ty *t = asked_type(e, i);
    if (!t || !em_metadata(e, 2, t)) return false;
    em_get(e, 0, i->operands[0]);
    em_get(e, 1, i->operands[1]);
    ev_call_witness(e, 2, EV_VW_GET_SINGLE);
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

/* (value, which, count) */
bool em_builtin_TYPE_STORE_SINGLE(EmFn *e, const IrInst *i) {
    const Ty *t = asked_type(e, i);
    if (!t || !em_metadata(e, 3, t)) return false;
    for (int k = 0; k < 3; k++) em_get(e, k, i->operands[k]);
    ev_call_witness(e, 3, EV_VW_STORE_SINGLE);
    return em_ok(e);
}
