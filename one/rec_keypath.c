/*
 * rec_keypath.c: the record behind a key path literal, and the descriptors of properties for other modules.
 *
 * Measured with the stock compiler (6.4.4). A pattern is a row of words, 8 aligned in the constants:
 *     once token (0 if each literal makes a new instance), generic environment, root, value, name, size of the parts
 *     | 0x80000000 if there is one instance only; then the parts, with the type between two of them
 * References are relative; to a type they carry a low bit 1. A part begins with a word: the kind in bits 24 to 30, below
 * it an offset or how to read the next words. What tells two computed parts apart is an identity: the getter, the method
 * descriptor or requirement for one that can be overridden, or the number of a stored property that needs accessors.
 */
#include "em_closure.h"
#include "keypath.h"
#include "rec_objc.h"

#include <string.h>

enum {
    KIND_EXTERNAL = 0, KIND_STRUCT = 1 << 24, KIND_COMPUTED = 2 << 24, KIND_CLASS = 3 << 24, KIND_OPTIONAL = 4 << 24,
    MUTABLE = 0x800000,                                      /* of a stored part */
    OFFSET_FOLLOWS = 0x7FFFFF, OFFSET_IN_METADATA = 0x7FFFFE, OFFSET_IN_VARIABLE = 0x7FFFFD,
    SETTABLE = 0x400000, SETTER_MUTATES = 0x800000, BY_FIELD = 0x200000, BY_ENTRY = 0x100000, HAS_ARGUMENTS = 0x80000,
    ID_DIRECT = 0, ID_CALL = 1, ID_POINTER = 2,              /* how to come from the reference to the identity */
    OPTIONAL_CHAIN = 0, OPTIONAL_WRAP = 1, OPTIONAL_FORCE = 2,
    CLASS_DESCRIPTOR = 44, GENERIC_HEADER = 16, REQUIREMENT = 12, METHOD = 8
};
#define ONLY_ONE 0x80000000u

typedef struct Entry {               /* one word: a number, or a reference with bits added */
    const char *target;              /* as the object file has it; NULL: a number */
    uint32_t value;
} Entry;
typedef struct Record {
    KeyPathWrite w;
    OneCx *cx;
    const RtGenericSig *sig;
    ONE_VEC(Entry) words;
} Record;

static bool refuse(const Record *r, OneWhy why, const char *text) {
    return one_refuse(r->cx, ONE_EMIT, why, ONE_CAP_KEYPATHS, r->w.loc, "%s", text);
}
static const char *object_name(OneCx *cx, const char *symbol) { return one_printf(cx->arena, "_%s", symbol); }
static void number(Record *r, uint32_t n) { *ONE_PUSH(r->cx->arena, &r->words) = (Entry){NULL, n}; }
static void refer(Record *r, const char *target, uint32_t bits) { *ONE_PUSH(r->cx->arena, &r->words) = (Entry){target, bits}; }

/* ---- References ---- */

/* `known`: the writer of the records says why. */
static bool unknown_type(Record *r, const Ty *type, bool known) {
    const char *why = known && r->w.em->rt->error ? r->w.em->rt->error : "no record";
    return refuse(r, ONE_WHY_UNKNOWN, one_printf(r->cx->arena, "the type %s in a key path cannot be described: %s",
                                                 ty_str(r->cx, type), why));
}

static bool refer_type_in(Record *r, const Ty *type, const GenSig *sig, const RtGenericSig *rt_sig) {
    const RtType *t = sym_rt_type(r->cx, type, sig, NULL, 0);
    const char *symbol = t ? rt_typeref(r->w.em->rt, t, rt_sig) : NULL;
    if (symbol) {
        refer(r, symbol, 1);
        return true;
    }
    return unknown_type(r, type, t != NULL);
}

static bool refer_type(Record *r, const Ty *type) {
    return refer_type_in(r, type, r->w.kp->generics, r->sig);
}

/* Through a pointer that the linker fills in. */
static bool refer_pointer(Record *r, const char *symbol, uint32_t bits) {
    const char *slot = symbol ? rt_indirect_symbol(r->w.em->rt, object_name(r->cx, symbol)) : NULL;
    if (!slot) return refuse(r, ONE_WHY_UNKNOWN, "something that a key path refers to has no known name");
    refer(r, slot, bits);
    return true;
}

static bool is_ours(const Record *r, const Dcl *d) { return dcl_module_of(d) == dcl_this_module(r->cx); }

static uint32_t word_count(OneCx *cx, const GenSig *sig) {
    const AbiCall *words = sig ? keypath_words(cx, sig, NULL, NULL) : NULL;
    return words ? words->arg_count : 0;
}

/* ---- Stored parts ---- */

static bool offset_part(Record *r, uint32_t kind, uint32_t offset) {
    if (offset < OFFSET_IN_VARIABLE) {
        number(r, kind | offset);
    } else {
        number(r, kind | OFFSET_FOLLOWS);
        number(r, offset);
    }
    return true;
}

