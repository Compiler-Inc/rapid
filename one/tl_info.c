/*
 * tl_info.c: sizes, offsets, how an enum tells its cases apart, and what a value consists of.
 */
#include "tl_priv.h"

/* The only file of tl_* that looks at the records of the runtime: rt_layout knows all sizes. */
#include "rt_source.h"
#include "../compiler/conf_synth.h"
#include "sdk_image.h"
#include "sym_rt.h"

/* ---- Parts ---- */

typedef struct Parts { const Ty *const *types; uint32_t count; bool known; } Parts;

/* A field is stored under the abstraction of its declaration: `var f: (T) -> Void` of a Box<Int> takes an address. */
const Ty *tl_field_type(OneCx *cx, const Ty *t, const Dcl *field, const GenSig *in) {
    DclStorage storage;
    const Ty *type = ty_of_member(cx, t, field, in);
    if (!ty_known(type) || !dcl_storage(cx, field, &storage)) return ty_unknown(cx);
    if (storage.is_ref) return ty_ref(cx, storage.ref, type);
    TlPattern p = tl_of_decl(cx, field);
    return tl_lower(cx, type, p.orig && ty_is_dependent(p.orig) ? p : (TlPattern){NULL, in, false});
}

static bool struct_parts(OneCx *cx, const Ty *t, const GenSig *in, Parts *out) {
    DclList fields;
    if (!dcl_fields(cx, t->as.nominal.decl, &fields)) return false;
    const Ty **types = ONE_NEW_N(cx->module->arena, const Ty *, fields.count ? fields.count : 1u);
    for (uint32_t i = 0; i < fields.count; i++) {
        types[i] = tl_field_type(cx, t, fields.items[i], in);
        if (!ty_known(types[i])) return false;
    }
    *out = (Parts){types, fields.count, true};
    return true;
}

static bool tuple_parts(OneCx *cx, const Ty *t, Parts *out) {
    const Ty **types = ONE_NEW_N(cx->module->arena, const Ty *, t->as.tuple.count ? t->as.tuple.count : 1u);
    for (uint32_t i = 0; i < t->as.tuple.count; i++) types[i] = t->as.tuple.elems[i].type;
    *out = (Parts){types, t->as.tuple.count, true};
    return true;
}

static bool find_parts(OneCx *cx, const Ty *t, const GenSig *in, Parts *out) {
    TlClass k = tl_class(cx, t, in);
    if (!k.known || k.address_only) return false;
    if (ty_is(t, TY_TUPLE)) return tuple_parts(cx, t, out);
    const Dcl *d = ty_decl(t);
    if (ty_is(t, TY_NOMINAL) && d->kind == DCL_STRUCT) return struct_parts(cx, t, in, out);
    *out = (Parts){NULL, 0, true};
    return true;
}

bool tl_parts(OneCx *cx, const Ty *lowered, const GenSig *in, const Ty *const **types, uint32_t *count) {
    Parts parts = {0};
    if (!ty_known(lowered)) return false;
    if (!tl_may_keep(lowered)) {
        find_parts(cx, lowered, in, &parts);
    } else {
        if (!ty_is_dependent(lowered)) in = NULL;
        TlKey key = {TL_KEY_PARTS, lowered, in, NULL, NULL};
        bool known;
        const void **place = tl_remember(cx, key, &known);
        if (known && *place) {
            parts = *(const Parts *)*place;
        } else {
            find_parts(cx, lowered, in, &parts);
            Parts *kept = ONE_NEW(cx->module->arena, Parts);
            *kept = parts;
            *tl_remember(cx, key, &known) = kept;
        }
    }
    *types = parts.types;
    *count = parts.count;
    return parts.known;
}

/* ---- A formal type with the same layout ---- */

static const Ty *plain_function(OneCx *cx, IrRep rep) {
    TyFunc f = {.result = ty_void(cx), .escaping = true};
    f.rep = rep == IR_REP_THICK ? TY_REP_THICK : rep == IR_REP_BLOCK ? TY_REP_BLOCK : rep == IR_REP_C ? TY_REP_C : TY_REP_THIN;
    return ty_func(cx, &f);
}

/* Thin metatypes have no bits. The others are one word, which is never zero, as the metadata of a formal metatype says. */
static const Ty *formal_metatype(OneCx *cx, const Ty *t) {
    if (t->meta == TY_META_THIN) return ty_void(cx);
    return ty_is(t, TY_METATYPE) ? ty_metatype_exact(cx, t->as.inner) : ty_metatype(cx, t->as.inner);
}

