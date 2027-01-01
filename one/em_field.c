/*
 * em_field.c: where a stored property lies, if the layout of its type alone does not say it.
 *
 * Behind properties whose size is known now, the place is known now too. Otherwise the runtime has laid out the type:
 * a struct keeps the offsets in its metadata, behind the arguments. A class keeps them in one variable for each property,
 * and a generic class, which has more than one layout, in the metadata of the object's class.
 */
#include "ast.h"
#include "em_value.h"
#include "sym_rt.h"

const AbiCall *keypath_words(OneCx *cx, const GenSig *sig, const Substs *subs, const GenSig *in);   /* em_keypath.c */

enum { SP = 31, OBJECT_HEADER = 16, ACTOR_STORAGE = 96, ACTOR_ALIGN = 16, STRUCT_HEADER = 16 };

static bool refuse(EmFn *e, OneWhy why, const char *what, const Dcl *field) {
    return one_refuse(e->cx, ONE_EMIT, why, ONE_CAP_BASE, e->state->inst ? e->state->inst->loc : e->f->loc,
                      "%s: '%.*s'", what, (int)field->name.len, field->name.ptr);
}

static void add(EmFn *e, int to, int base, int offset) {
    em_word(e, 0x8B000000u | (uint32_t)offset << 16 | (uint32_t)base << 5 | (uint32_t)to);
}

/* ---- Places that are known now ---- */

typedef enum Place { AT_END, HERE, RUNTIME, UNKNOWN } Place;

/* Puts the properties of `t` behind `*end` until it comes to `field`: HERE, at `*end`. AT_END: it is not among them. */
static Place walk(OneCx *cx, const GenSig *sig, const Ty *t, const DclList *fields, const Dcl *field, uint64_t *end) {
    for (uint32_t i = 0; i < fields->count; i++) {
        /* what stands at the start needs no alignment */
        if (fields->items[i] == field && !*end) return HERE;
        const Ty *type = tl_field_type(cx, t, fields->items[i], sig);
        const TlInfo *info = ty_known(type) ? tl_info(cx, type, sig) : NULL;
        if (!info) return UNKNOWN;
        if (!info->is.known || !info->fixed || !info->align) return RUNTIME;       /* the runtime does know */
        *end = (*end + info->align - 1u) / info->align * info->align;
        if (fields->items[i] == field) return HERE;
        *end += info->size;
        if (*end > INT32_MAX) return UNKNOWN;
    }
    return AT_END;
}

/* Its first properties, the id and the actor system, are not in the list of its fields yet. */
static bool is_distributed(const Dcl *d) { return d->ast && (d->ast->mods & MOD_DISTRIBUTED); }

static bool may_change(OneCx *cx, const Dcl *d) {
    return (d->flags & DCL_F_RESILIENT) && dcl_module_of(d) != dcl_this_module(cx);
}

/* An object starts with the properties of the first superclass. Under a class of Objective-C, whose size may change, and
 * under one of a library that may change, only the runtime knows where they start. */
static Place walk_object(OneCx *cx, const GenSig *sig, const Ty *t, const Dcl *field, uint64_t *end) {
    const Ty *super = ty_superclass(cx, t, sig);
    Place above = AT_END;
    *end = OBJECT_HEADER;
    if (super) {
        const Dcl *d = ty_known(super) ? ty_decl(super) : NULL;
        if (!d) return UNKNOWN;
        if (dcl_foreign(cx, d) || may_change(cx, d)) return RUNTIME;
        above = walk_object(cx, sig, super, NULL, end);
    }
    if (above != AT_END) return above;
    const Dcl *d = ty_decl(t);
    DclList fields;
    if (is_distributed(d) || !dcl_fields(cx, d, &fields)) return UNKNOWN;
    if (d->flags & DCL_F_DEFAULT_ACTOR) *end = (*end + ACTOR_ALIGN - 1u) / ACTOR_ALIGN * ACTOR_ALIGN + ACTOR_STORAGE;
    return walk(cx, sig, t, &fields, field, end);
}

bool em_object_offset(OneCx *cx, const Ty *base, const Dcl *field, const GenSig *sig, uint32_t *out) {
    const Dcl *d = dcl_nominal(cx, field);
    uint64_t end;
    while (base && ty_known(base) && ty_decl(base) != d) base = ty_superclass(cx, base, sig);
    if (!base || !ty_known(base) || dcl_foreign(cx, d) || may_change(cx, d) || walk_object(cx, sig, base, field, &end) != HERE) return false;
    *out = (uint32_t)end;
    return true;
}