static bool field_number(Record *r, const Dcl *type, const Dcl *field, uint32_t *out, uint32_t *count) {
    DclList fields;
    if (!dcl_fields(r->cx, type, &fields)) return refuse(r, ONE_WHY_UNKNOWN, "the stored properties of a type are not known");
    *count = fields.count;
    for (*out = 0; *out < fields.count; ++*out) if (fields.items[*out] == field) return true;
    return !field || refuse(r, ONE_WHY_BUG, "a stored property is not one of its type");
}

static bool struct_part(Record *r, const Ty *base, const Dcl *field, uint32_t kind) {
    const Dcl *type = dcl_nominal(r->cx, field);
    const GenSig *sig;
    uint32_t offset, index, count;
    if (tl_field_offset(r->cx, base, field, 0, r->w.kp->generics, &offset)) return offset_part(r, kind, offset);
    if (!is_ours(r, type) && type->flags & DCL_F_RESILIENT)
        return refuse(r, ONE_WHY_TODO, "a key path to a stored property of another module whose place may change");
    if (!dcl_sig(r->cx, type, &sig)) return refuse(r, ONE_WHY_UNKNOWN, "the generic parameters of a type are not known");
    if (!field_number(r, type, field, &index, &count)) return false;
    number(r, kind | OFFSET_IN_METADATA);
    number(r, 8 * (2 + word_count(r->cx, sig)) + 4 * index); /* behind kind, descriptor and generic arguments */
    return true;
}

static bool is_class(const Dcl *d) { return d && (d->kind == DCL_CLASS || d->kind == DCL_ACTOR); }

/* The superclass that has a part in the metadata; *out NULL: none. */
static bool swift_superclass(Record *r, const Dcl *cls, const Dcl **out) {
    const Ty *self = dcl_self_type(r->cx, cls);
    const GenSig *sig;
    *out = NULL;
    if (!self || !dcl_sig(r->cx, cls, &sig)) return refuse(r, ONE_WHY_UNKNOWN, "a class is not known");
    const Ty *super = ty_superclass(r->cx, self, sig);
    if (!super) return true;
    if (!ty_known(super) || !is_class(ty_decl(super))) return refuse(r, ONE_WHY_UNKNOWN, "a superclass is not known");
    const RtDecl *d = sym_rt_decl(r->cx, ty_decl(super));
    if (!d) return refuse(r, ONE_WHY_UNKNOWN, "a superclass is not known");
    if (d->origin == RT_ORIGIN_OBJC) return true;
    *out = ty_decl(super);
    return true;
}

/* Measured: the place itself if it is known now, else the variable that the module of the class has for it. */
static bool other_class_part(Record *r, const Ty *base, const Dcl *field, const GenSig *sig, uint32_t kind) {
    uint32_t offset;
    if (em_object_offset(r->cx, base, field, r->w.kp->generics, &offset)) return offset_part(r, kind, offset);
    if (dcl_nominal(r->cx, field)->flags & DCL_F_RESILIENT)
        return refuse(r, ONE_WHY_TODO, "a key path to a stored property of another module whose place may change");
    if (sig) return refuse(r, ONE_WHY_TODO, "a key path to a stored property in a generic class of another module");
    number(r, kind | OFFSET_IN_VARIABLE);
    return refer_pointer(r, sym_field_offset(r->cx, field), 1);
}

static bool class_part(Record *r, const Ty *base, const Dcl *field, uint32_t kind) {
    const Dcl *cls = dcl_nominal(r->cx, field);
    const GenSig *sig;
    uint32_t index, count;
    if (!dcl_sig(r->cx, cls, &sig)) return refuse(r, ONE_WHY_UNKNOWN, "the generic parameters of a class are not known");
    if (!is_ours(r, cls)) return other_class_part(r, base, field, sig, kind);
    if (!sig) {
        const char *variable = sym_field_offset(r->cx, field);
        if (!variable) return refuse(r, ONE_WHY_UNKNOWN, "the variable with the place of a stored property has no known name");
        number(r, kind | OFFSET_IN_VARIABLE);
        refer(r, object_name(r->cx, variable), 0);
        return true;
    }
    if (!field_number(r, cls, field, &index, &count)) return false;
    const RtDecl *d = sym_rt_decl(r->cx, cls);
    const RtClassMembers *places = d ? rt_class_members(r->w.em->rt, d) : NULL;
    if (!places) return unknown_type(r, dcl_self_type(r->cx, cls), d != NULL);
    if (!places->fixed) return refuse(r, ONE_WHY_TODO, "a key path to a class whose superclass belongs to another module");
    number(r, kind | OFFSET_IN_METADATA);
    number(r, places->field_offsets + 8 * (d->is_default_actor + index));
    return true;
}

static bool stored_part(Record *r, uint32_t part) {
    const Ty *base = keypath_base(r->w.kp, part);
    const Dcl *field = r->w.kp->parts[part].decl;
    const uint32_t change = field->flags & DCL_F_LET ? 0 : MUTABLE;
    return is_class(dcl_nominal(r->cx, field)) ? class_part(r, base, field, KIND_CLASS | change)
                                              : struct_part(r, base, field, KIND_STRUCT | change);
}