const Ty *tl_layout_type(OneCx *cx, const Ty *lowered) {
    if (!ty_known(lowered)) return ty_unknown(cx);
    if (!(lowered->flags & TY_HAS_LOWERED)) return lowered;
    const Ty *wrapped = ty_wrapped(cx, lowered);
    if (wrapped) {
        const Ty *inner = tl_layout_type(cx, wrapped);
        return ty_known(inner) ? ty_optional(cx, inner) : inner;
    }
    if (ty_is(lowered, TY_LFUNC)) return plain_function(cx, lowered->as.lfunc->rep);
    if (ty_is(lowered, TY_METATYPE) || ty_is(lowered, TY_EXIST_META)) return formal_metatype(cx, lowered);
    if (ty_is(lowered, TY_PACK_EXPANSION)) {
        const Ty *pattern = tl_layout_type(cx, lowered->as.inner);
        return ty_known(pattern) ? ty_pack_expansion_over(cx, pattern, lowered->as.repeat_pack) : pattern;
    }
    if (!ty_is(lowered, TY_TUPLE)) return ty_unknown(cx);
    uint32_t count = lowered->as.tuple.count;
    TyElem *elems = ONE_NEW_N(cx->arena, TyElem, count ? count : 1u);
    for (uint32_t i = 0; i < count; i++) {
        elems[i] = lowered->as.tuple.elems[i];
        elems[i].type = tl_layout_type(cx, elems[i].type);
    }
    return ty_tuple(cx, elems, count);
}

/* ---- Layouts ----
 * All sizes come from rt_layout, which also writes the runtime's records: one set of rules. It takes formal types, so a
 * lowered type goes there as tl_layout_type says. */

typedef struct Laid {
    RtEmit *rt;                        /* only its arena and the cache of rt_layout are used */
    const RtType *type;
    const RtGenericSig *sig;
    const RtLayout *layout;
} Laid;

static RtEmit *layouts(OneCx *cx) {
    void **place = tl_layout_state(cx);
    if (!*place) {
        RtEmit *rt = ONE_NEW(cx->module->arena, RtEmit);
        rt->arena = cx->module->arena;
        rt->minos = cx->options->min_os;
        *place = rt;
    }
    sym_rt_members(cx, *place);
    sym_rt_names(cx, *place);
    ((RtEmit *)*place)->error = NULL;       /* of a type before this one; that one is remembered as refused */
    return *place;
}

typedef ONE_VEC(const Ty *) TyVec;

/* The opened types and pack elements in `t`. False: some may be where this does not look. */
static bool collect_open(OneCx *cx, const Ty *t, TyVec *out) {
    if (tl_may_keep(t)) return true;
    switch (t->kind) {
    case TY_OPENED:
        if (!collect_open(cx, t->as.opened.exist, out)) return false;
        /* fall through */
    case TY_PACK_ELEMENT:
        for (uint32_t i = 0; i < out->count; i++) if (out->items[i] == t) return true;
        *ONE_PUSH(cx->arena, out) = t;
        return true;
    case TY_ASSOC: return collect_open(cx, t->as.assoc.base, out);
    case TY_METATYPE:
    case TY_EXIST_META:
    case TY_PACK_EXPANSION: return collect_open(cx, t->as.inner, out);
    case TY_NOMINAL:
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) {
            if (!collect_open(cx, t->as.nominal.args[i], out)) return false;
        }
        return true;
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            if (!collect_open(cx, t->as.tuple.elems[i].type, out)) return false;
        }
        return true;
    case TY_OPAQUE: {
        const Substs *subs = t->as.opaque.subs;
        for (uint32_t i = 0; subs && subs->sig && i < subs->sig->param_count; i++) {
            if (!collect_open(cx, subs->types[i], out)) return false;
        }
        return true;
    }
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; i++) {
            if (!collect_open(cx, t->as.pack.elems[i], out)) return false;
        }
        return true;
    case TY_FUNC: {
        const TyFunc *f = &t->as.func;
        for (uint32_t i = 0; i < f->param_count; i++) {
            if (!collect_open(cx, f->params[i].type, out)) return false;
        }
        if (!collect_open(cx, f->result, out)) return false;
        if (f->thrown && !collect_open(cx, f->thrown, out)) return false;
        if (f->global_actor && !collect_open(cx, f->global_actor, out)) return false;
        return true;
    }
    case TY_EXIST:
        if (t->as.exist.superclass && !collect_open(cx, t->as.exist.superclass, out)) return false;
        for (uint32_t i = 0; i < t->as.exist.req_count; i++) {
            if (t->as.exist.reqs[i].type && !collect_open(cx, t->as.exist.reqs[i].type, out)) return false;
        }
        return true;
    default: return false;
    }
}

static bool lay_out(OneCx *cx, const Ty *lowered, const GenSig *sig, Laid *out) {
    const Ty *formal = tl_without_self(cx, tl_layout_type(cx, lowered));        /* Self is laid out as its class is */
    TyVec open = {0};
    *out = (Laid){.rt = layouts(cx)};
    if (!ty_known(formal) || !collect_open(cx, formal, &open)) return false;
    /* A concrete layout is shared by every caller, including callers with no generic signature. */
    if (!ty_is_dependent(formal)) sig = NULL;
    out->type = sym_rt_type(cx, formal, sig, open.items, open.count);
    if (sig || open.count) out->sig = sym_rt_sig(cx, sig, open.items, open.count);
    if (out->type) out->type = rt_held_type(out->rt, out->type);        /* a thin metatype is no part of `formal` */
    if (!out->type || ((sig || open.count) && !out->sig)) return false;
    /* The records number opened types as parameters, `sig` does not. */
    const GenSig *previous = sym_rt_members_in(cx, open.count ? NULL : sig);
    out->layout = rt_layout(out->rt, out->type, out->sig);
    sym_rt_members_in(cx, previous);
    return out->layout != NULL;
}