/* The tail is relative to the declared class, even when the actual object
 * belongs to a subclass. Use the same layout walk as for a stored field.
 * Avoid assuming any trailing padding when the fields end mid-word. */
bool em_object_tail_offset(OneCx *cx, const Ty *base, const Ty *element, const GenSig *sig, uint32_t *out) {
    if (!ty_is(base, TY_NOMINAL) || !ty_known(element)) return false;
    const Dcl *d = ty_decl(base);
    if (!d || d->kind != DCL_CLASS || dcl_foreign(cx, d) || may_change(cx, d)) return false;
    uint64_t end;
    if (walk_object(cx, sig, base, NULL, &end) != AT_END || end % 16) return false;
    const TlInfo *info = tl_info(cx, element, sig);
    if (!info || !info->fixed || !info->align || end % info->align) return false;
    *out = (uint32_t)end;
    return true;
}

/* ---- Places that the runtime knows ---- */

static bool in_struct(EmFn *e, int reg, const Ty *t, const Dcl *field, int base_reg) {
    const Dcl *d = t->as.nominal.decl;
    const GenSig *sig;
    DclList fields;
    uint32_t index = 0;
    uint64_t end = 0;
    if (!dcl_fields(e->cx, d, &fields) || !dcl_sig(e->cx, d, &sig))
        return refuse(e, ONE_WHY_UNKNOWN, "the stored properties of its type are not known", field);
    while (index < fields.count && fields.items[index] != field) index++;
    if (index == fields.count) return refuse(e, ONE_WHY_BUG, "not a stored property of the type", field);
    switch (walk(e->cx, e->f->generics, t, &fields, field, &end)) {
    case HERE: em_lea(e, reg, (EmMem){(uint8_t)base_reg, (int64_t)end}); return em_ok(e);
    case RUNTIME: break;
    default: return refuse(e, ONE_WHY_UNKNOWN, "the type of a stored property is not known", field);
    }
    if (dcl_foreign(e->cx, d) || may_change(e->cx, d))
        return refuse(e, ONE_WHY_BUG, "a stored property of a type whose layout is hidden", field);
    const AbiCall *arguments = sig ? keypath_words(e->cx, sig, NULL, NULL) : NULL;
    if (sig && !arguments) return refuse(e, ONE_WHY_UNKNOWN, "the arguments of its type are not known", field);
    const int64_t offset = STRUCT_HEADER + 8 * (int64_t)(arguments ? arguments->arg_count : 0) + 4 * (int64_t)index;
    e->state->sp_delta += 16;
    if (e->state->memo) e->state->memo->depth += 16;
    em_word(e, 0xF81F0FE0u | (uint32_t)base_reg);   /* str x<base_reg>, [sp, #-16]! */
    if (!em_metadata(e, 0, tl_layout_type(e->cx, t))) {
        e->state->sp_delta -= 16;
        if (e->state->memo) e->state->memo->depth -= 16;
        return false;
    }
    em_load(e, 16, (EmMem){0, offset}, 4);
    em_word(e, 0xF84107F1u);                         /* ldr x17, [sp], #16 */
    e->state->sp_delta -= 16;
    if (e->state->memo) e->state->memo->depth -= 16;
    add(e, reg, 17, 16);
    return em_ok(e);
}

/* Changes x17. An object that Objective-C counts can have more than the address of its class in its first word. */
void em_object_class(EmFn *e, int reg, int object, const RtDecl *cls) {
    em_load(e, reg, (EmMem){(uint8_t)object, 0}, 8);
    if (rt_counted_by_swift(cls)) return;
    em_symbol(e, 17, "swift_isaMask", false);
    em_load(e, 17, (EmMem){17, 0}, 8);
    em_word(e, 0x8A000000u | 17u << 16 | (uint32_t)reg << 5 | (uint32_t)reg);           /* and */
}