static bool tuple_part(Record *r, uint32_t part) {
    const uint32_t index = r->w.kp->parts[part].index;
    uint32_t offset;
    if (tl_field_offset(r->cx, keypath_base(r->w.kp, part), NULL, index, r->w.kp->generics, &offset))
        return offset_part(r, KIND_STRUCT | MUTABLE, offset);
    number(r, KIND_STRUCT | MUTABLE | OFFSET_IN_METADATA);   /* kind, count, labels; then type and offset of each element */
    number(r, 24 + 16 * index + 8);
    return true;
}

/* ---- The identity of a computed part ---- */

typedef struct Identity { uint32_t bits; Entry entry; } Identity;

static bool by_function(Record *r, const Dcl *storage, const Dcl *getter, Identity *out) {
    const DclReach reach = getter ? dcl_reach(r->cx, getter) : DCL_NOWHERE;
    const bool is_c = reach == DCL_C || reach == DCL_INLINE_C;
    const char *symbol = !getter ? NULL
                       : reach == DCL_C ? sym_foreign(r->cx, getter)
                       : reach == DCL_INLINE_C ? rq_inline_c(r->cx, getter, r->w.loc)
                       : sym_func(r->cx, (TlFuncRef){.decl = getter});
    if (!symbol) return refuse(r, ONE_WHY_UNKNOWN, "the getter of a property in a key path has no known name");
    if (!is_c && is_ours(r, storage)) {
        *out = (Identity){ID_DIRECT, {object_name(r->cx, symbol), 0}};
        return true;
    }
    const char *slot = rt_indirect_symbol(r->w.em->rt, object_name(r->cx, symbol));
    *out = (Identity){ID_POINTER, {slot, 0}};
    return slot || refuse(r, ONE_WHY_BUG, "a pointer to a getter cannot be made");
}

static bool by_descriptor(Record *r, const Dcl *getter, Identity *out) {
    const char *symbol = sym_method_descriptor(r->cx, getter, false);
    const char *slot = symbol ? rt_indirect_symbol(r->w.em->rt, object_name(r->cx, symbol)) : NULL;
    *out = (Identity){ID_POINTER, {slot, 0}};
    return slot || refuse(r, ONE_WHY_UNKNOWN, "the descriptor of a method has no known name");
}

static const Dcl *representative_getter(OneCx *cx, const Dcl *d) {
    const Dcl *g = dcl_accessor(cx, d, DCL_GET);
    return g ? g : dcl_accessor(cx, d, DCL_READ);
}

static bool by_requirement(Record *r, const Dcl *proto, const Dcl *getter, Identity *out) {
    const Dcl *base = NULL;
    if (!dcl_overridden(r->cx, getter, &base)) return refuse(r, ONE_WHY_UNKNOWN, "whether a requirement repeats an inherited one is not known");
    if (base) {
        getter = base;
        proto = base->parent->parent;
    }
    if (proto->flags & DCL_F_RESILIENT) return by_descriptor(r, getter, out);
    const DclReq *reqs;
    uint32_t count;
    if (!dcl_requirements(r->cx, proto, &reqs, &count)) return refuse(r, ONE_WHY_UNKNOWN, "the requirements of a protocol are not known");
    for (uint32_t i = 0; i < count; i++) {
        if (reqs[i].kind != DCL_REQ_FUNC || reqs[i].decl != getter) continue;
        *out = (Identity){BY_ENTRY, {NULL, 0u - i}};
        return true;
    }
    return refuse(r, ONE_WHY_TODO, "a key path to a requirement that repeats an inherited one");
}

/* Where the methods begin in the descriptor of a class. */
static bool method_table(Record *r, const Dcl *cls, uint32_t *out) {
    const GenSig *sig;
    const RtDecl *d = sym_rt_decl(r->cx, cls);
    uint32_t before;
    if (!d || !dcl_sig(r->cx, cls, &sig)) return refuse(r, ONE_WHY_UNKNOWN, "a class is not known");
    if (!rt_class_before_methods(r->w.em->rt, d, &before)) return unknown_type(r, dcl_self_type(r->cx, cls), true);
    *out = CLASS_DESCRIPTOR + before;
    if (sig) {
        uint32_t written = 0;
        for (uint32_t i = 0; i < sig->req_count; i++) {
            const GenReq *q = &sig->reqs[i];
            if (q->kind == GEN_SAME_SHAPE || q->kind == GEN_INVERSE)
                return refuse(r, ONE_WHY_TODO, "a key path to a method of a class with such generic parameters");
            /* The runtime has no protocol such as Sendable to ask for. */
            written += !(q->kind == GEN_CONFORMS && q->proto->flags & DCL_F_MARKER);
        }
        *out += GENERIC_HEADER + keypath_round(sig->param_count, 4) + REQUIREMENT * written;
    }
    return true;
}