/* ---- Types that exist only in code ---- */

static TlInfo of_size(TlClass k, uint32_t size, uint64_t extra) {
    return (TlInfo){.is = k, .fixed = true, .takable = true, .size = size, .stride = size, .align = size,
                    .extra_inhabitants = extra};
}

/* Pointers to objects, functions and metadata are never so small. */
#define POINTER_EXTRA 0x7FFFFFFFu

/* "Int64" is 64; false for other names. */
static bool bits_in_name(StrView name, const char *prefix, uint32_t *bits) {
    if (!sv_starts_with_cstr(name, prefix)) return false;
    *bits = 0;
    uint32_t start = sv_from_cstr(prefix).len;
    for (uint32_t i = start; i < name.len; i++) {
        if (name.ptr[i] < '0' || name.ptr[i] > '9' || *bits > 4096) return false;
        *bits = *bits * 10u + (uint32_t)(name.ptr[i] - '0');
    }
    return name.len > start && *bits;
}

/* ---- Builtin types ---- */

/* The smallest power of two that is not less. */
static uint32_t power_of_two(uint32_t n) {
    uint32_t p = 1;
    while (p < n) p *= 2u;
    return p;
}

/* A number of `bits` bits: what is left of its bytes gives extra values. */
static TlInfo number_info(TlClass k, uint32_t bits) {
    const uint32_t size = power_of_two((bits + 7u) / 8u);
    uint64_t extra = size > 4 ? POINTER_EXTRA : ((uint64_t)1 << size * 8u) - ((uint64_t)1 << bits);
    if (bits == size * 8u) extra = 0;
    TlInfo info = of_size(k, size, extra < POINTER_EXTRA ? extra : POINTER_EXTRA);
    if (size > 16) info.align = 16;
    return info;
}

/* "Vec4xInt32": lanes one behind the other, aligned as one lane; three take the room of four. */
static bool vector_info(StrView name, TlClass k, TlInfo *out) {
    uint32_t lanes, bits = 64, at = 0;
    while (at < name.len && name.ptr[at] != 'x') at++;
    if (at == name.len) return false;
    const StrView count = {name.ptr, at}, lane = {name.ptr + at + 1, name.len - at - 1};
    if (!bits_in_name(count, "Vec", &lanes)) return false;
    if (!sv_eq_cstr(lane, "RawPointer") && !bits_in_name(lane, "Int", &bits) && !bits_in_name(lane, "FPIEEE", &bits)) return false;
    *out = number_info(k, bits);
    out->size = out->stride = power_of_two(lanes * out->size);
    out->extra_inhabitants = 0;
    return true;
}

static bool builtin_info(const Ty *t, TlClass k, TlInfo *out) {
    static const struct { const char *name; uint32_t size, align; uint64_t extra; } others[] = {
        {"Word", 8, 8, 0}, {"PackIndex", 8, 8, 0}, {"RawPointer", 8, 8, 1},
        {"NativeObject", 8, 8, POINTER_EXTRA}, {"AnyObject", 8, 8, POINTER_EXTRA}, {"UnknownObject", 8, 8, POINTER_EXTRA},
        {"BridgeObject", 8, 8, POINTER_EXTRA}, {"RawUnsafeContinuation", 8, 8, POINTER_EXTRA}, {"Job", 8, 8, POINTER_EXTRA},
        {"IntLiteral", 16, 8, POINTER_EXTRA},              /* pointer to the words, and flags */
        {"Executor", 16, 8, POINTER_EXTRA},                /* object and witness table */
        {"ImplicitActor", 16, 8, 0},                       /* the same, marked; no Optional of it can be written */
        {"DefaultActorStorage", 96, 16, 0},
    };
    StrView name = t->as.builtin;
    uint32_t bits;
    if (bits_in_name(name, "Int", &bits) || bits_in_name(name, "FPIEEE", &bits)) {
        *out = number_info(k, bits);
        return true;
    }
    if (vector_info(name, k, out)) return true;
    for (size_t i = 0; i < sizeof others / sizeof *others; i++) {
        if (!sv_eq_cstr(name, others[i].name)) continue;
        *out = of_size(k, others[i].size, others[i].extra);
        out->align = others[i].align;
        out->takable = !k.address_only;
        return true;
    }
    return false;
}

/* Behind the reference in a value of an existential type lie its witness tables. */
static bool with_tables(const Ty *exist, uint32_t *bytes) {
    if (!ty_is(exist, TY_EXIST)) return false;
    for (uint32_t i = 0; i < exist->as.exist.proto_count; ++i) {
        if (exist->as.exist.protos[i]->flags & (DCL_F_MARKER | DCL_F_OBJC)) continue;
        if (*bytes > UINT32_MAX - 8) return false;
        *bytes += 8;
    }
    return true;
}