/* x16: the word at `offset` in the part that `d` has in the metadata of the object's class. */
static bool offset_from_class(EmFn *e, const Dcl *d, const Dcl *field, int base_reg) {
    const RtDecl *record = sym_rt_decl(e->cx, d);
    DclList fields;
    uint32_t index = 0;
    if (is_distributed(d)) return refuse(e, ONE_WHY_TODO, "a property of a distributed actor", field);
    if (!record || !e->em->rt || !dcl_fields(e->cx, d, &fields))
        return refuse(e, ONE_WHY_UNKNOWN, "the layout of its class is not known", field);
    while (index < fields.count && fields.items[index] != field) index++;
    if (index == fields.count) return refuse(e, ONE_WHY_BUG, "not a stored property of the class", field);
    const uint32_t actor = (d->flags & DCL_F_DEFAULT_ACTOR) != 0;
    const RtClassMembers *members = NULL;
    RtClassMembers fixed_fields;
    if (record->resilient && record->origin == RT_ORIGIN_EXTERNAL) {
        /* A fixed-layout class of another module keeps its own segment at *Mo: generic arguments, then field offsets. */
        const RtClassMembers *args = rt_class_arguments(e->em->rt, record);
        const uint64_t end = args ? (uint64_t)args->field_offsets + 8ull * ((uint64_t)fields.count + actor) : 0;
        if (args && end <= UINT32_MAX) {
            fixed_fields = *args;
            fixed_fields.end = (uint32_t)end;
            members = &fixed_fields;
        }
    } else {
        members = rt_class_members(e->em->rt, record);
    }
    if (!members) return refuse(e, ONE_WHY_UNKNOWN, "the layout of its class is not known", field);
    em_object_class(e, 16, base_reg, record);
    index += actor;
    return em_class_word(e, 16, 16, record, members, members->field_offsets + 8 * index) ||
           refuse(e, ONE_WHY_BUG, "no place in the metadata of its class", field);
}

static bool in_object(EmFn *e, int reg, const Ty *base, const Dcl *field, int base_reg) {
    const Dcl *d = dcl_nominal(e->cx, field);
    const Ty *t = ty_is(base, TY_SELF) ? base->as.inner : base;
    const GenSig *sig;
    uint64_t end;
    while (t && ty_known(t) && ty_decl(t) != d) t = ty_superclass(e->cx, t, e->f->generics);
    if (!t || !ty_known(t)) return refuse(e, ONE_WHY_UNKNOWN, "the class of a stored property is not known", field);
    if (dcl_foreign(e->cx, d) || may_change(e->cx, d))
        return refuse(e, ONE_WHY_BUG, "a stored property of a class whose layout is hidden", field);
    if (!dcl_sig(e->cx, d, &sig)) return refuse(e, ONE_WHY_UNKNOWN, "the generic parameters of its class are not known", field);
    switch (walk_object(e->cx, e->f->generics, t, field, &end)) {
    case HERE: em_lea(e, reg, (EmMem){(uint8_t)base_reg, (int64_t)end}); return em_ok(e);
    case RUNTIME: break;
    case AT_END: return refuse(e, ONE_WHY_BUG, "not a stored property of the class", field);
    default: return refuse(e, ONE_WHY_UNKNOWN, "the type of a stored property is not known", field);
    }
    if (sig) {
        if (!offset_from_class(e, d, field, base_reg)) return false;
    } else {
        const char *variable = sym_field_offset(e->cx, field);
        if (!variable || !*variable) return refuse(e, ONE_WHY_UNKNOWN, "the variable with the place of a stored property has no known name", field);
        if (dcl_module_of(d) == dcl_this_module(e->cx)) {
            const char *name = one_printf(e->cx->scratch, "_%s", variable);
            int text = e->em->cg->secs.text;
            me_emit_adrp(e->em->me, text, 16, name);
            me_emit_ldr_pageoff64(e->em->me, text, 16, 16, name);
        } else {
            em_symbol(e, 16, variable, false);
            em_load(e, 16, (EmMem){16, 0}, 8);
        }
    }
    add(e, reg, base_reg, 16);
    return em_ok(e);
}

/* The registers x0 to x17 do not survive it. */
bool em_field_addr(EmFn *e, int reg, const Ty *base, const Dcl *field, int base_reg) {
    if (!ty_known(base) || !field) return one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, e->f->loc, "a place in an unknown type");
    if (ty_is(base, TY_NOMINAL) && base->as.nominal.decl->kind == DCL_STRUCT) return in_struct(e, reg, base, field, base_reg);
    return in_object(e, reg, base, field, base_reg);
}