/* The method descriptor in the class that introduced the property. */
static bool by_method(Record *r, const Dcl *cls, const Dcl *getter, Identity *out) {
    const DclSlot *slots;
    uint32_t count, start, number = 0;
    const uint32_t flags = getter->flags | (getter->parent ? getter->parent->flags : 0u);
    /* An interface for a resilient or frozen class omits private vtable slots.
     * For a non-override member of another module, only the method descriptor symbol is needed. */
    if (cls->image && (cls->flags & (DCL_F_RESILIENT | DCL_F_FROZEN)) &&
        (cls->file != r->cx->file || (cls->flags & DCL_F_RESILIENT)) && !(flags & DCL_F_OVERRIDE)) {
        return by_descriptor(r, getter, out);
    }
    if (!dcl_vtable(r->cx, cls, &slots, &count)) {
        const char *why = dcl_why(r->cx, cls);
        return refuse(r, ONE_WHY_UNKNOWN, one_printf(r->cx->arena, "the methods of a class are not known: %s", why ? why : "no reason"));
    }
    for (uint32_t i = 0; i < count; i++) {
        if (slots[i].func != getter) { number += slots[i].new_slot; continue; }
        if (!slots[i].new_slot) return slots[i].owner != cls && by_method(r, slots[i].owner, slots[i].base, out);
        /* What another object holds is known by the names of its parts alone, not by where they are in it. */
        if (cls->file != r->cx->file || cls->flags & DCL_F_RESILIENT) return by_descriptor(r, getter, out);
        if (!method_table(r, cls, &start)) return false;
        const RtDecl *d = sym_rt_decl(r->cx, cls);
        const char *symbol = d ? rt_symbol(r->w.em->rt, d, RT_SYM_DESCRIPTOR) : NULL;
        *out = (Identity){ID_DIRECT, {symbol, start + METHOD * number}};
        return symbol || refuse(r, ONE_WHY_UNKNOWN, "the descriptor of a class has no known name");
    }
    return refuse(r, ONE_WHY_BUG, "a property that can be overridden is not among the methods of its class");
}

static bool by_selector(Record *r, uint32_t part, const Dcl *getter, Identity *out) {
    const char *selector = getter ? objc_selector(r->cx, getter) : NULL;
    const char *reference = selector ? rq_objc_selector(r->cx, sv_from_cstr(selector), r->w.loc) : NULL;
    const char *symbol = one_printf(r->cx->arena, "%s.%u.selector", r->w.symbol, part);
    if (!reference) return refuse(r, ONE_WHY_UNKNOWN, "the selector of a property in a key path is not known");
    *out = (Identity){ID_CALL, {object_name(r->cx, symbol), 0}};
    return keypath_write_selector(&r->w, symbol, reference);
}

/* The number counts the stored properties of the superclasses first. */
static bool by_field(Record *r, const Dcl *field, Identity *out) {
    const Dcl *type = dcl_nominal(r->cx, field), *super;
    uint32_t index, count, more, none;
    if (!field_number(r, type, field, &index, &count)) return false;
    for (const Dcl *c = type; is_class(c); c = super) {
        if (!swift_superclass(r, c, &super)) return false;
        if (!super) break;
        if (super->flags & DCL_F_RESILIENT) {
            DclList members;
            if (!dcl_members(r->cx, super, &members))
                return refuse(r, ONE_WHY_UNKNOWN, "the stored properties of a superclass are not known");
            more = 0;
            for (uint32_t i = 0; i < members.count; i++) {
                const Dcl *m = members.items[i];
                DclStorage st;
                if (m->kind != DCL_VAR || (m->flags & DCL_F_STATIC)) continue;
                if (!dcl_storage(r->cx, m, &st))
                    return refuse(r, ONE_WHY_UNKNOWN, "whether a property of a superclass is stored is not known");
                more += st.stored;
            }
        } else if (!field_number(r, super, NULL, &none, &more)) {
            return false;
        }
        index += more;
    }
    *out = (Identity){BY_FIELD, {NULL, index}};
    return true;
}

static bool identify(Record *r, uint32_t part, const DclStorage *st, Identity *out) {
    const Dcl *d = r->w.kp->parts[part].decl, *getter = representative_getter(r->cx, d);
    switch (keypath_dispatch(r->cx, d)) {
    case TT_OBJC: return by_selector(r, part, getter, out);
    case TT_WITNESS: return getter ? by_requirement(r, d->parent, getter, out) : by_function(r, d, NULL, out);
    case TT_CLASS: return getter ? by_method(r, dcl_nominal(r->cx, d), getter, out) : by_function(r, d, NULL, out);
    default: break;
    }
    /* A type whose library may change its fields has no numbers for them, only the getters. */
    const bool plain = st->stored && !st->observed && !(d->flags & (DCL_F_LAZY | DCL_F_STATIC)) &&
                       !(dcl_nominal(r->cx, d)->flags & DCL_F_RESILIENT);
    return plain ? by_field(r, d, out) : by_function(r, d, getter, out);
}

/* ---- Computed parts ---- */

static bool write_comparison(Record *r, uint32_t part, const KeyPathArgs *args, const char **symbol) {
    const IrKeyPathPart *p = &r->w.kp->parts[part];
    const char *destroy, *copy;
    if (!p->equals || !p->hash) return refuse(r, ONE_WHY_BUG, "the arguments of a key path cannot be compared");
    if (!keypath_write_witnesses(&r->w, part, args, &destroy, &copy)) return false;
    const char *all[] = {destroy, copy, sym_keypath_accessor(r->cx, r->w.kp, part, RQ_KP_EQUALS),
                         sym_keypath_accessor(r->cx, r->w.kp, part, RQ_KP_HASH)};
    EmModule *em = r->w.em;
    uint32_t start;
    *symbol = one_printf(r->cx->arena, "%s.%u.witnesses", r->w.symbol, part);
    em_record_begin(em, *symbol, &start);
    for (uint32_t i = 0; i < 4; i++) {
        if (all[i]) me_emit_ptr(em->me, em->cg->secs.data_const, object_name(r->cx, all[i]));
        else me_emit_u64(em->me, em->cg->secs.data_const, 0);
    }
    return em_record_end(em, *symbol, start);
}