/* Layout of the reference, independent of the layout of the instance.
 * The protocol list is already minimal and in witness table order.
 * Spare bits for an enum still come from the runtime layout of its cases. */
static bool reference_info(const Ty *t, TlClass k, TlInfo *out) {
    if (k.single_ref) {
        *out = of_size(k, 8, POINTER_EXTRA);
        return true;
    }
    const Ty *exist = NULL;
    if (ty_is(t, TY_METATYPE) || ty_is(t, TY_EXIST_META)) {
        if (t->meta == TY_META_THIN && ty_is(t, TY_METATYPE)) {
            *out = (TlInfo){.is = k, .fixed = true, .takable = true, .stride = 1, .align = 1};
            return true;
        }
        if (t->meta != TY_META_THICK && t->meta != TY_META_OBJC) return false;
        if (ty_is(t, TY_EXIST_META)) for (exist = t->as.inner; ty_is(exist, TY_EXIST_META);) exist = exist->as.inner;
    } else if (ty_is(t, TY_EXIST) && !k.address_only) {
        /* A loadable existential without a class constraint is the
         * single reference to an error box. Its metatype has a table. */
        if (t->as.exist.any_object || t->as.exist.superclass) exist = t;
    } else return false;
    uint32_t bytes = 8;
    if (exist && !with_tables(exist, &bytes)) return false;
    *out = of_size(k, bytes, POINTER_EXTRA);
    out->align = 8;
    return true;
}

/* A weak reference is registered with its address, and so is an unowned one if Objective-C may count the object. */
static bool code_only_info(const Ty *t, TlClass k, TlInfo *out) {
    if (ty_is(t, TY_BUILTIN)) return builtin_info(t, k, out);
    if (reference_info(t, k, out)) return true;
    if (!ty_is(t, TY_REF)) return false;
    const Ty *to = t->as.ref.type;
    while (ty_is(to, TY_NOMINAL) && to->as.nominal.decl->kind == DCL_ENUM && to->as.nominal.arg_count == 1) to = to->as.nominal.args[0];
    uint32_t bytes = 8;
    if (ty_is(to, TY_EXIST) && !with_tables(to, &bytes)) return false;
    *out = of_size(k, bytes, 0);
    out->align = 8;
    out->takable = !k.address_only;
    return true;
}

/* ---- tl_info ---- */

/* A block on the stack: a header of 32 bytes, then what it captures. It is copied by the runtime, never by its bits. */
static void block_info(OneCx *cx, const Ty *t, const GenSig *sig, TlInfo *out) {
    const TlInfo *held = tl_info(cx, t->as.inner, sig);
    out->is.known = held->is.known && (!held->fixed || held->size < UINT32_MAX / 2u);
    if (!out->is.known || !held->fixed) return;
    out->fixed = true;
    out->align = held->align > 8 ? held->align : 8;
    out->size = (32u + held->align - 1u) / held->align * held->align + held->size;
    out->stride = (out->size + out->align - 1u) / out->align * out->align;
}

static void find_info(OneCx *cx, const Ty *t, const GenSig *sig, TlInfo *out) {
    *out = (TlInfo){.is = tl_class(cx, t, sig)};
    if (!out->is.known || code_only_info(t, out->is, out)) return;
    if (ty_is(t, TY_BLOCK_STORAGE)) {
        block_info(cx, t, sig, out);
        return;
    }
    const Dcl *d = ty_is(t, TY_NOMINAL) ? t->as.nominal.decl : NULL;
    out->raw_layout = d && (d->flags & DCL_F_RAW_LAYOUT);
    Laid l;
    if (!lay_out(cx, t, sig, &l)) {
        out->is.known = false;         /* not the same as a size that only the runtime knows */
        return;
    }
    out->addressable = l.layout->addressable;
    if (!l.layout->fixed) return;
    out->fixed = true;
    out->takable = l.layout->bitwise_takable;
    out->size = l.layout->size;
    out->stride = l.layout->stride;
    out->align = l.layout->align;
    out->extra_inhabitants = l.layout->xi;
}

/* An answer for a type that is kept with the module, or made new for one that belongs to a function. */
typedef void (*FindAnswer)(OneCx *cx, const Ty *t, const GenSig *sig, void *out);

static const void *answer(OneCx *cx, uint32_t what, const Ty *t, const GenSig *sig, size_t size, FindAnswer find) {
    if (!tl_may_keep(t)) {
        void *out = one_alloc(cx->arena, size);
        find(cx, t, sig, out);
        return out;
    }
    if (!ty_is_dependent(t)) sig = NULL;
    TlKey key = {what, t, sig, NULL, NULL};
    bool known;
    const void **place = tl_remember(cx, key, &known);
    if (known) return *place;
    void *out = one_alloc(cx->module->arena, size);
    *place = out;                      /* all zero, "not known", for whoever asks on the way */
    find(cx, t, sig, out);
    return out;
}

static void find_info_answer(OneCx *cx, const Ty *t, const GenSig *sig, void *out) { find_info(cx, t, sig, out); }

const TlInfo *tl_info(OneCx *cx, const Ty *lowered, const GenSig *sig) {
    static const TlInfo nothing;
    if (!ty_known(lowered)) return &nothing;
    return answer(cx, TL_KEY_INFO, lowered, sig, sizeof(TlInfo), find_info_answer);
}

const char *tl_info_gap(OneCx *cx, const Ty *t, const GenSig *sig) {
    Laid l;
    if (!ty_known(t)) return "the type is not known";
    if (!tl_class(cx, t, sig).known) return "what kind of value it is, is not known";
    if (lay_out(cx, t, sig, &l)) return "no layout for this kind of type";
    if (l.type && l.rt->error) return l.rt->error;
    return ty_known(tl_layout_type(cx, t)) ? sym_rt_why(cx) : "a part of the type is not known";
}

/* Offsets of fields or elements. `items` NULL: not known. */
typedef struct Offsets { const uint32_t *items; uint32_t count; } Offsets;

/* A library type whose size comes from a table: its fields lie one after the other, and must end where it ends. */
static bool place_fields(OneCx *cx, const Ty *t, const GenSig *in, uint32_t size, Offsets *out) {
    const Ty *const *parts;
    uint32_t count, end = 0;
    if (!tl_parts(cx, t, in, &parts, &count)) return false;
    uint32_t *offsets = ONE_NEW_N(tl_may_keep(t) ? cx->module->arena : cx->arena, uint32_t, count + 1u);
    for (uint32_t i = 0; i < count; i++) {
        const TlInfo *part = tl_info(cx, parts[i], in);
        if (!part->is.known || !part->fixed || part->size > UINT32_MAX / 2u - end) return false;
        offsets[i] = (end + part->align - 1u) / part->align * part->align;
        end = offsets[i] + part->size;
    }
    *out = (Offsets){offsets, count};
    return end == size;
}

static void find_offsets(OneCx *cx, const Ty *t, const GenSig *in, void *place) {
    Offsets *out = place;
    Laid l;
    if (!lay_out(cx, t, in, &l) || !l.layout->fixed) return;
    size_t count = ty_is(t, TY_TUPLE) ? l.type->nelems : l.type->decl->nfields;
    if (l.layout->offsets) *out = (Offsets){l.layout->offsets, (uint32_t)count};
    else if (!place_fields(cx, t, in, l.layout->size, out)) *out = (Offsets){NULL, 0};
}

typedef struct FieldNumber { const Dcl *type; uint32_t index; } FieldNumber;

/* The number of a field among those of its type. All fields of the type are remembered with the first one. */
static bool number_of_field(OneCx *cx, const Dcl *type, const Dcl *field, uint32_t *index) {
    bool known;
    const FieldNumber *found = *tl_remember(cx, (TlKey){.what = TL_KEY_FIELD, .a = field}, &known);
    if (!found) {
        DclList fields;
        if (!dcl_fields(cx, type, &fields)) return false;
        FieldNumber *all = ONE_NEW_N(cx->module->arena, FieldNumber, fields.count ? fields.count : 1u);
        for (uint32_t i = 0; i < fields.count; i++) {
            all[i] = (FieldNumber){type, i};
            *tl_remember(cx, (TlKey){.what = TL_KEY_FIELD, .a = fields.items[i]}, &known) = &all[i];
        }
        found = *tl_remember(cx, (TlKey){.what = TL_KEY_FIELD, .a = field}, &known);
    }
    if (!found || found->type != type) return false;
    *index = found->index;
    return true;
}

/* The fields of an object lie where its class record says: for those the answer is that the runtime knows. */
bool tl_field_offset(OneCx *cx, const Ty *aggregate, const Dcl *field, uint32_t index, const GenSig *in,
                     uint32_t *offset) {
    if (!ty_known(aggregate)) return false;
    const Dcl *d = ty_is(aggregate, TY_NOMINAL) ? aggregate->as.nominal.decl : NULL;
    if (d && d->kind == DCL_ENUM) {
        *offset = 0;
        return true;
    }
    if (d ? d->kind != DCL_STRUCT : !ty_is(aggregate, TY_TUPLE)) return false;
    if (d && field) {
        const SdkForeign *parent = dcl_foreign(cx, d), *f = dcl_foreign(cx, field);
        if (parent && parent->kind == SDK_FOREIGN_STRUCT && f && f->kind == SDK_FOREIGN_FIELD &&
            !(f->flags & SDK_FOREIGN_BITFIELD)) {
            *offset = f->offset;
            return true;
        }
    }
    if (d && field && !number_of_field(cx, d, field, &index)) return false;
    const Offsets *all = answer(cx, TL_KEY_OFFSETS, aggregate, in, sizeof(Offsets), find_offsets);
    if (index >= all->count) return false;
    *offset = all->items[index];
    return true;
}

/* ---- Enums ---- */

typedef struct Bits { Arena *arena; ONE_VEC(TlBits) items; } Bits;

/* `count` bytes at `offset`: those bits that are set in `mask` have those of `value`. NULL: all, zero. In pieces that a
 * register can load. */