static bool arguments(Record *r, uint32_t part) {
    const IrKeyPathPart *p = &r->w.kp->parts[part];
    KeyPathArgs args;
    const char *layout, *init, *witnesses = NULL;
    if (!keypath_args(r->cx, r->w.kp, part, r->w.loc, &args)) return false;
    if (!keypath_write_layout(&r->w, part, &args, &layout) || !keypath_write_init(&r->w, part, &args, &init)) return false;
    /* A descriptor cannot say how to compare them: the path of the user does. */
    if (p->hashable && !write_comparison(r, part, &args, &witnesses)) return false;
    refer(r, object_name(r->cx, layout), 0);
    if (witnesses) refer(r, object_name(r->cx, witnesses), 0);
    else number(r, 0);
    refer(r, object_name(r->cx, init), 0);
    return true;
}

static bool computed_part(Record *r, uint32_t part) {
    const IrKeyPathPart *p = &r->w.kp->parts[part];
    const bool settable = p->kind == IR_KP_SETTABLE, has_args = p->arg_count || r->w.words;
    const char *get = sym_keypath_accessor(r->cx, r->w.kp, part, RQ_KP_GET);
    const char *set = settable ? sym_keypath_accessor(r->cx, r->w.kp, part, RQ_KP_SET) : NULL;
    DclStorage st;
    Identity id;
    if (!get || (settable && !set)) return refuse(r, ONE_WHY_UNKNOWN, "a function for a key path has no known name");
    if (!dcl_storage(r->cx, p->decl, &st)) return refuse(r, ONE_WHY_UNKNOWN, "it is not known how a property is stored");
    if (!identify(r, part, &st, &id) || !keypath_write_adapters(&r->w, part)) return false;
    number(r, KIND_COMPUTED | id.bits | (settable ? SETTABLE : 0) | (has_args ? HAS_ARGUMENTS : 0) |
                  (settable && keypath_changes_base(r->cx, r->w.kp, part) ? SETTER_MUTATES : 0));
    *ONE_PUSH(r->cx->arena, &r->words) = id.entry;
    refer(r, object_name(r->cx, get), 0);
    if (set) refer(r, object_name(r->cx, set), 0);
    return !has_args || arguments(r, part);
}

/* ---- Properties of other modules ---- */

/* The descriptor is named like the getter, with another last letter. */
static const char *descriptor_symbol(OneCx *cx, const Dcl *storage) {
    const Dcl *getter = representative_getter(cx, storage);
    const char *name = getter ? sym_func(cx, (TlFuncRef){.decl = getter}) : NULL;
    const size_t n = name ? strlen(name) : 0, tail = n && name[n - 1] == 'Z' ? 2 : 1;
    if (n <= tail || (name[n - tail] != 'g' && name[n - tail] != 'r')) return NULL;
    return one_printf(cx->arena, "%.*sp%sMV", (int)(n - tail), name, tail == 2 ? "Z" : "");
}

/* Whether the module of a property may know better than we do what it is, and says so in a descriptor. */
static bool has_descriptor(Record *r, const Dcl *d, bool *out) {
    SymLink link;
    *out = false;
    /* Nor has what importing adds to a type of C. */
    if (is_ours(r, d) || dcl_foreign(r->cx, d) || dcl_foreign(r->cx, d->parent) || d->access < DCL_PACKAGE || d->parent->kind == DCL_PROTOCOL) return true;
    if (keypath_dispatch(r->cx, d) == TT_OBJC) return true;
    const Dcl *getter = representative_getter(r->cx, d);
    if (!getter || !sym_link(r->cx, (TlFuncRef){.decl = getter}, &link)) return refuse(r, ONE_WHY_UNKNOWN, "a property of another module is not known");
    if (d->flags & DCL_F_OVERRIDE) return refuse(r, ONE_WHY_TODO, "a key path to an override in another module");
    *out = link.linkage != IR_PUBLIC_NON_ABI;                /* that one is copied into each user */
    return true;
}

/* A type reference that means: call this function for the table. */
static bool refer_table(Record *r, uint32_t part, uint32_t k, const Conf *conf, int64_t opened_word) {
    MeBuilder *me = r->w.em->me;
    const int section = r->w.em->cg->secs.typeref;
    const char *function = one_printf(r->cx->arena, "%s.%u.table%u", r->w.symbol, part, k);
    const char *name = one_printf(r->cx->arena, "_%s.reference", function);
    if (!keypath_write_table(&r->w, function, conf, opened_word)) return false;
    me_align(me, section, 1);
    me_def_here(me, name, section, false, false, false);
    me_emit_u8(me, section, 0xFF);
    me_emit_u8(me, section, 9);
    me_emit_rel32(me, section, object_name(r->cx, function), name, -2);
    me_emit_u8(me, section, 0);
    refer(r, name, 1);
    return true;
}