static void put_bytes(Bits *b, uint32_t offset, uint32_t count, const uint8_t *mask, const uint8_t *value) {
    for (uint32_t at = 0; at < count;) {
        uint32_t size = 8;
        while (size > count - at || (offset + at) % size) size /= 2u;
        TlBits piece = {.offset = offset + at, .size = (uint8_t)size};
        for (uint32_t i = 0; i < size; i++) {
            piece.mask |= (uint64_t)(mask ? mask[at + i] : 0xFFu) << (i * 8u);
            piece.value |= (uint64_t)(value ? value[at + i] : 0u) << (i * 8u);
        }
        piece.value &= piece.mask;
        if (piece.mask) *ONE_PUSH(b->arena, &b->items) = piece;
        at += size;
    }
}

static void put_number(Bits *b, uint32_t offset, uint32_t size, uint64_t value) {
    uint8_t bytes[8];
    for (uint32_t i = 0; i < 8; i++) bytes[i] = (uint8_t)(value >> (i * 8u));
    if (size > 8) {
        put_bytes(b, offset, 8, NULL, bytes);
        put_bytes(b, offset + 8, size - 8, NULL, NULL);
    } else if (size) put_bytes(b, offset, size, NULL, bytes);
}

/* Bit 0 of `value` goes to the lowest bit of `mask`, and so on. Returns what is left of the value. */
static uint64_t scatter(uint8_t *bytes, const uint8_t *mask, bool inverted, uint32_t count, uint64_t value) {
    for (uint32_t i = 0; i < count * 8u; i++) {
        bool there = ((mask[i / 8u] >> (i % 8u)) & 1u) != 0;
        if (there == inverted) continue;
        if (value & 1u) bytes[i / 8u] |= (uint8_t)(1u << (i % 8u));
        value >>= 1;
    }
    return value;
}

static bool put_extra(const Laid *l, uint32_t at, uint64_t index, Bits *out);

static const RtType *payload_of(const Laid *l, const RtType *t, const RtCase *c) {
    return rt_part_type(l->rt, t->decl, t->nargs ? t->args : NULL, c->payload);
}

/* Extra value number `index` of an enum: a case number that no case has. */
static bool put_extra_of_enum(const Laid *l, uint32_t at, uint64_t index, Bits *out) {
    const RtDecl *d = l->type->decl;
    const RtEnumLayout *c = rt_enum_type_layout(l->rt, l->type, l->sig);
    if (!c) return false;
    if (c->strategy == RT_ENUM_TAG_ONLY) {
        put_number(out, at, l->layout->size, d->ncases + index);
        return true;
    }
    if (c->strategy == RT_ENUM_MULTI_PAYLOAD) {
        /* Counted down from all ones. The bits that hold the number of a case are the lowest ones of the number. */
        uint8_t *bytes = ONE_NEW_N(out->arena, uint8_t, c->payload_size + 1u);
        uint64_t left = scatter(bytes, c->xi_first, false, c->payload_size, (uint32_t)~index);
        left = scatter(bytes, c->xi_rest, false, c->payload_size, left);
        put_bytes(out, at, c->payload_size, c->common_spare, bytes);
        put_number(out, at + c->payload_size, c->extra_tag_bytes, left);
        return true;
    }
    for (size_t i = 0; c->strategy == RT_ENUM_SINGLE_PAYLOAD && i < d->ncases; i++) {
        if (c->order[i] != 0) continue;
        if (d->cases[i].indirect) {
            put_number(out, at, 8, index + c->xi_used);
            return true;
        }
        Laid p = {.rt = l->rt, .type = payload_of(l, l->type, &d->cases[i]), .sig = l->sig};
        p.layout = p.type ? rt_layout(p.rt, p.type, p.sig) : NULL;
        return p.layout && put_extra(&p, at, index + c->xi_used, out);
    }
    return false;
}

/* Extra value number `index` of a type: bytes that no value of it has. It lies in one part of the type. */
static bool put_extra(const Laid *l, uint32_t at, uint64_t index, Bits *out) {
    const RtType *part = l->layout->xi_type;
    if (!part || index >= l->layout->xi) return false;
    at += l->layout->xi_offset;
    index += l->layout->xi_first;
    if (l->layout->xi_tables) {
        put_number(out, at, 8, index);
        put_number(out, at + 8, 8 * l->layout->xi_tables, 1);
        return true;
    }
    if (part->kind == RT_TY_BUILTIN && strcmp(part->name, "Bi1_") == 0) {
        put_number(out, at, 1, 2u + index);
        return true;
    }
    const RtDecl *d = part->kind == RT_TY_NOMINAL ? part->decl : NULL;
    if (d && d->kind != RT_DECL_CLASS && d->layout.known) {
        if (d->layout.xi_kind == RT_XI_CALL || d->layout.xi_kind == RT_XI_NONE) return false;
        if (d->layout.xi_kind == RT_XI_BOOL) put_number(out, at, 1, 2u + index);
        else put_number(out, at, 8, index);
        return true;
    }
    if (d && d->kind == RT_DECL_ENUM) {
        Laid p = {.rt = l->rt, .type = part, .sig = l->sig};
        p.layout = rt_layout(p.rt, part, p.sig);
        return p.layout && put_extra_of_enum(&p, at, index, out);
    }
    if (d && d->kind != RT_DECL_CLASS) return false;
    /* An existential that is no object has its type in the fourth word. */
    if (part->kind == RT_TY_EXISTENTIAL) {
        Laid p = {.rt = l->rt, .type = part, .sig = l->sig};
        p.layout = rt_layout(p.rt, part, p.sig);
        if (!p.layout) return false;
        if (p.layout->size >= 32) at += 24;
    }
    put_number(out, at, 8, index);
    return true;
}