static bool external_part(Record *r, uint32_t part) {
    const IrKeyPathPart *p = &r->w.kp->parts[part];
    const AbiCall *args = p->subs ? keypath_words(r->cx, p->subs->sig, p->subs, r->w.kp->generics) : NULL;
    if (p->subs && !args) return refuse(r, ONE_WHY_UNKNOWN, "the generic arguments of a property are not known");
    number(r, KIND_EXTERNAL | (args ? args->arg_count : 0));
    if (!refer_pointer(r, descriptor_symbol(r->cx, p->decl), 1)) return false;
    const RtGenericSig *comp_rt_sig = NULL;
    for (uint32_t i = 0; args && i < args->arg_count; i++) {
        const AbiArg *a = &args->args[i];
        if (a->kind == ABI_ARG_METADATA) {
            if (a->type->flags & TY_HAS_OPENED) {
                const Ty *sub = ty_replace_opened(r->cx, a->type, 0, ty_param(r->cx, 0, 0, false));
                if (!comp_rt_sig && !(comp_rt_sig = sym_rt_sig(r->cx, p->subs->sig, NULL, 0)))
                    return refuse(r, ONE_WHY_UNKNOWN, "the generic parameters of a property cannot be described");
                if (!refer_type_in(r, sub, p->subs->sig, comp_rt_sig)) return false;
            } else if (!refer_type(r, a->type)) {
                return false;
            }
        } else if (a->kind == ABI_ARG_WITNESS) {
            if (!refer_table(r, part, i, a->conf, (a->conf->flags & TY_HAS_OPENED) ? (int64_t)i : -1)) return false;
        } else {
            return refuse(r, ONE_WHY_TODO, "a generic argument of a property in a key path");
        }
    }
    return true;
}

/* ---- All parts ---- */

static bool write_part(Record *r, uint32_t part) {
    const IrKeyPathPart *p = &r->w.kp->parts[part];
    bool external = false;
    switch (p->kind) {
    case IR_KP_CHAIN: number(r, KIND_OPTIONAL | OPTIONAL_CHAIN); return true;
    case IR_KP_WRAP: number(r, KIND_OPTIONAL | OPTIONAL_WRAP); return true;
    case IR_KP_FORCE: number(r, KIND_OPTIONAL | OPTIONAL_FORCE); return true;
    case IR_KP_TUPLE: return tuple_part(r, part);
    case IR_KP_STORED: case IR_KP_GETTABLE: case IR_KP_SETTABLE:
        if (!has_descriptor(r, p->decl, &external) || (external && !external_part(r, part))) return false;
        return p->kind == IR_KP_STORED ? stored_part(r, part) : computed_part(r, part);
    }
    return refuse(r, ONE_WHY_BUG, "a part of a key path has no kind");
}

/* ---- What stands in front of the parts ---- */

/* The parameters a generic key path has: how many levels and conditions, how many parameters up to each level, a byte for
 * each parameter, then the conditions. One for a marker protocol counts, but nothing is written for it. */
static bool write_environment(Record *r, const char **symbol) {
    const GenSig *sig = r->w.kp->generics;
    EmModule *em = r->w.em;
    MeBuilder *me = em->me;
    const int section = em->cg->secs.typeref;
    const size_t reqs = r->sig ? r->sig->nreqs : 0;
    size_t written = 0;
    if (sig->depth_count > 0xFFF || sig->req_count > 0xFFFF) return refuse(r, ONE_WHY_TODO, "a key path with thousands of generic parameters");
    for (uint32_t i = 0; i < sig->param_count; i++)
        if (sig->params[i].is_pack) return one_refuse(r->cx, ONE_EMIT, ONE_WHY_TODO, ONE_CAP_PACKS, r->w.loc, "a parameter pack in a key path");
    /* Texts that the conditions refer to come first: the record must be in one piece. */
    for (size_t i = 0; i < reqs; i++) {
        const RtRequirement *q = &r->sig->reqs[i];
        if (q->kind == RT_REQ_CONFORMS && q->proto->is_marker) continue;
        written++;
        if (!rt_typeref(em->rt, q->subject, NULL)) return refuse(r, ONE_WHY_UNKNOWN, "a condition of a key path cannot be described");
        if ((q->kind == RT_REQ_SAME_TYPE || q->kind == RT_REQ_SUPERCLASS) && !rt_typeref(em->rt, q->type, NULL))
            return refuse(r, ONE_WHY_UNKNOWN, "a condition of a key path cannot be described");
    }
    *symbol = one_printf(r->cx->arena, "_%s.environment", r->w.symbol);
    me_align(me, section, 2);
    const size_t start = me->secs[section].len;
    me_def_here(me, *symbol, section, false, false, false);
    me_emit_u32(me, section, sig->depth_count | sig->req_count << 12);
    for (uint32_t i = 0, all = 0; i < sig->depth_count; i++) me_emit_u16(me, section, (uint16_t)(all += sig->depth_counts[i]));
    for (uint32_t i = 0; i < sig->param_count; i++) me_emit_u8(me, section, 0x80);
    me_align(me, section, 2);
    const size_t before = me->secs[section].len;
    if (reqs && !rt_emit_requirements(em->rt, section, *symbol, start, r->sig->reqs, reqs, r->sig))
        return refuse(r, ONE_WHY_UNKNOWN, "a condition of a key path cannot be described");
    return me->secs[section].len - before == written * REQUIREMENT || refuse(r, ONE_WHY_TODO, "a key path with such generic parameters");
}

/* What key-value coding calls a path: the names of its properties with dots between them, `self` without any. It passes nil
 * on by itself, so `?` and `!` add nothing. *out is NULL if a part is something that Objective-C does not see as a property. */
static bool path_name(Record *r, const char **out) {
    const IrKeyPath *kp = r->w.kp;
    OneText text = {.arena = r->cx->arena};
    *out = NULL;
    for (uint32_t i = 0; i < kp->part_count; i++) {
        const IrKeyPathPart *p = &kp->parts[i];
        if (p->kind == IR_KP_CHAIN || p->kind == IR_KP_FORCE || p->kind == IR_KP_WRAP) continue;
        const Dcl *d = p->kind == IR_KP_TUPLE ? NULL : p->decl;
        if (!d || d->kind != DCL_VAR || !(d->flags & DCL_F_OBJC || keypath_dispatch(r->cx, d) == TT_OBJC)) return true;
        const char *name = objc_property_name(r->cx, d, NULL);
        if (!name) return refuse(r, ONE_WHY_UNKNOWN, "the Objective-C name of a property in a key path is not known");
        one_text(&text, "%s%s", text.count ? "." : "", name);
    }
    *out = text.count ? text.items : "self";
    return true;
}

static const char *write_name(Record *r, const char *text) {
    MeBuilder *me = r->w.em->me;
    const int section = r->w.em->cg->secs.cstring;
    const char *symbol = one_printf(r->cx->arena, "l_%s.name", r->w.symbol);
    me_def_here(me, symbol, section, false, false, false);
    me_emit_cstr(me, section, text);
    return symbol;
}

static const char *write_once(Record *r) {
    MeBuilder *me = r->w.em->me;
    const int section = r->w.em->cg->secs.bss;
    const char *symbol = one_printf(r->cx->arena, "_%s.once", r->w.symbol);
    me_align(me, section, 3);
    me_def_here(me, symbol, section, false, false, false);
    me_emit(me, section, NULL, 8);
    return symbol;
}

/* ---- Writing ---- */

/* `first`: words that go in front of what `r` has collected. */
static bool write_record(Record *r, const Entry *first, uint32_t count, uint32_t align_p2, IrLinkage linkage) {
    EmModule *em = r->w.em;
    MeBuilder *me = em->me;
    const int section = em->cg->secs.text_const;
    const char *name = object_name(r->cx, r->w.symbol);
    const uint32_t before = (uint32_t)me->secs[section].len;
    me_align(me, section, align_p2);
    const uint32_t start = (uint32_t)me->secs[section].len;
    if (start != before && !em_range(em, (EmRange){.kind = EM_RANGE_PAD, .section = section, .start = before, .end = start})) return false;
    me_def_here(me, name, section, linkage != IR_PRIVATE, false, linkage == IR_HIDDEN);
    for (uint32_t i = 0; i < count + r->words.count; i++) {
        const Entry *w = i < count ? &first[i] : &r->words.items[i - count];
        if (w->target) me_emit_rel32(me, section, w->target, name, (int32_t)(w->value - i * 4));
        else me_emit_u32(me, section, w->value);
    }
    if (!me_ok(me)) return refuse(r, ONE_WHY_BUG, me_error(me));
    return em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = section, .start = start,
                                  .end = (uint32_t)me->secs[section].len, .symbol = name});
}

static bool open_record(Record *r, EmModule *em, const IrKeyPath *kp, const char *symbol, SrcLoc loc) {
    *r = (Record){.w = {.em = em, .kp = kp, .symbol = symbol, .loc = loc}, .cx = em->cx};
    r->w.words = word_count(em->cx, kp->generics);
    if (!kp->generics) return true;
    r->sig = sym_rt_sig(em->cx, kp->generics, NULL, 0);
    return r->sig || refuse(r, ONE_WHY_UNKNOWN, "the generic parameters of a key path cannot be described");
}

bool em_write_keypath_pattern(EmModule *em, RqItem *item) {
    const IrKeyPath *kp = item->key.keypath;
    Record r;
    const uint32_t mark = one_mark(em->cx);
    if (!open_record(&r, em, kp, item->symbol, item->loc)) return false;
    bool captures = false;
    for (uint32_t i = 0; i < kp->part_count; i++) captures |= kp->parts[i].arg_count != 0;

    Entry head[6] = {{NULL, 0}};
    if (!refer_type(&r, kp->root) || !refer_type(&r, kp->value)) return false;
    head[2] = r.words.items[0];
    head[3] = r.words.items[1];
    r.words.count = 0;
    const bool only_one = !kp->generics && !captures;
    if (only_one) head[0].target = write_once(&r);
    if (kp->generics && !write_environment(&r, &head[1].target)) return false;
    const char *name;
    if (!path_name(&r, &name)) return false;
    if (name) head[4].target = write_name(&r, name);
    for (uint32_t i = 0; i < kp->part_count; i++) {
        if (!write_part(&r, i)) return false;
        if (i + 1 < kp->part_count && !refer_type(&r, kp->parts[i].ty)) return false;
    }
    head[5].value = r.words.count * 4 | (only_one ? ONLY_ONE : 0);
    return one_clean_since(em->cx, mark) && write_record(&r, head, 6, 3, IR_PRIVATE);
}