typedef struct EnumLook {
    Laid laid;
    const RtEnumLayout *cases;
    const RtLayout *payload;           /* of the only payload case */
    const RtType *payload_type;
} EnumLook;

static bool put_single(const EnumLook *l, uint32_t tag, Bits *out) {
    const RtEnumLayout *c = l->cases;
    if (!tag) {
        put_number(out, c->payload_size, c->extra_tag_bytes, 0);
        return true;
    }
    uint64_t number = tag - 1u;
    if (number < c->xi_used) {
        Laid p = {.rt = l->laid.rt, .type = l->payload_type, .sig = l->laid.sig, .layout = l->payload};
        return put_extra(&p, 0, number, out);
    }
    number -= c->xi_used;
    uint32_t bits = c->payload_size >= 4 ? 32u : c->payload_size * 8u;
    put_number(out, 0, c->payload_size, bits >= 32 ? number : number & (((uint64_t)1 << bits) - 1u));
    put_number(out, c->payload_size, c->extra_tag_bytes, 1u + (bits >= 32 ? 0 : number >> bits));
    return true;
}

static uint32_t count_ones(const uint8_t *mask, uint32_t size) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < size; i++) n += (uint32_t)__builtin_popcount(mask[i]);
    return n;
}

/* The number of the case is spread over bits that no payload uses and the bytes behind the payload. Cases without a
 * payload share numbers: the bits that payloads do use tell them apart. */
static bool put_multi(const EnumLook *l, uint32_t tag, Bits *out) {
    const RtEnumLayout *c = l->cases;
    uint32_t size = c->payload_size;
    uint8_t *bytes = ONE_NEW_N(out->arena, uint8_t, size + 1u);
    uint64_t number = tag;
    bool empty = tag >= c->npayload;
    if (empty) {
        uint32_t bits = size * 8u - count_ones(c->common_spare, size);
        uint64_t rest = tag - c->npayload;
        number = c->npayload + (bits >= 32 ? 0 : rest >> bits);
        scatter(bytes, c->common_spare, true, size, bits >= 32 ? rest : rest & (((uint64_t)1 << bits) - 1u));
    }
    uint64_t left = c->tag_mask ? scatter(bytes, c->tag_mask, false, size, number) : number;
    if (empty) put_bytes(out, 0, size, NULL, bytes);
    else if (c->tag_mask) put_bytes(out, 0, size, c->tag_mask, bytes);
    put_number(out, size, c->extra_tag_bytes, left);
    return true;
}

static bool put_case(const EnumLook *l, uint32_t tag, Bits *out) {
    switch (l->cases->strategy) {
    case RT_ENUM_EMPTY: return false;
    case RT_ENUM_TAG_ONLY: put_number(out, 0, l->laid.layout->size, tag); return true;
    case RT_ENUM_SINGLE_PAYLOAD: return put_single(l, tag, out);
    case RT_ENUM_MULTI_PAYLOAD: return put_multi(l, tag, out);
    }
    return false;
}

/* What a case holds, as one lowered value. NULL: nothing. TY_UNKNOWN: not known. */
static const Ty *case_payload(OneCx *cx, const Ty *t, const Dcl *c, const GenSig *in) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, c, &params, &count)) return ty_unknown(cx);
    if (!count) return NULL;
    if ((c->flags | t->as.nominal.decl->flags) & DCL_F_INDIRECT) return ty_builtin(cx, "NativeObject");
    const Substs *subs = t->as.nominal.arg_count ? ty_nominal_substs(cx, t, in) : NULL;
    if (t->as.nominal.arg_count && !subs) return ty_unknown(cx);
    TlPattern p = tl_of_stored(cx, c);
    if (!ty_known(p.orig)) return ty_unknown(cx);
    return tl_lower(cx, ty_subst(cx, p.orig, subs, in), ty_is_dependent(p.orig) ? p : (TlPattern){NULL, in, false});
}