static const Ty *value_type(OneCx *cx, const Dcl *storage) {
    const Ty *type = dcl_type(cx, storage);
    return storage->kind == DCL_SUBSCRIPT && ty_is(type, TY_FUNC) ? type->as.func.result : type;
}

/* The indexes of a subscript are the arguments of its part. */
static bool describe_indexes(Record *r, const Dcl *storage, IrKeyPathPart *part) {
    OneCx *cx = r->cx;
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, storage, &params, &count)) return refuse(r, ONE_WHY_UNKNOWN, "the parameters of a subscript are not known");
    const Ty **types = ONE_NEW_N(cx->arena, const Ty *, count + 1u);
    for (uint32_t i = 0; i < count; i++) {
        const Dcl *array = params[i].variadic ? dcl_known(cx, DCL_K_ARRAY) : NULL;
        types[i] = params[i].type;
        if (!types[i] || !ty_known(types[i]) || (params[i].variadic && !array)) return refuse(r, ONE_WHY_UNKNOWN, "the type of an index is not known");
        if (types[i]->flags & TY_HAS_PACK) return refuse(r, ONE_WHY_TODO, "the descriptor of a subscript with a parameter pack");
        if (array) types[i] = ty_nominal(cx, array, &types[i], 1);
    }
    part->arg_types = types;
    part->arg_count = count;
    return true;
}

/* A zero says that what others see of the property is all there is. In a module without library evolution something else
 * is needed only if they do not see the setter. */
bool rec_property_descriptor(EmModule *em, const Dcl *storage, SrcLoc loc) {
    OneCx *cx = em->cx;
    IrKeyPathPart part = {.kind = IR_KP_SETTABLE, .decl = storage};
    IrKeyPath kp = {.root = dcl_self_type(cx, storage->parent), .value = value_type(cx, storage), .parts = &part, .part_count = 1};
    Record r = {.w = {.em = em, .kp = &kp, .loc = loc}, .cx = cx};
    DclStorage st;
    if (!(r.w.symbol = descriptor_symbol(cx, storage))) return refuse(&r, ONE_WHY_UNKNOWN, "the descriptor of a property has no known name");
    if (!dcl_storage(cx, storage, &st)) return refuse(&r, ONE_WHY_UNKNOWN, "it is not known how a property is stored");
    const GenSig *sig;
    if (!dcl_sig(cx, storage, &sig)) return refuse(&r, ONE_WHY_UNKNOWN, "the generic parameters of a property are not known");
    if (!kp.root || !ty_known(kp.root) || !ty_known(kp.value)) return refuse(&r, ONE_WHY_UNKNOWN, "the type of a property is not known");
    kp.root = ty_reduce(cx, kp.root, sig);                  /* `subscript<T>(...) where Value == [T]` */
    const Dcl *set = st.settable ? dcl_accessor(cx, storage, DCL_SET) : NULL;
    const bool plain = st.stored && !st.observed && !st.is_ref && keypath_dispatch(cx, storage) == TT_DIRECT &&
                       keypath_is_plain(cx, storage, kp.value, kp.root, sig);
    /* An evolving library supplies the offset itself, even for frozen types. A writable computed
     * property needs both adapters, since a future implementation can replace a stored property. */
    if (cx->options->evolution && plain && !(storage->flags & DCL_F_STATIC)) {
        kp.generics = sig;
        part.kind = IR_KP_STORED;
        return stored_part(&r, 0) && write_record(&r, NULL, 0, 2, IR_PUBLIC);
    }
    if (!set || (!cx->options->evolution && (set->access >= DCL_PUBLIC || plain))) {
        number(&r, 0);
        return write_record(&r, NULL, 0, 2, IR_PUBLIC);
    }
    if (storage->kind == DCL_SUBSCRIPT && !describe_indexes(&r, storage, &part)) return false;
    if (storage->flags & DCL_F_STATIC) kp.root = ty_metatype(cx, kp.root);
    IrKeyPath *kept = ONE_NEW(cx->arena, IrKeyPath);
    IrKeyPathPart *only = ONE_NEW(cx->arena, IrKeyPathPart);
    part.subs = sig ? ty_substs_identity(cx, sig) : NULL;
    part.ty = kp.value;
    kp.generics = sig;
    *only = part;
    *kept = kp;
    kept->parts = only;
    only->getter = keypath_accessor(em->ir, kept, 0, RQ_KP_GET, loc);
    only->setter = keypath_accessor(em->ir, kept, 0, RQ_KP_SET, loc);
    if (!only->getter || !only->setter || !open_record(&r, em, kept, r.w.symbol, loc)) return false;
    return computed_part(&r, 0) && write_record(&r, NULL, 0, 2, IR_PUBLIC);
}