static bool look_at_enum(OneCx *cx, const Ty *t, const GenSig *in, EnumLook *l) {
    *l = (EnumLook){0};
    if (!lay_out(cx, t, in, &l->laid) || !l->laid.layout->fixed || l->laid.type->kind != RT_TY_NOMINAL) return false;
    const RtDecl *d = l->laid.type->decl;
    l->cases = rt_enum_type_layout(l->laid.rt, l->laid.type, l->laid.sig);
    if (!l->cases || !l->cases->order || d->layout.known) return false;
    if (l->cases->strategy != RT_ENUM_SINGLE_PAYLOAD) return true;
    for (size_t i = 0; i < d->ncases; i++) {
        if (l->cases->order[i] != 0) continue;
        /* The box of an indirect case is one object: any type that is one does as well. */
        l->payload_type = d->cases[i].indirect ? NULL : payload_of(&l->laid, l->laid.type, &d->cases[i]);
        if (d->cases[i].indirect) {
            const Ty *object = ty_exist(cx, NULL, 0, NULL, true, NULL, 0);
            l->payload_type = sym_rt_type(cx, object, NULL, NULL, 0);
        }
    }
    l->payload = l->payload_type ? rt_layout(l->laid.rt, l->payload_type, l->laid.sig) : NULL;
    return l->payload != NULL;
}

typedef struct EnumAnswer { bool known; TlEnum is; } EnumAnswer;

/* The number of a case of a C enum is in the header, that of a Swift enum with @objc in its source. */
static bool number_of_case(OneCx *cx, const Dcl *c, const uint64_t *before, uint64_t *out) {
    const struct SdkForeign *f = dcl_foreign(cx, c);
    if (f) {
        *out = (uint64_t)f->int_value;
        return f->value_kind == 1;
    }
    return c->ast && c->ast->kind == DECL_ENUM_CASE && conf_raw_number(&c->ast->as.enum_case.elems[c->sub], before, out);
}

/* An enum of C, and one of Swift that Objective-C sees, is held as the number that it stands for. */
static bool cases_by_number(OneCx *cx, const Ty *t, const GenSig *in, TlEnum *out) {
    DclList cases;
    Laid laid;
    if (!dcl_cases(cx, t->as.nominal.decl, &cases) || !cases.count || !lay_out(cx, t, in, &laid)) return false;
    const uint32_t size = laid.layout->size;
    if (!laid.layout->fixed || (size != 1 && size != 2 && size != 4 && size != 8)) return false;
    const uint64_t all = size == 8 ? UINT64_MAX : (UINT64_C(1) << size * 8u) - 1u;
    TlCase *made = ONE_NEW_N(cx->module->arena, TlCase, cases.count);
    TlBits *bits = ONE_NEW_N(cx->module->arena, TlBits, cases.count);
    uint64_t before = 0;
    for (uint32_t i = 0; i < cases.count; i++) {
        uint64_t number;
        if (!number_of_case(cx, cases.items[i], i ? &before : NULL, &number)) return false;
        bits[i] = (TlBits){.size = (uint8_t)size, .mask = all, .value = number & all};
        before = number;
        made[i] = (TlCase){.decl = cases.items[i], .tag = i, .bits = &bits[i], .bit_count = 1};
    }
    *out = (TlEnum){.cases = made, .case_count = cases.count, .open = true};
    return true;
}

static void find_enum(OneCx *cx, const Ty *t, const GenSig *in, void *place) {
    EnumAnswer *out = place;
    EnumLook l;
    DclList cases;
    if ((t->as.nominal.decl->flags & DCL_F_OBJC) || dcl_foreign(cx, t->as.nominal.decl)) {
        out->known = cases_by_number(cx, t, in, &out->is);
        return;
    }
    const Ty *formal = tl_without_self(cx, tl_layout_type(cx, t));
    TyVec open = {0};
    if (!ty_known(formal) || !collect_open(cx, formal, &open)) return;
    /* Match lay_out: keep the enclosing signature active while inspecting payload layouts and extra inhabitants. */
    const GenSig *previous = sym_rt_members_in(cx, open.count || !ty_is_dependent(formal) ? NULL : in);
    if (!look_at_enum(cx, t, in, &l) || !dcl_cases(cx, t->as.nominal.decl, &cases) ||
        cases.count != l.laid.type->decl->ncases) {
        sym_rt_members_in(cx, previous);
        return;
    }
    Arena *arena = tl_may_keep(t) ? cx->module->arena : cx->arena;
    TlCase *made = ONE_NEW_N(arena, TlCase, cases.count ? cases.count : 1u);
    for (uint32_t i = 0; i < cases.count; i++) {
        Bits bits = {.arena = arena};
        const Ty *payload = case_payload(cx, t, cases.items[i], in);
        uint32_t tag = l.cases->order[i];
        if ((payload && !ty_known(payload)) || !put_case(&l, tag, &bits)) {
            sym_rt_members_in(cx, previous);
            return;
        }
        made[i] = (TlCase){cases.items[i], payload, tag, bits.items.items, bits.items.count};
    }
    sym_rt_members_in(cx, previous);
    out->is = (TlEnum){.cases = made, .case_count = cases.count, .payload_size = l.cases->payload_size};
    out->known = true;
}

const TlEnum *tl_enum(OneCx *cx, const Ty *lowered, const GenSig *in) {
    if (!ty_known(lowered) || !ty_is(lowered, TY_NOMINAL) || lowered->as.nominal.decl->kind != DCL_ENUM) return NULL;
    const EnumAnswer *a = answer(cx, TL_KEY_ENUM, lowered, in, sizeof(EnumAnswer), find_enum);
    return a->known ? &a->is : NULL;
}
